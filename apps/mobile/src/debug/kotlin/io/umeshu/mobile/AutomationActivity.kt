package io.umeshu.mobile

import android.app.Activity
import android.app.KeyguardManager
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Rect
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.PixelCopy
import android.view.ViewConfiguration
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.FrameLayout
import io.umeshu.mobile.automation.AutomationBlocked
import io.umeshu.mobile.automation.AutomationCommand
import io.umeshu.mobile.automation.AutomationConfig
import io.umeshu.mobile.automation.AutomationConfigParser
import io.umeshu.mobile.automation.AutomationController
import io.umeshu.mobile.automation.AutomationEventSink
import io.umeshu.mobile.automation.AutomationInputsFileWriter
import io.umeshu.mobile.automation.AutomationKeyMap
import io.umeshu.mobile.automation.AutomationLayout
import io.umeshu.mobile.automation.AutomationMetrics
import io.umeshu.mobile.automation.AutomationPaths
import io.umeshu.mobile.automation.AutomationReplayer
import io.umeshu.mobile.automation.AutomationScalingMode
import io.umeshu.mobile.automation.AutomationSessionTarget
import io.umeshu.mobile.automation.CaptureOutcome
import io.umeshu.mobile.automation.ManualInputRecorder
import io.umeshu.mobile.automation.MouseButton
import io.umeshu.mobile.automation.RecordedPointer
import io.umeshu.mobile.automation.ViewportLayout
import io.umeshu.runtime.DefaultUmeshuRuntime
import io.umeshu.runtime.DiagnosticSource
import io.umeshu.runtime.GameHandle
import io.umeshu.runtime.GameSettings
import io.umeshu.runtime.GameState
import io.umeshu.runtime.LaunchPlan
import io.umeshu.runtime.SurfaceBackend
import io.umeshu.runtime.SurfaceSnapshot
import io.umeshu.runtime.UmeshuHooks
import io.umeshu.runtime.UmeshuDiagnosticListener
import io.umeshu.runtime.sessionDiagnostics
import io.umeshu.runtime.UmeshuRuntime
import io.umeshu.runtime.UmeshuRuntimeConfig
import io.umeshu.runtime.UmeshuSurfaceView
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.nio.file.LinkOption
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.FutureTask
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

/**
 * Debug-only Android automation host Activity (`io.umeshu.mobile.AutomationActivity`).
 *
 * Launched via:
 * `adb shell am start -n io.umeshu.mobile/.AutomationActivity --es run_id <run_id>`
 *
 * Operates exclusively inside `<dataDir>/files/automation/<run_id>` with an isolated Wine prefix
 * and session log tree, exposing the same request/response, event, capture, input recording, and
 * replay contract as macOS `umeshu-player --automation`.
 */
class AutomationActivity : Activity() {
    private val mainHandler = Handler(Looper.getMainLooper())
    private val setupExecutor: ExecutorService = Executors.newSingleThreadExecutor { r ->
        Thread(r, "umeshu-auto-setup").apply { isDaemon = true }
    }
    private val ioExecutor: ExecutorService = Executors.newSingleThreadExecutor { r ->
        Thread(r, "umeshu-auto-io").apply { isDaemon = true }
    }
    private val replayExecutor: ExecutorService = Executors.newSingleThreadExecutor { r ->
        Thread(r, "umeshu-auto-replay").apply { isDaemon = true }
    }
    private val pixelCopyThread = HandlerThread("umeshu-auto-pixelcopy")
    private lateinit var pixelCopyHandler: Handler

    private lateinit var surfaceView: UmeshuSurfaceView
    @Volatile private var activeRun: ActiveRun? = null
    private val syntheticDispatchDepth = AtomicInteger(0)
    private var touchSlopPx = 16f

