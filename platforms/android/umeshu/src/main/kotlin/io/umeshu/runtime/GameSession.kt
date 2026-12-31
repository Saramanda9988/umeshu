package io.umeshu.runtime

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.system.Os
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.RandomAccessFile
import java.nio.file.Files
import java.util.concurrent.CancellationException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.FutureTask
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.thread
import kotlin.concurrent.withLock

internal fun wineCommand(loader: String, executable: File, args: List<String>): List<String> = buildList {
    add(loader)
    if (executable.extension.equals("bat", ignoreCase = true)) {
        add("cmd.exe")
        add("/c")
        val batch = "Z:" + executable.absolutePath.replace('/', '\\')
        // Match the desktop launcher. Keep cmd /c from stripping the first and last quotes.
        if (batch.any { it == ' ' || it == '\t' } &&
            args.any { arg -> arg.isEmpty() || arg.any { it == ' ' || it == '\t' || it == '"' } }) {
            add("@")
        }
        add(batch)
    } else {
        add(executable.absolutePath)
    }
    addAll(args)
}

internal class GameSession(
    context: Context,
    private val config: UmeshuRuntimeConfig = UmeshuRuntimeConfig.default(context),
    private val validatePlan: (LaunchPlan) -> Result<Unit>,
) : AutoCloseable {
    constructor(context: Context, validatePlan: (LaunchPlan) -> Result<Unit>) :
        this(context, UmeshuRuntimeConfig.default(context), validatePlan)

    private val context = context.applicationContext
    private val main = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private var closed = false
    private var currentHandle: ActiveHandle? = null

    @Synchronized
    fun activeHandle(): GameHandle? = currentHandle

    private class Request {
        // The worker sleeps until either Wine exits or a caller requests shutdown.
        val finishedOrStopping = CountDownLatch(1)
        @Volatile var stopRequested = false
            private set

        @Synchronized fun stop() {
            if (finishedOrStopping.count == 0L) return
            stopRequested = true
            finishedOrStopping.countDown()
        }

        @Synchronized fun finished() {
            finishedOrStopping.countDown()
        }

        fun checkActive() {
            if (stopRequested) throw CancellationException("Launch stopped")
        }
    }

    private inner class ActiveHandle(
        private val request: Request,
        private val surfaceView: UmeshuSurfaceView,
        initialPlan: LaunchPlan?,
    ) : GameHandle, DiagnosticSource {
        @Volatile var collector: DiagnosticCollector? = null
        @Volatile override var pid: Int? = null
        @Volatile override var plan: LaunchPlan? = initialPlan
        @Volatile var prefix: File? = null
        @Volatile var currentState: GameState = GameState.Idle

        override fun stop() {
            request.stop()
        }

        override fun state(): GameState = currentState

        override fun diagnosticSnapshot(): SessionDiagnostics? =
            currentState.diagnostics ?: collector?.snapshot(pid)

        override fun updateLiveSettings(patch: LiveSettingsPatch): Result<Unit> {
            val stateSnapshot = currentState
            if (request.stopRequested || stateSnapshot is GameState.Exited || stateSnapshot is GameState.Failed) {
                return Result.failure(IllegalStateException("Game session is not active"))
            }
            if (patch.scaling != null || patch.touchMode != null || patch.fastForwardMode != null ||
                patch.upscaler != null || patch.damageOverlay != null || patch.frameDedup != null) {
                val viewResult = runCatching {
                    runOnMainSync {
                        patch.scaling?.let(surfaceView::setScalingMode)
                        patch.touchMode?.let(surfaceView::setTouchMode)
                        patch.fastForwardMode?.let(surfaceView::setFastForwardMode)
                        patch.upscaler?.let(surfaceView::setUpscalerMode)
                        patch.damageOverlay?.let(surfaceView::setDamageOverlay)
                        patch.frameDedup?.let(surfaceView::setFrameDedupEnabled)
                    }
                }
                if (viewResult.isFailure) return viewResult
            }
            patch.frameRateCap?.let { fps ->
                val activePrefix = prefix
                    ?: return Result.failure(IllegalStateException("Game session prefix is not ready"))
                val activePlan = plan
                    ?: return Result.failure(IllegalStateException("Game launch plan is not ready"))
                return PrefixManager(context, config).updateLiveTargetFps(activePrefix, activePlan, fps)
            }
            return Result.success(Unit)
        }
    }

    private fun runOnMainSync(action: () -> Unit) {
        if (Looper.myLooper() == Looper.getMainLooper()) {
            action()
        } else {
            val task = FutureTask(action)
            check(main.post(task)) { "Android main looper has stopped" }
            task.get()
        }
    }

    private fun publish(handle: ActiveHandle, hooks: UmeshuHooks, state: GameState, after: (() -> Unit)? = null) {
        handle.currentState = state
        if (state is GameState.Exited || state is GameState.Failed) {
            synchronized(this) {
                if (currentHandle === handle) currentHandle = null
            }
        }
        main.post {
            hooks.onLifecycle(state)
            after?.invoke()
        }
    }

    @Synchronized
    fun launch(
        title: String,
        gameDir: File,
        plan: LaunchPlan,
        surfaceView: UmeshuSurfaceView,
        hooks: UmeshuHooks,
    ): GameHandle = launchDeferred(title, surfaceView, hooks, initialPlan = plan) {
        gameDir to plan
    }

    @Synchronized
    fun launchDeferred(
        title: String,
        surfaceView: UmeshuSurfaceView,
        hooks: UmeshuHooks,
        initialPlan: LaunchPlan? = null,
        resolveTarget: () -> Pair<File, LaunchPlan>,
    ): GameHandle {
        val next = Request()
        val activeHandle = ActiveHandle(next, surfaceView, initialPlan)
        if (closed) {
            val failed = GameState.Failed(title, "UmeshuRuntime is closed", null)
            publish(activeHandle, hooks, failed) {
                hooks.onExit(title, null, true, null)
            }
            return activeHandle
        }
        synchronized(ownership) {
            latest?.stop()
            latest = next
        }
        currentHandle = activeHandle
        worker.execute {
            // A replacement Activity can launch before the old Activity finishes asynchronous cleanup.
            sessionLock.withLock {
                if (next.stopRequested) {
                    val exited = GameState.Exited(title, null, false, "Stopped $title before launch", null)
                    publish(activeHandle, hooks, exited) {
                        hooks.onExit(title, null, false, null)
                    }
                } else {
                    supervise(title, surfaceView, hooks, resolveTarget, next, activeHandle)
                }
            }
            synchronized(ownership) {
                if (latest === next) latest = null
            }
        }
        return activeHandle
    }

    @Synchronized
    fun stop() {
        currentHandle?.stop()
    }

    @Synchronized
    override fun close() {
        closed = true
        stop()
        worker.shutdown()
    }

    private fun supervise(
        title: String,
        surfaceView: UmeshuSurfaceView,
        hooks: UmeshuHooks,
        resolveTarget: () -> Pair<File, LaunchPlan>,
        request: Request,
        activeHandle: ActiveHandle,
    ) {
        val collector = DiagnosticCollector(context.cacheDir)
        activeHandle.collector = collector
        val listener = hooks as? UmeshuDiagnosticListener
        fun notifyDiagnostic(event: JSONObject) {
            if (listener != null) main.post { listener.onDiagnostic(event) }
        }
        val prefixes = PrefixManager(context, config, request::checkActive).apply { diagnosticSocket = collector.socket }
        var phase = "plan"
        var entryPid: Int? = null
        var serverStopped: Boolean? = null
        var waiterFailure: Exception? = null
        var gameDir: File? = null
        var effectivePlan: LaunchPlan? = activeHandle.plan
        var logDir: File? = null
        var prefix: File? = null
        var env: Map<String, String>? = null
        var socket: File? = null
        var hostHandle = 0L
        var presenterDiagnostic: JSONObject? = null
        var attached = false
        var child: Process? = null
        val waiterLock = Any()
        var cleaningUp = false
        var sessionWaiter: Process? = null
        var handedOffToSession = false
        var exitCode: Int? = null
        var failure: Throwable? = null
        val frameCallback: (SurfaceSnapshot) -> Unit = { snap -> hooks.onFrame(snap) }

        try {
            publish(activeHandle, hooks, GameState.Preparing("Preparing $title"))
            val logs = config.logRoot
            Files.createDirectories(logs.toPath())
            var ts = System.currentTimeMillis()
            while (File(logs, "session-$ts").exists()) ts++
            logDir = File(logs, "session-$ts")
            check(logDir.mkdir()) { "Cannot create $logDir" }

            val (resolvedDir, initialPlan) = resolveTarget()
            gameDir = resolvedDir
            val planAfterHook = hooks.beforeLaunch(initialPlan)
            validatePlan(planAfterHook).getOrThrow()
            effectivePlan = planAfterHook
            activeHandle.plan = planAfterHook

            val executableFile = File(resolvedDir, planAfterHook.executable)
            check(executableFile.isFile) { "Missing game executable $executableFile" }
            val workingDirFile = if (planAfterHook.workingDir == ".") {
                resolvedDir
            } else {
                File(resolvedDir, planAfterHook.workingDir)
            }
            check(workingDirFile.isDirectory) { "Missing working directory $workingDirFile" }

            prefix = prefixes.prefixDir(planAfterHook.prefixId)
            activeHandle.prefix = prefix
            request.checkActive()

            phase = "prepare"
            prefixes.ensureReady(prefix, resolvedDir, planAfterHook, logDir, hooks) { message ->
                request.checkActive()
                publish(activeHandle, hooks, GameState.Preparing(message))
            }.getOrThrow()
            request.checkActive()

            phase = "surface"
            socket = File(config.cacheDir, "u${System.nanoTime().toString(16)}.sock")
            env = prefixes.buildWineEnv(prefix, planAfterHook, socket.path)

            hostHandle = UmeshuHostBridge.nativeCreateHostSession(socket.path, 640, 480)
            check(hostHandle != 0L) { "Cannot create host socket $socket" }
            val status = UmeshuHostBridge.nativeStartHostLoop(
                hostHandle,
                planAfterHook.display.virtualWidth,
                planAfterHook.display.virtualHeight,
                planAfterHook.display.maxRefreshMhz,
            )
            check(status >= 0) { "Cannot start host loop ($status)" }

            attached = true // attachSession can throw after it stores the handle.
            runOnMainSync {
                surfaceView.onFramePresented = frameCallback
                surfaceView.setBackend(planAfterHook.surfaceBackend)
                surfaceView.setUseTurnip(planAfterHook.useTurnip)
                surfaceView.setScalingMode(planAfterHook.presentation.scaling)
                surfaceView.setUpscalerMode(planAfterHook.presentation.upscalerMode)
                surfaceView.setDamageOverlay(planAfterHook.env["UMESHU_DAMAGE_OVERLAY"] == "1")
                val dedup = planAfterHook.env["UMESHU_VK_DEDUP"]?.lowercase()
                surfaceView.setFrameDedupEnabled(dedup !in listOf("0", "off", "false"))
                surfaceView.setTouchMode(planAfterHook.presentation.touchMode)
                surfaceView.setFastForwardMode(planAfterHook.presentation.fastForwardMode)
                surfaceView.attachSession(hostHandle)
            }
            request.checkActive()

            phase = "wineserver"
            prefixes.runCommand(
                listOf(env.getValue("WINESERVER"), "-p2"),
                env,
                prefix,
                File(logDir, "wineserver.log"),
                10,
            )
            request.checkActive()

            phase = "spawn"
            val command = wineCommand(env.getValue("WINELOADER"), executableFile, planAfterHook.args)
            val builder = ProcessBuilder(command)
                .directory(workingDirFile)
                .redirectInput(File("/dev/null"))
                .redirectOutput(File(logDir, "stdout.log"))
                .redirectError(File(logDir, "stderr.log"))
            builder.environment().putAll(env)
            val process = builder.start()
            child = process
            val winePid = processId(process)
            activeHandle.pid = winePid.takeIf { it > 0 }
            entryPid = activeHandle.pid
            phase = "wait"

            publish(
                activeHandle,
                hooks,
                GameState.Running(title, planAfterHook, winePid, socket.path),
            ) {
                hooks.afterLaunch(activeHandle, planAfterHook)
            }

            val waitPrefix = requireNotNull(prefix)
            val waitEnv = requireNotNull(env)
            val waitLogDir = requireNotNull(logDir)
            val waitHostHandle = hostHandle
            thread(name = "umeshu-wine-wait") {
                try {
                    process.waitFor()
                    if (!request.stopRequested) {
                        // A launcher may exit before its child attaches to the host.
                        // Keep the server alive even when the first snapshot has no peers.
                        fun observeHandoff() {
                            if (waitHostHandle == 0L) return
                            synchronized(waiterLock) {
                                if (cleaningUp || handedOffToSession || request.stopRequested) return
                                val stats = LongArray(8)
                                handedOffToSession = UmeshuHostBridge.nativeGetHostSnapshot(waitHostHandle, stats) &&
                                    stats[4] > 0L
                            }
                        }
                        observeHandoff()
                        val waiter = synchronized(waiterLock) {
                            if (cleaningUp || request.stopRequested) null else {
                                ProcessBuilder(listOf(waitEnv.getValue("WINESERVER"), "-w"))
                                    .directory(waitPrefix)
                                    .redirectInput(File("/dev/null"))
                                    .redirectErrorStream(true)
                                    .redirectOutput(File(waitLogDir, "wineserver-session-wait.log"))
                                    .apply { environment().putAll(waitEnv) }
                                    .start()
                                    .also { sessionWaiter = it }
                            }
                        }
                        if (waiter != null) {
                            while (!request.stopRequested && !waiter.waitFor(250, TimeUnit.MILLISECONDS)) {
                                observeHandoff()
                                if (synchronized(waiterLock) { handedOffToSession }) break
                            }
                            val waitStatus = waiter.waitFor()
                            if (waitStatus != 0 && !request.stopRequested) {
                                throw CommandFailure("wineserver -w exited with $waitStatus", waitStatus)
                            }
                        }
                    }
                } catch (e: Exception) {
                    synchronized(waiterLock) {
                        if (!cleaningUp && !request.stopRequested) waiterFailure = e
                    }
                } finally {
                    request.finished()
                }
            }
            if (listener == null) request.finishedOrStopping.await()
            else while (!request.finishedOrStopping.await(250, TimeUnit.MILLISECONDS)) {
                collector.poll(entryPid, ::notifyDiagnostic)
            }
            synchronized(waiterLock) { waiterFailure }?.let { throw it }
        } catch (_: CancellationException) {
            // The caller stopped a launch while the prefix or host was being prepared.
        } catch (e: Exception) {
            failure = e
        } catch (e: LinkageError) {
            failure = e
        } finally {
            failure?.let { collector.failure(phase, it) }
            fun cleanup(action: () -> Unit) {
                runCatching(action).onFailure {
                    collector.failure("cleanup", it)
                    if (failure == null) failure = it else failure?.addSuppressed(it)
                }
            }
            request.finished()
            val waiter = synchronized(waiterLock) {
                cleaningUp = true
                sessionWaiter.also { sessionWaiter = null }
            }
            waiter?.let { proc ->
                cleanup {
                    if (proc.isAlive) {
                        proc.destroyForcibly()
                        proc.waitFor(2, TimeUnit.SECONDS)
                    }
                }
            }
            if (request.stopRequested && hostHandle != 0L) {
                cleanup {
                    UmeshuHostBridge.nativeSendLifecycleCmd(
                        hostHandle,
                        UmeshuProtocol.LIFECYCLE_REQUEST_SHUTDOWN,
                        Int.MAX_VALUE,
                    )
                }
            }
            child?.let { process ->
                cleanup {
                    if (process.isAlive && !process.waitFor(1500, TimeUnit.MILLISECONDS)) {
                        process.destroyForcibly()
                    }
                    exitCode = process.waitFor()
                }
            }
            if (prefix != null) {
                cleanup {
                    if (env != null) {
                        serverStopped = false
                        prefixes.killWineServer(prefix, env)
                        serverStopped = true
                    }
                    prefixes.releaseDisc(prefix)
                }
            }
            if (hostHandle != 0L) {
                runCatching {
                    val stats = LongArray(8)
                    if (UmeshuHostBridge.nativeGetHostSnapshot(hostHandle, stats)) collector.surface(stats)
                }
            }
            if (attached) {
                cleanup {
                    runOnMainSync {
                        if (surfaceView.onFramePresented === frameCallback) {
                            surfaceView.onFramePresented = null
                        }
                        surfaceView.detachSession()
                    }
                }
            }
            if (hostHandle != 0L) {
                presenterDiagnostic = runCatching {
                    UmeshuHostBridge.nativeGetPresenterDiagnostic(hostHandle)?.let { JSONObject(it) }
                }.getOrNull()
                cleanup { UmeshuHostBridge.nativeDestroyHostSession(hostHandle) }
            }
            socket?.let { cleanup { Files.deleteIfExists(it.toPath()) } }
            activeHandle.pid = null
            activeHandle.prefix = null
        }

        val stopped = request.stopRequested
        val hostHandoff = synchronized(waiterLock) { handedOffToSession }
        val payload = collector.finish(entryPid, exitCode, stopped, hostHandoff, presenterDiagnostic)
            .put("private_server_stopped", serverStopped)
            .put("stopped", stopped)
            .put("missing_runtime_dlls", JSONArray(effectivePlan?.missingRuntimeDlls.orEmpty()))
            .put("presenter_diagnostic", presenterDiagnostic ?: JSONObject.NULL)
        val handedOff = payload.optBoolean("handed_off", hostHandoff)
        payload.put("handed_off", handedOff)
        activeHandle.collector = null
        val diagnostics = SessionDiagnostics.fromJson(payload)
        val guestFailure = payload.optBoolean("guest_failure")
        val sessionAbnormal = guestFailure || failure != null || (!stopped && !handedOff && exitCode != 0)
        val summary = when {
            guestFailure -> {
                val event = diagnostics.primary
                val message = event?.optString("message")?.takeIf { it.isNotBlank() } ?: "$title failed"
                event?.optString("module")?.takeIf { it.isNotBlank() }?.let { "$message: $it" } ?: message
            }
            failure != null -> failure?.message ?: failure.toString()
            stopped -> "Stopped $title"
            sessionAbnormal -> "$title exited with code $exitCode"
            else -> "$title exited normally"
        }
        val reportError = logDir?.let { dir ->
            runCatching {
                writeReport(dir, title, gameDir, effectivePlan, exitCode, sessionAbnormal, stopped, summary, diagnostics)
            }.exceptionOrNull()
        }
        val abnormal = sessionAbnormal || reportError != null
        if (reportError != null) {
            val id = diagnostics.events.optJSONObject(diagnostics.events.length() - 1)?.optLong("id")?.plus(1) ?: 1L
            diagnostics.events.put(JSONObject().put("phase", "report").put("code", "host.report.write_failed")
                .put("source", "host").put("evidence", "host").put("severity", "error").put("id", id))
            if (diagnostics.primaryId == null) payload.put("primary_id", id)
        }
        payload.put("report_saved", reportError == null && logDir != null)
        if (listener != null) collector.dispatch(payload, ::notifyDiagnostic)
        val detail = if (reportError == null) {
            summary
        } else {
            "$summary. Could not write session report: ${reportError.message}"
        }
        val finalState = if (failure != null) {
            GameState.Failed(title, detail, logDir, diagnostics)
        } else {
            GameState.Exited(title, exitCode, abnormal, detail, logDir, diagnostics)
        }
        publish(activeHandle, hooks, finalState) {
            hooks.onExit(title, exitCode, abnormal, logDir)
        }
    }

    private fun processId(process: Process): Int {
        val textPid = Regex("\\bpid=(\\d+)").find(process.toString())?.groupValues?.get(1)?.toIntOrNull()
        return textPid ?: runCatching {
            process.javaClass.getDeclaredField("pid").apply { isAccessible = true }.getInt(process)
        }.getOrDefault(-1)
    }

    private fun writeReport(
        logDir: File,
        title: String,
        gameDir: File?,
        plan: LaunchPlan?,
        exitCode: Int?,
        abnormal: Boolean,
        stopped: Boolean,
        summary: String,
        diagnostics: SessionDiagnostics,
    ) {
        fun tail(name: String): String {
            val file = File(logDir, name)
            if (!file.isFile) return ""
            return RandomAccessFile(file, "r").use { input ->
                val length = input.length()
                val size = minOf(length, 8192L).toInt()
                input.seek(length - size)
                String(ByteArray(size).also(input::readFully), Charsets.UTF_8)
            }
        }
        val reports = config.reportsDir
        Files.createDirectories(reports.toPath())
        val json = JSONObject()
            .put("title", title)
            .put("diagnostics", diagnostics.toJson())
            .put("plan", plan?.toJson() ?: JSONObject.NULL)
            .put("missingRuntimeDlls", JSONArray(diagnostics.missingRuntimeDlls))
            .put("presenterDiagnostic", diagnostics.presenterDiagnostic ?: JSONObject.NULL)
            .put("gameDir", gameDir?.path ?: JSONObject.NULL)
            .put("exitCode", exitCode ?: JSONObject.NULL)
            .put("abnormal", abnormal)
            .put("stopRequested", stopped)
            .put("summary", summary)
            .put("logDir", logDir.path)
            .put("stdoutTail", tail("stdout.log"))
            .put("stderrTail", tail("stderr.log"))
        val target = File(reports, "game-${logDir.name}.json")
        val temp = File.createTempFile(".session-", null, reports)
        try {
            temp.writeText(json.toString(2))
            Os.rename(temp.path, target.path)
        } finally {
            temp.delete()
        }
    }

    private companion object {
        val ownership = Any()
        var latest: Request? = null
        val sessionLock = ReentrantLock(true)
    }
}