    private inner class ActiveRun(
        val layout: AutomationLayout,
        val sessionId: String,
        val runtime: UmeshuRuntime,
        val sanitize: (String) -> String,
        val eventSink: AutomationEventSink,
        val inputsWriter: AutomationInputsFileWriter,
    ) {
        val stopRequested = AtomicBoolean(false)
        val closed = AtomicBoolean(false)
        @Volatile var currentState: GameState = GameState.Idle
        @Volatile var activeHandle: GameHandle? = null
        @Volatile var activePlan: LaunchPlan? = null
        @Volatile var activeWinePid: Int? = null
        @Volatile var discoveredLogDir: File? = null
        @Volatile var activePrefixDir: File? = null
        @Volatile var recordInputsEnabled: Boolean = false
        @Volatile var unattended = false
        @Volatile var replayError: String? = null
        @Volatile var heldMouseButton: MouseButton? = null
        @Volatile var lastMouseContent: Pair<Int, Int>? = null
        val heldSyntheticKeys = LinkedHashSet<Int>()
        val syntheticKeyLock = Any()
        val surfaceReadyLatch = CountDownLatch(1)

        val manualRecorder = ManualInputRecorder(
            mapViewToContent = { vx, vy -> mapViewToContentPoint(this, vx, vy) },
            onRecord = { timedInput ->
                if (!closed.get() && recordInputsEnabled) {
                    ioExecutor.execute {
                        runCatching { inputsWriter.append(timedInput) }
                    }
                }
            },
            touchSlopPx = touchSlopPx,
        )

        val target: AutomationSessionTarget = AndroidAutomationTarget(this)
        val controller = AutomationController(
            layout = layout,
            target = target,
            sanitizeError = sanitize,
            sleepMs = { ms -> sleepInterruptible(this, ms) },
            isCancelled = { stopRequested.get() || closed.get() },
        )

        @Volatile var pollerThread: Thread? = null

        fun startPolling() {
            val thread = Thread({
                while (!closed.get() && !eventSink.hasTerminalResult()) {
                    try {
                        val processed = controller.pollOnce()
                        if (!processed) {
                            Thread.sleep(POLL_INTERVAL_MS)
                        }
                    } catch (_: InterruptedException) {
                        break
                    } catch (e: Exception) {
                        Log.w(TAG, "Automation poll error: ${sanitize(e.message ?: e.javaClass.simpleName)}")
                        runCatching { Thread.sleep(POLL_INTERVAL_MS) }
                    }
                }
            }, "umeshu-auto-poll-${layout.runId}").apply { isDaemon = true }
            pollerThread = thread
            thread.start()
        }

        fun stopPolling() {
            closed.set(true)
            pollerThread?.interrupt()
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // Defense in depth: manifest already confines this Activity to debug builds.
        if ((applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) == 0) {
            finish()
            return
        }

        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        disableSystemWindowFitting()
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
        }

        touchSlopPx = ViewConfiguration.get(this).scaledTouchSlop.toFloat().coerceAtLeast(12f)
        pixelCopyThread.start()
        pixelCopyHandler = Handler(pixelCopyThread.looper)

        surfaceView = UmeshuSurfaceView(this).apply {
            captureContent = true
            isFocusable = true
            isFocusableInTouchMode = true
            onSnapshot = { snap ->
                val run = activeRun
                if (run != null && snap.surfaceReady && snap.deliveryMode != null && snap.width > 0 && snap.height > 0) {
                    run.surfaceReadyLatch.countDown()
                }
            }
        }
        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            addView(surfaceView, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        }
        setContentView(root)
        applyImmersiveFullscreen()
        surfaceView.requestFocus()

        startFromIntent(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        if ((applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) == 0) {
            finish()
            return
        }
        startFromIntent(intent)
    }

    private fun startFromIntent(intent: Intent?) {
        val rawRunId = intent?.getStringExtra(EXTRA_RUN_ID)
        val layout = runCatching {
            AutomationPaths.resolveLayout(dataDir, filesDir, rawRunId)
        }.getOrElse {
            Log.w(TAG, "Rejecting AutomationActivity launch with invalid run_id")
            finish()
            return
        }

        val existing = activeRun
        if (existing != null) {
            if (existing.layout.runId == layout.runId && !existing.eventSink.hasTerminalResult()) {
                return
            }
            teardownRun(existing, reason = "Replaced by new automation run", finishActivity = false)
        }

        val sensitiveRoots = listOf(
            "<app-data>" to dataDir,
            "<app-cache>" to cacheDir,
            "<native-libs>" to File(applicationInfo.nativeLibraryDir),
        )
        val sanitize: (String) -> String = { text ->
            AutomationPaths.sanitizePrivatePaths(text, sensitiveRoots)
        }

        val defaults = UmeshuRuntimeConfig.default(applicationContext)
        val isolatedConfig = defaults.copy(
            prefixRoot = layout.prefixRoot,
            logRoot = layout.logRoot,
        )
        val runtime = DefaultUmeshuRuntime(applicationContext, isolatedConfig)
        val sessionId = "android-${layout.runId}-${UUID.randomUUID().toString().take(8)}"
        val eventSink = AutomationEventSink(layout, sessionId, sanitize)
        val inputsWriter = AutomationInputsFileWriter(layout.inputsFile)
        val run = ActiveRun(
            layout = layout,
            sessionId = sessionId,
            runtime = runtime,
            sanitize = sanitize,
            eventSink = eventSink,
            inputsWriter = inputsWriter,
        )
        activeRun = run

        val explicitReplayName = intent?.getStringExtra(EXTRA_REPLAY_FILE)?.trim()?.takeIf { it.isNotEmpty() }

        setupExecutor.execute {
            prepareAndLaunch(run, explicitReplayName)
        }
    }

    private fun prepareAndLaunch(run: ActiveRun, explicitReplayName: String?) {
        val layout = run.layout
        try {
            require(Files.isDirectory(layout.runDir.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                "Automation run directory does not exist"
            }
            Files.createDirectories(layout.prefixRoot.toPath())
            Files.createDirectories(layout.logRoot.toPath())
            AutomationPaths.rejectSymlinkIfExists(layout.prefixRoot)
            AutomationPaths.rejectSymlinkIfExists(layout.logRoot)

            // Start command polling early so controller can observe `preparing` stats or send `stop`.
            run.startPolling()
            run.currentState = GameState.Preparing("Validating automation config")

            val config = AutomationConfigParser.load(layout)
            val replayFile = when {
                explicitReplayName != null -> {
                    val f = AutomationPaths.resolveRunFile(layout.runDir, explicitReplayName)
                    require(Files.isRegularFile(f.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                        "Missing replay file: $explicitReplayName"
                    }
                    f
                }
                else -> config.replayInputsFile
            }
            run.unattended = config.unattended
            run.recordInputsEnabled = config.recordInputs && replayFile?.name != layout.inputsFile.name

            if (run.stopRequested.get()) {
                completeRun(
                    run = run,
                    exitCode = null,
                    abnormal = false,
                    stopped = true,
                    summary = "Stopped before launch",
                    logDir = null,
                )
                return
            }

            run.currentState = GameState.Preparing("Detecting game profile")
            val facts = run.runtime.detect(layout.gameDir).getOrThrow()

            val settings = GameSettings.fromJson(JSONObject(config.settingsJson.toJsonString()))
            run.currentState = GameState.Preparing("Planning launch")
            val plan = run.runtime.plan(facts, settings).getOrThrow()
            run.runtime.validatePlan(plan).getOrThrow()

            // Belt-and-suspenders containment checks after native planner runs.
            AutomationPaths.resolveInsideDir(layout.gameDir, plan.executable, allowSelfDot = false)
            AutomationPaths.resolveInsideDir(layout.gameDir, plan.workingDir, allowSelfDot = true)
            val safePrefixId = AutomationPaths.validatePrefixId(plan.prefixId)
            val prefixDir = File(layout.prefixRoot, safePrefixId)
            run.activePlan = plan
            run.activePrefixDir = prefixDir

            if (run.stopRequested.get()) {
                completeRun(
                    run = run,
                    exitCode = null,
                    abnormal = false,
                    stopped = true,
                    summary = "Stopped before launch",
                    logDir = null,
                )
                return
            }

            val existingLogNames = layout.logRoot.listFiles()
                ?.mapTo(HashSet()) { it.name }
                ?: emptySet()

            val hooks = buildSessionHooks(run, config, prefixDir, existingLogNames, replayFile)
            val handle = run.runtime.launch(config.title, layout.gameDir, plan, surfaceView, hooks)
            run.activeHandle = handle
            if (run.stopRequested.get()) {
                handle.stop()
            }
        } catch (e: Exception) {
            val phase = when (run.currentState) {
                is GameState.Preparing -> "prepare"
                else -> "startup"
            }
            completeRun(
                run = run,
                exitCode = null,
                abnormal = true,
                stopped = false,
                summary = run.sanitize(e.message ?: e.javaClass.simpleName),
                logDir = run.discoveredLogDir,
                errorPhase = phase,
                errorCode = "automation.prepare.failed",
                nativeDiagnosticsJson = e.sessionDiagnostics(phase).toJson().toString(),
            )
        }
    }

    private fun buildSessionHooks(
        run: ActiveRun,
        config: AutomationConfig,
        prefixDir: File,
        existingLogNames: Set<String>,
        replayFile: File?,
    ): UmeshuHooks = object : UmeshuHooks, UmeshuDiagnosticListener {
        override fun onDiagnostic(event: JSONObject) {
            if (!run.closed.get()) {
                ioExecutor.execute { run.eventSink.emitDiagnostic(event.toString()) }
            }
        }

        override fun beforeLaunch(plan: LaunchPlan): LaunchPlan {
            val sessionLogDir = discoverSessionLogDir(run.layout.logRoot, existingLogNames)
            run.discoveredLogDir = sessionLogDir
            run.eventSink.emitPreparing(prefixDir, sessionLogDir)
            val env = LinkedHashMap(plan.env)
            env["UMESHU_MANAGER"] = "mobile-automation"
            return plan.copy(env = env)
        }

        override fun onFrame(snapshot: SurfaceSnapshot) {
            if (snapshot.surfaceReady && snapshot.deliveryMode != null && snapshot.width > 0 && snapshot.height > 0) {
                run.surfaceReadyLatch.countDown()
            }
        }

        override fun onLifecycle(state: GameState) {
            if (activeRun !== run && state !is GameState.Exited && state !is GameState.Failed) return
            run.currentState = state
            when (state) {
                GameState.Idle -> Unit
                is GameState.Preparing -> Unit
                is GameState.Running -> {
                    run.activePlan = state.plan
                    run.activeWinePid = state.winePid
                    run.manualRecorder.resetClock(SystemClock.elapsedRealtime())
                    run.eventSink.emitLaunched(state.winePid)
                    if (replayFile != null) {
                        scheduleAutoReplay(run, replayFile)
                    }
                }
                is GameState.Exited -> {
                    if (activeRun === run) releaseHeldSyntheticInputs(run)
                    val stopped = run.stopRequested.get() && !state.abnormal
                    completeRun(
                        run = run,
                        exitCode = state.exitCode,
                        abnormal = state.abnormal,
                        stopped = stopped,
                        summary = state.summary,
                        logDir = state.logDir ?: run.discoveredLogDir,
                        nativeDiagnosticsJson = state.diagnostics?.toJson()?.toString(),
                    )
                }
                is GameState.Failed -> {
                    if (activeRun === run) releaseHeldSyntheticInputs(run)
                    completeRun(
                        run = run,
                        exitCode = null,
                        abnormal = true,
                        stopped = false,
                        summary = state.error,
                        logDir = state.logDir ?: run.discoveredLogDir,
                        nativeDiagnosticsJson = state.diagnostics?.toJson()?.toString(),
                        errorPhase = "session",
                        errorCode = "host.session.failed",
                    )
                }
            }
        }

        override fun onExit(title: String, exitCode: Int?, abnormal: Boolean, logDir: File?) {
            if (activeRun !== run || run.eventSink.hasTerminalResult()) return
            releaseHeldSyntheticInputs(run)
            val stopped = run.stopRequested.get() && !abnormal
            completeRun(
                run = run,
                exitCode = exitCode,
                abnormal = abnormal,
                stopped = stopped,
                summary = if (stopped) "Stopped ${config.title}" else "${config.title} exited",
                logDir = logDir ?: run.discoveredLogDir,
            )
        }
    }

    private fun discoverSessionLogDir(logRoot: File, preExistingNames: Set<String>): File? {
        val candidates = logRoot.listFiles().orEmpty()
            .filter { Files.isDirectory(it.toPath(), LinkOption.NOFOLLOW_LINKS) && it.name.startsWith("session-") }
        val newlyCreated = candidates.filter { it.name !in preExistingNames }
        val pool = newlyCreated.ifEmpty { candidates }
        return pool.maxWithOrNull(
            compareBy<File> { it.name.removePrefix("session-").toLongOrNull() ?: Long.MIN_VALUE }
                .thenBy { it.name },
        )
    }

    private fun scheduleAutoReplay(run: ActiveRun, replayFile: File) {
        replayExecutor.execute {
            try {
                // Wait briefly for surface delivery before replaying mapped coordinates.
                check(run.surfaceReadyLatch.await(SURFACE_READY_WAIT_MS, TimeUnit.MILLISECONDS)) {
                    "Timed out waiting for the game surface"
                }
                if (run.stopRequested.get() || run.closed.get()) return@execute
                val inputs = AutomationReplayer.loadNdjson(replayFile)
                AutomationReplayer.replay(
                    inputs = inputs,
                    target = run.target,
                    sleepMs = { ms -> sleepInterruptible(run, ms) },
                    isCancelled = { run.stopRequested.get() || run.closed.get() },
                )
            } catch (e: Exception) {
                if (run.closed.get() || run.stopRequested.get()) return@execute
                run.replayError = run.sanitize(e.message ?: e.javaClass.simpleName)
                run.stopRequested.set(true)
                run.activeHandle?.stop()
                Log.w(TAG, "Auto-replay failed: ${run.replayError}")
            }
        }
    }

    private fun completeRun(
        run: ActiveRun,
        exitCode: Int?,
        abnormal: Boolean,
        stopped: Boolean,
        summary: String,
        logDir: File?,
        nativeDiagnosticsJson: String? = null,
        errorPhase: String? = null,
        errorCode: String? = null,
    ) {
        if (run.eventSink.hasTerminalResult()) return
        run.stopPolling()
        // Drain pending manual input writes before publishing final result.
        flushIoExecutor()
        run.eventSink.emitExited(
            exitCode = exitCode,
            abnormal = abnormal,
            stopped = stopped,
            summary = summary,
            logDir = logDir,
            nativeDiagnosticsJson = nativeDiagnosticsJson,
            errorPhase = errorPhase,
            errorCode = errorCode,
            replayError = run.replayError,
        )
        mainHandler.post {
            if (activeRun === run) {
                activeRun = null
                runCatching { run.runtime.close() }
                if (!isFinishing && !isDestroyed) {
                    finish()
                }
            }
        }
    }

    private fun teardownRun(run: ActiveRun, reason: String, finishActivity: Boolean) {
        run.stopRequested.set(true)
        run.stopPolling()
        releaseHeldSyntheticInputs(run)
        run.activeHandle?.stop()
        flushIoExecutor()
        // The runtime owns Wine cleanup. Its terminal callback carries the final evidence.
        if (run.activeHandle == null && !run.eventSink.hasTerminalResult()) {
            run.eventSink.emitExited(
                exitCode = null,
                abnormal = false,
                stopped = true,
                summary = reason,
                logDir = run.discoveredLogDir,
            )
        }
        runCatching { run.runtime.close() }
        if (activeRun === run) activeRun = null
        if (finishActivity && !isFinishing && !isDestroyed) {
            finish()
        }
    }

    private fun flushIoExecutor() {
        val latch = CountDownLatch(1)
        runCatching {
            ioExecutor.execute { latch.countDown() }
            latch.await(1_000L, TimeUnit.MILLISECONDS)
        }
    }

    private fun sleepInterruptible(run: ActiveRun, durationMs: Long): Boolean {
        if (durationMs <= 0L) return !run.stopRequested.get() && !run.closed.get()
        val deadline = SystemClock.elapsedRealtime() + durationMs
        while (!run.stopRequested.get() && !run.closed.get()) {
            val remaining = deadline - SystemClock.elapsedRealtime()
            if (remaining <= 0L) return true
            try {
                Thread.sleep(minOf(remaining, POLL_INTERVAL_MS))
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
                return false
            }
        }
        return false
    }

    private fun <T> runOnMainSync(action: () -> T): T {
        if (Looper.myLooper() == Looper.getMainLooper()) {
            return action()
        }
        val task = FutureTask(action)
        check(mainHandler.post(task)) { "Android main looper has stopped" }
        return task.get(MAIN_SYNC_TIMEOUT_MS, TimeUnit.MILLISECONDS)
    }

    private inline fun <T> withSyntheticGuard(action: () -> T): T {
        syntheticDispatchDepth.incrementAndGet()
        return try {
            action()
        } finally {
            syntheticDispatchDepth.decrementAndGet()
        }
    }

    private fun resolveViewport(run: ActiveRun, snap: SurfaceSnapshot): ViewportLayout? {
        if (snap.width <= 0 || snap.height <= 0) return null
        val contentW = snap.contentWidth.takeIf { it > 0 }
            ?: run.activePlan?.display?.virtualWidth?.takeIf { it > 0 }
            ?: DEFAULT_CONTENT_WIDTH
        val contentH = snap.contentHeight.takeIf { it > 0 }
            ?: run.activePlan?.display?.virtualHeight?.takeIf { it > 0 }
            ?: DEFAULT_CONTENT_HEIGHT
        return ViewportLayout.layout(
            contentWidth = contentW,
            contentHeight = contentH,
            viewWidth = snap.width,
            viewHeight = snap.height,
            mode = AutomationScalingMode.fromWire(snap.scalingMode.wire),
        )
    }

    private fun mapViewToContentPoint(run: ActiveRun, viewX: Float, viewY: Float): Pair<Int, Int>? {
        val snap = surfaceView.snapshot
        val layout = resolveViewport(run, snap) ?: return null
        return layout.viewToContent(viewX, viewY)
    }

    private fun releaseHeldSyntheticInputs(run: ActiveRun) {
        val keysToRelease = synchronized(run.syntheticKeyLock) {
            val copy = run.heldSyntheticKeys.toList()
            run.heldSyntheticKeys.clear()
            copy
        }
        val heldButton = run.heldMouseButton
        val lastPos = run.lastMouseContent
        run.heldMouseButton = null
        runCatching {
            runOnMainSync {
                for (vk in keysToRelease.asReversed()) {
                    runCatching { withSyntheticGuard { surfaceView.sendKeyEvent(vk, false) } }
                }
                if (heldButton != null && lastPos != null) {
                    val vp = resolveViewport(run, surfaceView.snapshot)
                    val pt = vp?.contentToView(lastPos.first, lastPos.second)
                    if (pt != null) {
                        dispatchSyntheticMouseOnMain(MotionEvent.ACTION_UP, pt.first, pt.second, heldButton)
                    }
                }
                surfaceView.releaseHeldInputs()
            }
        }
    }

    private fun dispatchSyntheticMouseOnMain(
        action: Int,
        viewX: Float,
        viewY: Float,
        button: MouseButton,
    ): Boolean {
        val now = SystemClock.uptimeMillis()
        val props = arrayOf(
            MotionEvent.PointerProperties().apply {
                id = 0
                toolType = MotionEvent.TOOL_TYPE_MOUSE
            },
        )
        val coords = arrayOf(
            MotionEvent.PointerCoords().apply {
                x = viewX
                y = viewY
                pressure = if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_HOVER_MOVE) 0f else 1f
                size = 1f
            },
        )
        val buttonState = when (action) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> when (button) {
                MouseButton.LEFT -> MotionEvent.BUTTON_PRIMARY
                MouseButton.RIGHT -> MotionEvent.BUTTON_SECONDARY
                MouseButton.MIDDLE -> MotionEvent.BUTTON_TERTIARY
            }
            else -> 0
        }
        val event = MotionEvent.obtain(
            now,
            now,
            action,
            1,
            props,
            coords,
            0,
            buttonState,
            1f,
            1f,
            0,
            0,
            InputDevice.SOURCE_MOUSE,
            0,
        )
        return try {
            withSyntheticGuard {
                if (action == MotionEvent.ACTION_HOVER_MOVE) {
                    surfaceView.onGenericMotionEvent(event)
                } else {
                    surfaceView.onTouchEvent(event)
                }
            }
        } finally {
            event.recycle()
        }
    }

    private inner class AndroidAutomationTarget(private val run: ActiveRun) : AutomationSessionTarget {
        override fun currentMetrics(): AutomationMetrics {
            val snap = surfaceView.snapshot
            val stateName = when (run.currentState) {
                GameState.Idle -> "idle"
                is GameState.Preparing -> "preparing"
                is GameState.Running -> "running"
                is GameState.Exited -> "exited"
                is GameState.Failed -> "failed"
            }
            val backendName = if (snap.backend == SurfaceBackend.VULKAN) "vulkan" else "cpu"
            val audio = if (run.activePlan?.env?.get("UMESHU_AUDIO_METRICS") == "1") {
                (run.activeHandle as? DiagnosticSource)?.diagnosticSnapshot()
            } else null
            return AutomationMetrics(
                audioSamples = audio?.audioSamples,
                audioUnderruns = audio?.audioUnderruns,
                state = stateName,
                frame = snap.frame,
                generation = snap.generation,
                contentWidth = snap.contentWidth,
                contentHeight = snap.contentHeight,
                viewWidth = snap.width,
                viewHeight = snap.height,
                surfaceReady = snap.surfaceReady && snap.deliveryMode != null,
                peerCount = snap.peerCount,
                rendererPid = snap.rendererPid,
                winePid = run.activeWinePid,
                deduplicatedFrames = snap.deduplicatedFrames,
                incrementalFrames = snap.incrementalFrames,
                fullFrames = snap.fullFrames,
                lastDirtyTiles = snap.lastDirtyTiles,
                lastTotalTiles = snap.lastTotalTiles,
                presenterActive = snap.presenterActive,
                backend = backendName,
                scaling = snap.scalingMode.wire,
                upscaler = snap.upscalerMode.wire,
            )
        }

        private fun mapValidatedContentPoint(x: Int, y: Int): Pair<Float, Float> {
            val snap = surfaceView.snapshot
            check(snap.surfaceReady && snap.deliveryMode != null && snap.width > 0 && snap.height > 0) {
                "Surface is not ready for input"
            }
            val viewport = resolveViewport(run, snap)
                ?: error("Viewport layout is not ready")
            require(x in 0 until viewport.contentWidth && y in 0 until viewport.contentHeight) {
                "Coordinates ($x,$y) out of content bounds (${viewport.contentWidth}x${viewport.contentHeight})"
            }
            return viewport.contentToView(x, y)
                ?: throw IllegalArgumentException("Coordinates ($x,$y) are outside the visible viewport")
        }

        override fun move(x: Int, y: Int): Result<Unit> = runCatching {
            requireUnlockedDevice()
            val (vx, vy) = mapValidatedContentPoint(x, y)
            val held = run.heldMouseButton
            val ok = runOnMainSync {
                if (held != null) {
                    dispatchSyntheticMouseOnMain(MotionEvent.ACTION_MOVE, vx, vy, held)
                } else {
                    dispatchSyntheticMouseOnMain(MotionEvent.ACTION_HOVER_MOVE, vx, vy, MouseButton.LEFT)
                }
            }
            check(ok) { "Failed to dispatch mouse move" }
            run.lastMouseContent = x to y
        }

        override fun mouseDown(x: Int, y: Int, button: MouseButton): Result<Unit> = runCatching {
            requireUnlockedDevice()
            val (vx, vy) = mapValidatedContentPoint(x, y)
            val ok = runOnMainSync {
                dispatchSyntheticMouseOnMain(MotionEvent.ACTION_DOWN, vx, vy, button)
            }
            check(ok) { "Failed to dispatch mouse_down" }
            run.heldMouseButton = button
            run.lastMouseContent = x to y
        }

        override fun mouseUp(x: Int, y: Int, button: MouseButton): Result<Unit> = runCatching {
            val (vx, vy) = mapValidatedContentPoint(x, y)
            val ok = runOnMainSync {
                dispatchSyntheticMouseOnMain(MotionEvent.ACTION_UP, vx, vy, button)
            }
            check(ok) { "Failed to dispatch mouse_up" }
            run.heldMouseButton = null
            run.lastMouseContent = x to y
        }

        override fun click(x: Int, y: Int, button: MouseButton, holdMs: Long): Result<Unit> = runCatching {
            requireUnlockedDevice()
            val (vx, vy) = mapValidatedContentPoint(x, y)
            val downOk = runOnMainSync {
                dispatchSyntheticMouseOnMain(MotionEvent.ACTION_HOVER_MOVE, vx, vy, button)
                dispatchSyntheticMouseOnMain(MotionEvent.ACTION_DOWN, vx, vy, button)
            }
            check(downOk) { "Failed to dispatch click down" }
            run.heldMouseButton = button
            run.lastMouseContent = x to y
            try {
                if (holdMs > 0L) {
                    sleepInterruptible(run, holdMs)
                }
            } finally {
                val upOk = runOnMainSync {
                    dispatchSyntheticMouseOnMain(MotionEvent.ACTION_UP, vx, vy, button)
                }
                check(upOk) { "Failed to dispatch click up" }
                run.heldMouseButton = null
            }
        }

        override fun keyDown(vkCode: Int): Result<Unit> = runCatching {
            requireUnlockedDevice()
            require(vkCode in AutomationCommand.MIN_VK..AutomationCommand.MAX_VK) {
                "Windows VK code out of range: $vkCode"
            }
            val ok = runOnMainSync {
                withSyntheticGuard { surfaceView.sendKeyEvent(vkCode, true) }
            }
            check(ok) { "Surface rejected key_down for VK $vkCode" }
            synchronized(run.syntheticKeyLock) { run.heldSyntheticKeys.add(vkCode) }
        }

        override fun keyUp(vkCode: Int): Result<Unit> = runCatching {
            require(vkCode in AutomationCommand.MIN_VK..AutomationCommand.MAX_VK) {
                "Windows VK code out of range: $vkCode"
            }
            val ok = runOnMainSync {
                withSyntheticGuard { surfaceView.sendKeyEvent(vkCode, false) }
            }
            check(ok) { "Surface rejected key_up for VK $vkCode" }
            synchronized(run.syntheticKeyLock) { run.heldSyntheticKeys.remove(vkCode) }
        }

        override fun key(vkCode: Int, holdMs: Long): Result<Unit> = runCatching {
            keyDown(vkCode).getOrThrow()
            try {
                if (holdMs > 0L) sleepInterruptible(run, holdMs)
            } finally {
                keyUp(vkCode).getOrThrow()
            }
        }

        override fun text(value: String): Result<Unit> = runCatching {
            requireUnlockedDevice()
            require(value.isNotEmpty() && value.length <= AutomationCommand.MAX_TEXT_LENGTH && '\u0000' !in value) {
                "Invalid text payload"
            }
            val ok = runOnMainSync {
                withSyntheticGuard { surfaceView.sendText(value) }
            }
            check(ok) { "Surface rejected text input" }
        }

        override fun capture(targetFile: File): Result<CaptureOutcome> = runCatching {
            captureInAppFrame(run, targetFile)
        }

        override fun stop(): Result<Unit> = runCatching {
            run.stopRequested.set(true)
            releaseHeldSyntheticInputs(run)
            run.activeHandle?.stop()
        }
    }

    private fun requireUnlockedDevice() {
        if (getSystemService(KeyguardManager::class.java)?.isKeyguardLocked == true) {
            throw AutomationBlocked("device_locked")
        }
    }

    private fun captureInAppFrame(run: ActiveRun, targetFile: File): CaptureOutcome {
        requireUnlockedDevice()
        val deadline = SystemClock.elapsedRealtime() + PIXEL_COPY_TIMEOUT_MS
        while (!run.closed.get() && !run.stopRequested.get() && SystemClock.elapsedRealtime() < deadline) {
            val meta = LongArray(10)
            val buffer = surfaceView.contentBuffer(meta)
            if (meta[0] == 0L || (meta[8] == 1L && buffer == null)) {
                buffer?.close()
                Thread.sleep(8)
                continue
            }
            val bitmap = if (buffer != null) {
                buffer.use {
                    val image = Bitmap.wrapHardwareBuffer(it, null)
                        ?: throw IOException("Cannot read submitted game hardware buffer")
                    try {
                        val copy = image.copy(Bitmap.Config.ARGB_8888, false)
                            ?: throw IOException("Cannot copy submitted game hardware buffer")
                        copy.setHasAlpha(false)
                        val crop = Bitmap.createBitmap(copy, meta[2].toInt(), meta[3].toInt(),
                            (meta[4] - meta[2]).toInt(), (meta[5] - meta[3]).toInt())
                        if (crop !== copy) copy.recycle()
                        val scaled = Bitmap.createScaledBitmap(crop, meta[6].toInt(), meta[7].toInt(), false)
                        if (scaled !== crop) crop.recycle()
                        scaled
                    } finally {
                        image.recycle()
                    }
                }
            } else {
                // The CPU fallback posts into ANativeWindow on the SurfaceView itself.
                val snap = surfaceView.snapshot
                val crop = resolveViewport(run, snap)?.captureCropInView()
                    ?: throw IOException("No game viewport for SurfaceView capture")
                val source = crop.srcInView
                val dest = Bitmap.createBitmap(crop.outputWidth, crop.outputHeight, Bitmap.Config.ARGB_8888)
                val status = requestPixelCopySurface(Rect(source.x, source.y, source.right, source.bottom), dest)
                if (status != PixelCopy.SUCCESS) {
                    dest.recycle()
                    throw IOException("SurfaceView capture failed (status=$status)")
                }
                dest
            }
            try {
                if (!surfaceView.isContentFrameCurrent(meta)) continue
                val pngBytes = ByteArrayOutputStream().use { out ->
                    check(bitmap.compress(Bitmap.CompressFormat.PNG, 100, out)) { "PNG encoding failed" }
                    out.toByteArray()
                }
                AutomationPaths.writeBytesAtomically(targetFile, pngBytes)
                return CaptureOutcome(
                    frame = meta[0], width = bitmap.width, height = bitmap.height, generation = meta[1].toInt(),
                    source = if (meta[8] == 1L) "surface_control_ahb" else "surface_view",
                )
            } finally {
                bitmap.recycle()
            }
        }
        requireUnlockedDevice()
        val snap = surfaceView.snapshot
        throw IOException("No completed game frame: ready=${snap.surfaceReady} frame=${snap.frame} generation=${snap.generation}")
    }

    private fun requestPixelCopySurface(srcRect: Rect, dest: Bitmap): Int {
        val latch = CountDownLatch(1)
        var resultCode = PixelCopy.ERROR_UNKNOWN
        runCatching {
            runOnMainSync {
                PixelCopy.request(
                    surfaceView,
                    srcRect,
                    dest,
                    { code ->
                        resultCode = code
                        latch.countDown()
                    },
                    pixelCopyHandler,
                )
            }
        }.onFailure {
            return PixelCopy.ERROR_SOURCE_INVALID
        }
        if (!latch.await(PIXEL_COPY_TIMEOUT_MS, TimeUnit.MILLISECONDS)) {
            return PixelCopy.ERROR_TIMEOUT
        }
        return resultCode
    }

    // ---- Manual input observation for DIR/inputs.ndjson ----

    // Only an explicitly unattended test suppresses manual game input. System
    // navigation, emergency cancellation, and manual recording remain available.
    private fun unattendedInput(): Boolean =
        syntheticDispatchDepth.get() == 0 && activeRun?.unattended == true

    override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
        if (unattendedInput()) return true
        observeManualMotion(ev, isHover = false)
        return super.dispatchTouchEvent(ev)
    }

    override fun dispatchGenericMotionEvent(ev: MotionEvent): Boolean {
        if (unattendedInput() && ev.isFromSource(InputDevice.SOURCE_CLASS_POINTER)) return true
        observeManualMotion(ev, isHover = true)
        return super.dispatchGenericMotionEvent(ev)
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (unattendedInput() && !event.isSystem &&
            event.keyCode != KeyEvent.KEYCODE_BACK && event.keyCode != KeyEvent.KEYCODE_ESCAPE) return true
        observeManualKey(event)
        return super.dispatchKeyEvent(event)
    }

    private fun observeManualMotion(ev: MotionEvent, isHover: Boolean) {
        if (syntheticDispatchDepth.get() > 0) return
        val run = activeRun ?: return
        if (!run.recordInputsEnabled || run.currentState !is GameState.Running) return

        val loc = IntArray(2)
        surfaceView.getLocationInWindow(loc)
        val offsetX = loc[0].toFloat()
        val offsetY = loc[1].toFloat()
        val nowMs = SystemClock.elapsedRealtime()

        val isMouse = ev.isFromSource(InputDevice.SOURCE_MOUSE) &&
            ev.pointerCount > 0 &&
            ev.getToolType(0) == MotionEvent.TOOL_TYPE_MOUSE

        if (isMouse) {
            val localX = ev.x - offsetX
            val localY = ev.y - offsetY
            val button = when {
                (ev.buttonState and MotionEvent.BUTTON_SECONDARY) != 0 -> MouseButton.RIGHT
                (ev.buttonState and MotionEvent.BUTTON_TERTIARY) != 0 -> MouseButton.MIDDLE
                else -> MouseButton.LEFT
            }
            when (ev.actionMasked) {
                MotionEvent.ACTION_HOVER_MOVE, MotionEvent.ACTION_MOVE ->
                    run.manualRecorder.onHardwareMouseMove(localX, localY, nowMs)
                MotionEvent.ACTION_DOWN ->
                    run.manualRecorder.onHardwareMouseDown(localX, localY, button, nowMs)
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL ->
                    run.manualRecorder.onHardwareMouseUp(localX, localY, button, nowMs)
            }
            return
        }

        if (isHover) return
        fun pointers(): List<RecordedPointer> = List(ev.pointerCount) { idx ->
            RecordedPointer(ev.getPointerId(idx), ev.getX(idx) - offsetX, ev.getY(idx) - offsetY)
        }
        val actionIdx = ev.actionIndex
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN ->
                run.manualRecorder.onTouchDown(
                    RecordedPointer(ev.getPointerId(0), ev.getX(0) - offsetX, ev.getY(0) - offsetY),
                    nowMs,
                )
            MotionEvent.ACTION_POINTER_DOWN ->
                run.manualRecorder.onTouchPointerDown(
                    RecordedPointer(ev.getPointerId(actionIdx), ev.getX(actionIdx) - offsetX, ev.getY(actionIdx) - offsetY),
                    pointers(),
                    nowMs,
                )
            MotionEvent.ACTION_MOVE ->
                run.manualRecorder.onTouchMove(pointers(), nowMs)
            MotionEvent.ACTION_POINTER_UP ->
                run.manualRecorder.onTouchPointerUp(ev.getPointerId(actionIdx), pointers(), nowMs)
            MotionEvent.ACTION_UP ->
                run.manualRecorder.onTouchUp(
                    RecordedPointer(ev.getPointerId(actionIdx), ev.getX(actionIdx) - offsetX, ev.getY(actionIdx) - offsetY),
                    nowMs,
                )
            MotionEvent.ACTION_CANCEL ->
                run.manualRecorder.onTouchCancel(nowMs)
        }
    }

    @Suppress("DEPRECATION")
    private fun observeManualKey(event: KeyEvent) {
        if (syntheticDispatchDepth.get() > 0) return
        val run = activeRun ?: return
        if (!run.recordInputsEnabled || run.currentState !is GameState.Running) return

        val nowMs = SystemClock.elapsedRealtime()
        when (event.action) {
            KeyEvent.ACTION_DOWN -> {
                val vk = AutomationKeyMap.androidKeyCodeToWin32Vk(event.keyCode)
                if (vk != 0) {
                    run.manualRecorder.onKeyDown(vk, event.repeatCount, nowMs)
                } else {
                    val cp = event.unicodeChar
                    if (cp > 0 && (cp and KeyCharacterMap.COMBINING_ACCENT) == 0 &&
                        (event.metaState and KeyEvent.META_CTRL_MASK) == 0 && cp != '\n'.code) {
                        run.manualRecorder.onText(String(Character.toChars(cp)), nowMs)
                    }
                }
            }
            KeyEvent.ACTION_UP -> {
                val vk = AutomationKeyMap.androidKeyCodeToWin32Vk(event.keyCode)
                if (vk != 0) {
                    run.manualRecorder.onKeyUp(vk, nowMs)
                }
            }
            KeyEvent.ACTION_MULTIPLE -> {
                if (event.keyCode == KeyEvent.KEYCODE_UNKNOWN && !event.characters.isNullOrEmpty()) {
                    run.manualRecorder.onText(event.characters, nowMs)
                }
            }
        }
    }

    @Suppress("DEPRECATION")
    private fun disableSystemWindowFitting() {
        window.setDecorFitsSystemWindows(false)
    }

    private fun applyImmersiveFullscreen() {
        window.insetsController?.apply {
            systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            hide(WindowInsets.Type.systemBars())
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) applyImmersiveFullscreen()
    }

    override fun onResume() {
        super.onResume()
        applyImmersiveFullscreen()
        surfaceView.onForeground()
    }

    override fun onPause() {
        activeRun?.let(::releaseHeldSyntheticInputs)
        surfaceView.onBackground()
        super.onPause()
    }

    override fun onDestroy() {
        activeRun?.let { teardownRun(it, reason = "Activity destroyed", finishActivity = false) }
        surfaceView.onSnapshot = {}
        surfaceView.close()
        setupExecutor.shutdownNow()
        replayExecutor.shutdownNow()
        ioExecutor.shutdown()
        runCatching { ioExecutor.awaitTermination(1_000L, TimeUnit.MILLISECONDS) }
        pixelCopyThread.quitSafely()
        super.onDestroy()
    }

    companion object {
        private const val TAG = "UmeshuAutomation"
        const val EXTRA_RUN_ID = "run_id"
        const val EXTRA_REPLAY_FILE = "replay_file"
        private const val POLL_INTERVAL_MS = 20L
        private const val MAIN_SYNC_TIMEOUT_MS = 5_000L
        private const val PIXEL_COPY_TIMEOUT_MS = 5_000L
        private const val SURFACE_READY_WAIT_MS = 5_000L
        private const val DEFAULT_CONTENT_WIDTH = 640
        private const val DEFAULT_CONTENT_HEIGHT = 480
    }
}
