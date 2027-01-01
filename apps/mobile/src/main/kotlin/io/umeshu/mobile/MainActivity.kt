package io.umeshu.mobile

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.BatteryManager
import android.os.Bundle
import android.os.SystemClock
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import io.umeshu.runtime.DefaultUmeshuRuntime
import io.umeshu.runtime.DeviceProbe
import io.umeshu.runtime.FastForwardMode
import io.umeshu.runtime.GameFacts
import io.umeshu.runtime.GameHandle
import io.umeshu.runtime.GameSettings
import io.umeshu.runtime.GameState
import io.umeshu.runtime.LaunchPlan
import io.umeshu.runtime.LiveControlsPlan
import io.umeshu.runtime.LiveSettingsPatch
import io.umeshu.runtime.Resolution
import io.umeshu.runtime.RuntimeProbeRunner
import io.umeshu.runtime.ScalingMode
import io.umeshu.runtime.TouchMode
import io.umeshu.runtime.UmeshuHooks
import io.umeshu.runtime.UmeshuRuntime
import io.umeshu.runtime.UmeshuSurfaceView
import org.json.JSONObject
import java.io.File
import java.util.Locale
import java.util.concurrent.Executors
import kotlin.math.abs

class MainActivity : Activity() {
    private val workers = Executors.newFixedThreadPool(2)
    private lateinit var runtime: UmeshuRuntime
    private lateinit var library: GameLibraryStore
    private lateinit var surfaceView: UmeshuSurfaceView
    private lateinit var menuButton: Button
    private lateinit var quickControls: LinearLayout
    private lateinit var ffOverlayButton: Button
    private lateinit var kbOverlayButton: Button
    private lateinit var hudOverlay: TextView
    private lateinit var scrim: View
    private lateinit var drawer: ScrollView
    private lateinit var drawerContent: LinearLayout
    private lateinit var sessionStatus: TextView
    private lateinit var deviceStatus: TextView
    private lateinit var telemetry: TextView
    private lateinit var message: TextView
    private lateinit var stopButton: Button
    private lateinit var x86Button: Button
    private lateinit var x64Button: Button
    private lateinit var importButton: Button
    private lateinit var refreshButton: Button
    private lateinit var gamesButton: Button
    private lateinit var fpsButton: Button
    private lateinit var scaleButton: Button
    private lateinit var touchButton: Button
    private lateinit var ffModeButton: Button
    private lateinit var hudButton: Button
    private lateinit var keyboardButton: Button
    private lateinit var testButton: Button
    private var activeHandle: GameHandle? = null
    private var currentState: GameState = GameState.Idle
    private var launchToken = 0
    private var batteryManager: BatteryManager? = null
    private var targetFps = 60
    private var currentScaling = ScalingMode.FIT
    private var currentTouchMode = TouchMode.DIRECT
    private var currentFastForwardMode = FastForwardMode.HOLD
    private var hudEnabled = false
    private var drawerOpen = true
    private var gameRunning = false
    private var activityResumed = false
    private var telemetryScheduled = false
    private var lastPluggedState: Boolean? = null
    private val powerSamples = ArrayDeque<Double>()
    private var lastPowerDrawerText = "Power sampling…"
    private var backCallbackRegistered = false
    private val backCallback = OnBackInvokedCallback { setDrawerOpen(false) }
    private val telemetryTick = Runnable {
        telemetryScheduled = false
        if (!activityResumed || isDestroyed || isFinishing) return@Runnable
        samplePower()
        scheduleTelemetryIfNeeded()
    }
    private val sessionHooks = object : UmeshuHooks {
        override fun beforeLaunch(plan: LaunchPlan): LaunchPlan {
            val env = LinkedHashMap(plan.env)
            env["UMESHU_MANAGER"] = "mobile"
            return plan.copy(env = env)
        }

        override fun afterLaunch(handle: GameHandle, plan: LaunchPlan) {
            onUi {
                activeHandle = handle
                currentScaling = plan.presentation.scaling
                scaleButton.text = scaleButtonLabel()
                currentTouchMode = plan.presentation.touchMode
                touchButton.text = touchButtonLabel()
                currentFastForwardMode = plan.presentation.fastForwardMode
                ffModeButton.text = ffModeButtonLabel()
                updateFfOverlayLabel()
                fpsButton.visibility = if (plan.liveControls.supportsLiveFps) View.VISIBLE else View.GONE
                val initialFps = plan.liveControls.initialTargetFps
                if (initialFps != null) {
                    targetFps = initialFps
                    fpsButton.text = fpsButtonLabel()
                }
            }
        }

        override fun onLifecycle(state: GameState) {
            onUi { showState(state) }
        }

        override fun onExit(title: String, exitCode: Int?, abnormal: Boolean, logDir: File?) {
            onUi {
                val handleState = activeHandle?.state()
                if (handleState !is GameState.Running && handleState !is GameState.Preparing) {
                    activeHandle = null
                }
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.setDecorFitsSystemWindows(false)
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
        }
        runtime = DefaultUmeshuRuntime(this)
        library = GameLibraryStore(applicationContext, runtime)
        batteryManager = getSystemService(BatteryManager::class.java)
        surfaceView = UmeshuSurfaceView(this)
        val prefs = getSharedPreferences("umeshu_prefs", MODE_PRIVATE)
        targetFps = prefs.getInt("target_fps", 60)
            .takeIf { it in LiveControlsPlan.fpsPresets } ?: 60
        currentScaling = ScalingMode.fromWire(prefs.getString("scaling_mode", ScalingMode.FIT.wire))
        currentTouchMode = TouchMode.fromWire(prefs.getString("touch_mode", TouchMode.DIRECT.wire))
        currentFastForwardMode = FastForwardMode.fromWire(prefs.getString("fast_forward_mode", FastForwardMode.HOLD.wire))
        hudEnabled = prefs.getBoolean("power_hud_enabled", false)
        surfaceView.setScalingMode(currentScaling)
        surfaceView.setTouchMode(currentTouchMode)
        surfaceView.setFastForwardMode(currentFastForwardMode)

        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
        }
        root.addView(surfaceView, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))

        fun floatingChip(label: String): Button = Button(this).apply {
            text = label
            isAllCaps = false
            setTextColor(Color.WHITE)
            textSize = 13f
            minWidth = 0
            minimumWidth = 0
            minHeight = 0
            minimumHeight = 0
            setPadding(dp(12), dp(6), dp(12), dp(6))
            background = GradientDrawable().apply {
                setColor(Color.argb(176, 20, 24, 32))
                cornerRadius = dp(8).toFloat()
                setStroke(dp(1), Color.argb(90, 255, 255, 255))
            }
        }

        menuButton = floatingChip("Menu").apply {
            setOnClickListener { setDrawerOpen(!drawerOpen) }
        }
        ffOverlayButton = floatingChip("FF").apply {
            setOnTouchListener { view, event ->
                if (currentFastForwardMode != FastForwardMode.HOLD) return@setOnTouchListener false
                when (event.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        surfaceView.setFastForwardActive(true)
                        updateFfOverlayLabel()
                        true
                    }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        surfaceView.setFastForwardActive(false)
                        updateFfOverlayLabel()
                        if (event.actionMasked == MotionEvent.ACTION_UP) view.performClick()
                        true
                    }
                    else -> false
                }
            }
            setOnClickListener {
                if (currentFastForwardMode == FastForwardMode.TOGGLE) {
                    surfaceView.toggleFastForward()
                    updateFfOverlayLabel()
                }
            }
        }
        kbOverlayButton = floatingChip("KB").apply {
            setOnClickListener { surfaceView.toggleSoftKeyboard() }
        }
        quickControls = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(menuButton)
            addView(ffOverlayButton, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { marginStart = dp(6) })
            addView(kbOverlayButton, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { marginStart = dp(6) })
        }
        val menuParams = FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.START).apply {
            setMargins(dp(12), dp(12), 0, 0)
        }
        root.addView(quickControls, menuParams)

        hudOverlay = TextView(this).apply {
            setTextColor(Color.argb(235, 230, 242, 255))
            typeface = Typeface.MONOSPACE
            textSize = 11.5f
            isClickable = false
            isFocusable = false
            setPadding(dp(10), dp(5), dp(10), dp(5))
            background = GradientDrawable().apply {
                setColor(Color.argb(168, 20, 24, 32))
                cornerRadius = dp(8).toFloat()
                setStroke(dp(1), Color.argb(72, 255, 255, 255))
            }
            visibility = View.GONE
        }
        val hudParams = FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.RIGHT).apply {
            setMargins(0, dp(14), dp(28), 0)
        }
        root.addView(hudOverlay, hudParams)

        scrim = View(this).apply {
            setBackgroundColor(Color.argb(140, 0, 0, 0))
            isClickable = true
            setOnClickListener { setDrawerOpen(false) }
        }
        root.addView(scrim, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))

        val titleView = TextView(this).apply {
            text = "Umeshu"
            textSize = 18f
            setTypeface(typeface, Typeface.BOLD)
            setTextColor(Color.WHITE)
        }
        val closeButton = button("Close") { setDrawerOpen(false) }
        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(titleView, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            addView(closeButton)
        }

        sessionStatus = TextView(this).apply {
            setTextColor(Color.WHITE)
            textSize = 13f
            accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE
            setPadding(0, dp(8), 0, dp(4))
        }
        deviceStatus = TextView(this).apply {
            setTextColor(Color.argb(220, 225, 232, 242))
            textSize = 12f
            setPadding(0, dp(4), 0, dp(4))
        }
        telemetry = TextView(this).apply {
            setTextColor(Color.argb(200, 185, 205, 225))
            textSize = 11.5f
            setPadding(0, dp(4), 0, dp(6))
        }
        message = TextView(this).apply {
            setTextColor(Color.argb(240, 255, 225, 165))
            textSize = 12f
            setPadding(0, dp(4), 0, dp(8))
            visibility = View.GONE
        }

        gamesButton = button("Games…") { openGames() }
        importButton = button("Import Game") { pickGame() }
        fpsButton = button(fpsButtonLabel()) { cycleTargetFps() }
        scaleButton = button(scaleButtonLabel()) { cycleScalingMode() }
        touchButton = button(touchButtonLabel()) { cycleTouchMode() }
        ffModeButton = button(ffModeButtonLabel()) { cycleFastForwardMode() }
        stopButton = button("Stop") {
            launchToken++
            val handle = activeHandle
            if (handle != null) {
                handle.stop()
            } else if (currentState is GameState.Preparing) {
                showState(GameState.Idle)
            }
        }
        hudButton = button(hudButtonLabel()) { toggleHud() }
        keyboardButton = button("Keyboard") {
            setDrawerOpen(false)
            surfaceView.showSoftKeyboard()
        }
        x86Button = button("GDI x86") {
            launchToken++
            activeHandle = runtime.launchGdiProbe("x86", 640, 480, surfaceView, sessionHooks)
        }
        x64Button = button("GDI x64") {
            launchToken++
            activeHandle = runtime.launchGdiProbe("x64", 640, 480, surfaceView, sessionHooks)
        }
        testButton = button("Self-Test") { runSelfTest() }
        refreshButton = button("Refresh") { refreshStatus() }

        drawerContent = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(12), dp(12), dp(12), dp(12))
            addView(header, MATCH_PARENT, WRAP_CONTENT)
            addView(sessionStatus, MATCH_PARENT, WRAP_CONTENT)
            addView(deviceStatus, MATCH_PARENT, WRAP_CONTENT)
            addView(telemetry, MATCH_PARENT, WRAP_CONTENT)
            addView(message, MATCH_PARENT, WRAP_CONTENT)
            addView(buttonRow(gamesButton, importButton), LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(4) })
            addView(buttonRow(fpsButton, scaleButton), MATCH_PARENT, WRAP_CONTENT)
            addView(buttonRow(touchButton, ffModeButton), MATCH_PARENT, WRAP_CONTENT)
            addView(buttonRow(stopButton, hudButton), MATCH_PARENT, WRAP_CONTENT)
            addView(buttonRow(keyboardButton, refreshButton), MATCH_PARENT, WRAP_CONTENT)
            addView(buttonRow(x86Button, x64Button), MATCH_PARENT, WRAP_CONTENT)
            addView(testButton, MATCH_PARENT, WRAP_CONTENT)
        }

        drawer = ScrollView(this).apply {
            setBackgroundColor(Color.argb(232, 18, 22, 30))
            isClickable = true
            isFillViewport = true
            addView(drawerContent, MATCH_PARENT, WRAP_CONTENT)
        }
        val drawerWidth = minOf(dp(300), (resources.displayMetrics.widthPixels * 0.85f).toInt().coerceAtLeast(dp(240)))
        root.addView(drawer, FrameLayout.LayoutParams(drawerWidth, MATCH_PARENT, Gravity.START))

        root.setOnApplyWindowInsetsListener { _, insets ->
            val safe = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
            (quickControls.layoutParams as FrameLayout.LayoutParams).apply {
                leftMargin = safe.left + dp(12)
                topMargin = safe.top + dp(12)
            }
            quickControls.requestLayout()
            (hudOverlay.layoutParams as FrameLayout.LayoutParams).apply {
                rightMargin = safe.right + dp(28)
                topMargin = safe.top + dp(14)
            }
            hudOverlay.requestLayout()
            drawerContent.setPadding(
                safe.left + dp(12),
                safe.top + dp(12),
                dp(12),
                safe.bottom + dp(12),
            )
            insets
        }

        setContentView(root)
        window.insetsController?.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        surfaceView.isFocusableInTouchMode = true
        surfaceView.onSnapshot = {
            updateFfOverlayLabel()
            if (drawerOpen) updateTelemetry()
        }
        setDrawerOpen(savedInstanceState?.getBoolean("drawerOpen", true) ?: true)
        showState(GameState.Idle)
        refreshStatus()
    }

    private fun dp(value: Int) = (value * resources.displayMetrics.density + 0.5f).toInt()

    private fun button(label: String, action: () -> Unit) = Button(this).apply {
        text = label
        isAllCaps = false
        setOnClickListener { action() }
    }

    private fun buttonRow(first: Button, second: Button) = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        addView(first, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f).apply { marginEnd = dp(4) })
        addView(second, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f).apply { marginStart = dp(4) })
    }

    private fun setDrawerOpen(open: Boolean) {
        drawerOpen = open
        val vis = if (open) View.VISIBLE else View.GONE
        scrim.visibility = vis
        drawer.visibility = vis
        quickControls.visibility = if (open) View.GONE else View.VISIBLE
        val chipAlpha = if (gameRunning) 0.45f else 0.85f
        menuButton.alpha = chipAlpha
        ffOverlayButton.alpha = chipAlpha
        kbOverlayButton.alpha = chipAlpha
        val gameVis = if (gameRunning) View.VISIBLE else View.GONE
        ffOverlayButton.visibility = gameVis
        kbOverlayButton.visibility = gameVis
        hudOverlay.visibility = if (hudEnabled && !open) View.VISIBLE else View.GONE
        syncBackCallback(open)
        if (open) {
            surfaceView.releaseHeldInputs()
            surfaceView.hideSoftKeyboard()
            window.insetsController?.show(WindowInsets.Type.systemBars())
            updateTelemetry()
        } else {
            window.insetsController?.hide(WindowInsets.Type.systemBars())
            surfaceView.requestFocus()
        }
        syncTelemetryTicker()
    }

    private fun syncBackCallback(register: Boolean) {
        if (register && !backCallbackRegistered) {
            onBackInvokedDispatcher.registerOnBackInvokedCallback(
                OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                backCallback,
            )
            backCallbackRegistered = true
        } else if (!register && backCallbackRegistered) {
            onBackInvokedDispatcher.unregisterOnBackInvokedCallback(backCallback)
            backCallbackRegistered = false
        }
    }

    private fun showState(state: GameState) {
        currentState = state
        sessionStatus.text = when (state) {
            GameState.Idle -> "Idle"
            is GameState.Preparing -> "Preparing · ${state.message}"
            is GameState.Running -> "Running · ${state.title} · Wine PID ${state.winePid}"
            is GameState.Exited -> "Exited · ${state.title} · ${state.exitCode ?: "unknown code"}"
            is GameState.Failed -> "Failed · ${state.title}"
        }
        gameRunning = state is GameState.Running
        when (state) {
            is GameState.Running -> {
                setDrawerOpen(false)
                surfaceView.requestFocus()
            }
            is GameState.Failed -> {
                notifyUser(listOfNotNull(state.error, state.logDir?.path).joinToString("\n"))
                setDrawerOpen(true)
            }
            is GameState.Exited -> {
                notifyUser(listOfNotNull(state.summary, state.logDir?.path).joinToString("\n"))
                setDrawerOpen(true)
            }
            else -> {
                menuButton.alpha = 0.85f
                ffOverlayButton.visibility = View.GONE
                kbOverlayButton.visibility = View.GONE
                updateFfOverlayLabel()
            }
        }
        val active = state is GameState.Preparing || state is GameState.Running
        if (!active) fpsButton.visibility = View.VISIBLE
        stopButton.isEnabled = active
        x86Button.isEnabled = !active
        x64Button.isEnabled = !active
    }

    private fun updateTelemetry() {
        val s = surfaceView.snapshot
        telemetry.text = "Frame ${s.frame} · Content ${s.contentWidth}×${s.contentHeight} · View ${s.width}×${s.height}" +
            " · Scale ${s.scalingMode.wire} · Touch ${s.touchMode.wire} · FF ${s.fastForwardMode.wire}" +
            " · Peers ${s.peerCount} · Renderer PID ${s.rendererPid ?: "—"}" +
            " · ${s.deliveryReason ?: "Awaiting surface delivery"}" +
            "\n$lastPowerDrawerText"
    }

    private fun shouldTickTelemetry() = activityResumed && (drawerOpen || hudEnabled)

    private fun syncTelemetryTicker() {
        if (shouldTickTelemetry()) {
            samplePower()
            scheduleTelemetryIfNeeded()
        } else {
            telemetry.removeCallbacks(telemetryTick)
            telemetryScheduled = false
            powerSamples.clear()
            lastPluggedState = null
        }
    }

    private fun scheduleTelemetryIfNeeded() {
        if (telemetryScheduled || !shouldTickTelemetry()) return
        telemetryScheduled = true
        telemetry.postDelayed(telemetryTick, POWER_POLL_INTERVAL_MS)
    }

    private fun samplePower() {
        val snap = readPowerSnapshot()
        if (lastPluggedState != snap.plugged) {
            powerSamples.clear()
            lastPluggedState = snap.plugged
        }
        val avgWatts = if (!snap.plugged && snap.watts != null) {
            if (powerSamples.size >= POWER_AVG_WINDOW) powerSamples.removeFirst()
            powerSamples.addLast(snap.watts)
            if (powerSamples.size >= 2) powerSamples.average() else null
        } else {
            null
        }
        lastPowerDrawerText = formatPowerDrawer(snap, avgWatts)
        if (drawerOpen) updateTelemetry()
        if (hudEnabled) hudOverlay.text = formatPowerHud(snap)
    }

    private fun readPowerSnapshot(): PowerSnapshot {
        val rawUa = runCatching {
            batteryManager?.getIntProperty(BatteryManager.BATTERY_PROPERTY_CURRENT_NOW)
        }.getOrNull()
        val currentUa = rawUa?.takeIf { it != Int.MIN_VALUE }
        val intent = runCatching {
            applicationContext.registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        }.getOrNull()
        val voltageRaw = intent?.getIntExtra(BatteryManager.EXTRA_VOLTAGE, -1) ?: -1
        val volts = when {
            voltageRaw > 100_000 -> voltageRaw / 1_000_000.0
            voltageRaw > 0 -> voltageRaw / 1_000.0
            else -> null
        }
        val tempRaw = intent?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Int.MIN_VALUE) ?: Int.MIN_VALUE
        val tempC = if (tempRaw != Int.MIN_VALUE) tempRaw / 10.0 else null
        val level = intent?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
        val scale = intent?.getIntExtra(BatteryManager.EXTRA_SCALE, 100) ?: 100
        val levelPct = if (level >= 0 && scale > 0) (level * 100) / scale else null
        val plugged = (intent?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 0) != 0
        val status = intent?.getIntExtra(BatteryManager.EXTRA_STATUS, BatteryManager.BATTERY_STATUS_UNKNOWN)
            ?: BatteryManager.BATTERY_STATUS_UNKNOWN
        val currentMa = currentUa?.let { abs(it.toDouble()) / 1_000.0 }
        val watts = if (currentUa != null && volts != null) (abs(currentUa.toDouble()) / 1_000_000.0) * volts else null
        return PowerSnapshot(watts, currentMa, tempC, levelPct, plugged, status)
    }

    private fun formatPowerDrawer(snap: PowerSnapshot, avgWatts: Double?): String {
        val parts = mutableListOf<String>()
        if (snap.plugged) {
            val state = when (snap.status) {
                BatteryManager.BATTERY_STATUS_FULL -> "Full (Plugged)"
                BatteryManager.BATTERY_STATUS_CHARGING -> "Charging"
                else -> "Plugged"
            }
            val bat = snap.watts?.let { "bat ${String.format(Locale.US, "%.2f", it)} W · " } ?: ""
            parts += "Power $state (${bat}unplug for load)"
        } else if (snap.watts != null) {
            val avg = avgWatts?.let { " (avg ${String.format(Locale.US, "%.2f", it)} W)" } ?: ""
            parts += "Power ${String.format(Locale.US, "%.2f", snap.watts)} W$avg"
            snap.currentMa?.let { parts += "${String.format(Locale.US, "%.0f", it)} mA" }
        } else {
            parts += "Power unavailable"
        }
        snap.tempC?.let { parts += "${String.format(Locale.US, "%.1f", it)}°C" }
        snap.levelPct?.let { parts += "$it%" }
        return parts.joinToString(" · ")
    }

    private fun formatPowerHud(snap: PowerSnapshot): String {
        val parts = mutableListOf<String>()
        if (snap.plugged) {
            val label = if (snap.status == BatteryManager.BATTERY_STATUS_CHARGING) "Charging" else "Plugged"
            parts += label
            snap.watts?.let { parts += "${String.format(Locale.US, "%.2f", it)} W" }
        } else if (snap.watts != null) {
            parts += "${String.format(Locale.US, "%.2f", snap.watts)} W"
            snap.currentMa?.let { parts += "${String.format(Locale.US, "%.0f", it)} mA" }
        } else {
            parts += "Power n/a"
        }
        snap.tempC?.let { parts += "${String.format(Locale.US, "%.1f", it)}°C" }
        return parts.joinToString(" · ")
    }

    private fun hudButtonLabel() = if (hudEnabled) "Power HUD: On" else "Power HUD: Off"

    private fun toggleHud() {
        hudEnabled = !hudEnabled
        hudButton.text = hudButtonLabel()
        getSharedPreferences("umeshu_prefs", MODE_PRIVATE).edit().putBoolean("power_hud_enabled", hudEnabled).apply()
        hudOverlay.visibility = if (hudEnabled && !drawerOpen) View.VISIBLE else View.GONE
        syncTelemetryTicker()
    }

    private fun notifyUser(text: String) {
        message.text = text
        message.visibility = View.VISIBLE
    }

    private fun onUi(update: () -> Unit) = runOnUiThread { if (!isDestroyed && !isFinishing) update() }

    private fun refreshStatus() {
        refreshButton.isEnabled = false
        deviceStatus.text = "Checking device and runtime…"
        workers.execute {
            val text = runCatching { describeDevice(DeviceProbe.collect(applicationContext, runtime.config)) }
                .getOrElse { "Device status unavailable (${it.localizedMessage})" }
            val games = runCatching { library.listGames() }
            onUi {
                deviceStatus.text = text
                games.onSuccess { gamesButton.text = "Games… (${it.size})" }
                    .onFailure { notifyUser("Library scan failed (${it.localizedMessage})") }
                refreshButton.isEnabled = true
            }
        }
    }

    private fun describeDevice(device: JSONObject): String {
        val files = device.getJSONArray("stagedFiles")
        val paths = List(files.length()) { File(files.getString(it)) }
        val launchDirs = setOf(File(device.getString("nativeLibraryDir")), File(runtime.config.wineDir, "bin"))
        val launchers = paths.filter { it.parentFile in launchDirs }.map { it.name }
        val wine = launchers.any { it in setOf("wine", "libwine_unix.so", "libwine.so") } &&
            launchers.any { it in setOf("wineserver", "libwineserver.so") }
        fun staged(present: Boolean) = if (present) "staged" else "missing"
        fun field(key: String) = device.optString(key).ifBlank { "unknown" }
        return "${field("model")} · ${field("socModel")} · ${field("gpu")} · API ${field("apiLevel")}\n" +
            "Wine ${staged(wine)} · FEX x86 ${staged(paths.any { it.name == "libwow64fex.dll" })} · " +
            "FEX x64 ${staged(paths.any { it.name == "libarm64ecfex.dll" })}\n" +
            "wineandroid ${staged(device.optBoolean("wineAndroidPresent"))} · " +
            "wineaaudio ${staged(device.optBoolean("wineAAudioPresent"))} · cnc-ddraw ${staged(device.optBoolean("cncDdrawStaged"))}\n" +
            "DXVK x86 ${staged(device.optBoolean("dxvkX86Staged"))} · " +
            "DXVK ARM64EC ${staged(device.optBoolean("dxvkArm64ecStaged"))} · DXVK x64 ${staged(device.optBoolean("dxvkX64Staged"))} · " +
            "Turnip ${staged(device.optBoolean("turnipStaged") && device.optBoolean("vkLoaderStaged"))}\n" +
            "Native audio ${staged(device.optBoolean("umeshuAudioStaged"))} · " +
            "Native media ${staged(device.optBoolean("umeshuMediaStaged"))} · " +
            "FFmpeg ${staged(device.optBoolean("ffmpegStaged") && device.optBoolean("wineDmoPresent"))}"
    }

    @Suppress("DEPRECATION")
    private fun pickGame() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).addFlags(
            Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION
        )
        runCatching { startActivityForResult(intent, PICK_GAME) }
            .onFailure { notifyUser("Cannot open the folder picker (${it.localizedMessage})") }
    }

    @Deprecated("Framework activity result callback")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != PICK_GAME || resultCode != RESULT_OK || data == null) return
        val uri = data.data ?: return
        val readGrant = data.flags and Intent.FLAG_GRANT_READ_URI_PERMISSION
        if (readGrant != 0 && data.flags and Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION != 0) {
            runCatching { contentResolver.takePersistableUriPermission(uri, readGrant) }
        }
        importGame(uri)
    }

    private fun importGame(uri: Uri) {
        importButton.isEnabled = false
        notifyUser("Importing game…")
        workers.execute {
            var lastProgress = 0L
            val result = library.importFromTreeUri(uri) { progress ->
                val now = SystemClock.uptimeMillis()
                if (now - lastProgress >= 200) {
                    lastProgress = now
                    onUi { notifyUser(progress) }
                }
            }
            val games = result.mapCatching { library.listGames() }
            onUi {
                importButton.isEnabled = true
                result.onSuccess { entry ->
                    notifyUser("Imported ${entry.name}\n${entry.description()}")
                    games.onSuccess { gamesButton.text = "Games… (${it.size})" }
                        .onFailure { notifyUser("Imported ${entry.name}. Library scan failed (${it.localizedMessage})") }
                }.onFailure { notifyUser("Import failed (${it.localizedMessage})") }
            }
        }
    }

    private fun GameEntry.description(): String {
        val detected = facts ?: return detectError ?: "Game profile unavailable"
        return "${detected.summary()}\n${settings.summary(detected)}"
    }

    private fun GameSettings.summary(facts: GameFacts? = null): String {
        val parts = mutableListOf(
            "Res: ${formatResolution(virtualDesktop)}",
            "Scale: ${formatScalingMode(scaling)}",
            "FPS: ${formatFpsSetting(frameRateCap)}",
        )
        if (graphicsOverride != "auto") parts += "Gfx: ${formatGraphicsOverride(graphicsOverride)}"
        if (textLocale != null) parts += "Locale: ${formatLocale(textLocale)}"
        if (turnip != "auto") parts += "Turnip: ${formatTriState(turnip)}"
        if (fexTso != "auto") parts += "TSO: ${formatTriState(fexTso)}"
        if (touchMode != TouchMode.DIRECT.wire) parts += "Touch: ${formatTouchMode(TouchMode.fromWire(touchMode))}"
        if (fastForwardMode != FastForwardMode.HOLD.wire) parts += "FF: ${formatFastForwardMode(FastForwardMode.fromWire(fastForwardMode))}"
        if (executable != null && executable != facts?.primaryExecutable) parts += "Exe: $executable"
        return parts.joinToString(" · ")
    }

    private fun openGames() {
        gamesButton.isEnabled = false
        workers.execute {
            val result = runCatching { library.listGames() }
            onUi {
                gamesButton.isEnabled = true
                result.onSuccess { games ->
                    gamesButton.text = "Games… (${games.size})"
                    val dialog = AlertDialog.Builder(this).setTitle("Games")
                        .setNegativeButton("Close", null).setNeutralButton("Rescan") { _, _ -> openGames() }
                    if (games.isEmpty()) dialog.setMessage("Import a game folder or place it in the app’s external files/games directory.")
                    else {
                        val labels = games.map { "${it.name}\n${it.description()}" }.toTypedArray()
                        dialog.setItems(labels) { _, index ->
                            val entry = games[index]
                            if (entry.facts == null) notifyUser(entry.description())
                            else showGameActions(entry)
                        }
                    }
                    dialog.show()
                }.onFailure { notifyUser("Library scan failed (${it.localizedMessage})") }
            }
        }
    }

    private fun showGameActions(entry: GameEntry) {
        val facts = entry.facts ?: run {
            notifyUser(entry.description())
            return
        }
        val execName = entry.settings.executable ?: facts.primaryExecutable
        val details = buildString {
            append(facts.summary())
            append("\nExecutable: ")
            append(execName)
            if (facts.proxyDlls.isNotEmpty()) {
                append("\nProxy DLLs: ")
                append(facts.proxyDlls.joinToString(", "))
            }
            append("\n")
            append(entry.settings.summary(facts))
        }
        AlertDialog.Builder(this)
            .setTitle(entry.name)
            .setMessage(details)
            .setPositiveButton("Launch") { _, _ -> launchGame(entry) }
            .setNeutralButton("Settings") { _, _ -> showGameSettings(entry) }
            .setNegativeButton("Close", null)
            .show()
    }

    private fun showGameSettings(entry: GameEntry) {
        val s = entry.settings
        val facts = entry.facts
        val rows = mutableListOf<Pair<String, () -> Unit>>(
            "Resolution: ${formatResolution(s.virtualDesktop)}" to {
                val options = listOf<Pair<String, Resolution?>>(
                    "Auto" to null,
                    "1280×720" to Resolution(1280, 720),
                    "1920×1080" to Resolution(1920, 1080),
                    "800×600" to Resolution(800, 600),
                )
                pickOption("Resolution", options, s.virtualDesktop) { value ->
                    saveGameSettings(entry, s.copy(virtualDesktop = value)) { showGameSettings(it) }
                }
            },
            "Scaling: ${formatScalingMode(s.scaling)}" to {
                val options = listOf(
                    "Fit" to ScalingMode.FIT,
                    "Integer" to ScalingMode.INTEGER,
                    "Stretch" to ScalingMode.STRETCH,
                    "Fill" to ScalingMode.FILL,
                )
                pickOption("Scaling", options, s.scaling) { value ->
                    saveGameSettings(entry, s.copy(scaling = value)) { showGameSettings(it) }
                }
            },
            "FPS Cap: ${formatFpsSetting(s.frameRateCap)}" to {
                val options = listOf<Pair<String, Int?>>(
                    "Auto (Global: ${formatFpsValue(targetFps)})" to null,
                ) + LiveControlsPlan.fpsPresets.map { fps ->
                    (if (fps == 0) "Unlimited" else fps.toString()) to fps
                }
                pickOption("FPS Cap", options, s.frameRateCap) { value ->
                    saveGameSettings(entry, s.copy(frameRateCap = value)) { showGameSettings(it) }
                }
            },
            "Graphics: ${formatGraphicsOverride(s.graphicsOverride)}" to {
                val options = listOf(
                    "Auto" to "auto",
                    "DXVK" to "dxvk",
                    "cnc-ddraw" to "cnc_ddraw",
                    "GDI" to "gdi",
                )
                pickOption("Graphics", options, s.graphicsOverride) { value ->
                    saveGameSettings(entry, s.copy(graphicsOverride = value)) { showGameSettings(it) }
                }
            },
            "Locale: ${formatLocale(s.textLocale)}" to {
                val options = listOf<Pair<String, String?>>(
                    "Auto" to null,
                    "SJIS (Japanese)" to "ja_jp_sjis",
                    "GBK (Simplified Chinese)" to "zh_cn_gbk",
                    "Big5 (Traditional Chinese)" to "zh_tw_big5",
                    "UTF-8" to "utf8",
                )
                pickOption("Locale", options, s.textLocale) { value ->
                    saveGameSettings(entry, s.copy(textLocale = value)) { showGameSettings(it) }
                }
            },
            "Turnip: ${formatTriState(s.turnip)}" to {
                val options = listOf(
                    "Auto" to "auto",
                    "On" to "on",
                    "Off" to "off",
                )
                pickOption("Turnip", options, s.turnip) { value ->
                    saveGameSettings(entry, s.copy(turnip = value)) { showGameSettings(it) }
                }
            },
            "FEX TSO: ${formatTriState(s.fexTso)}" to {
                val options = listOf(
                    "Auto" to "auto",
                    "On" to "on",
                    "Off" to "off",
                )
                pickOption("FEX TSO", options, s.fexTso) { value ->
                    saveGameSettings(entry, s.copy(fexTso = value)) { showGameSettings(it) }
                }
            },
            "Touch Mode: ${formatTouchMode(TouchMode.fromWire(s.touchMode))}" to {
                val options = listOf(
                    "Direct Touch" to TouchMode.DIRECT.wire,
                    "Relative Trackpad" to TouchMode.TRACKPAD.wire,
                )
                pickOption("Touch Mode", options, s.touchMode) { value ->
                    saveGameSettings(entry, s.copy(touchMode = value)) { showGameSettings(it) }
                }
            },
            "Fast-Forward: ${formatFastForwardMode(FastForwardMode.fromWire(s.fastForwardMode))}" to {
                val options = listOf(
                    "Hold" to FastForwardMode.HOLD.wire,
                    "Toggle" to FastForwardMode.TOGGLE.wire,
                )
                pickOption("Fast-Forward", options, s.fastForwardMode) { value ->
                    saveGameSettings(entry, s.copy(fastForwardMode = value)) { showGameSettings(it) }
                }
            },
        )
        if (facts != null && facts.executables.size > 1) {
            val currentExe = s.executable ?: "Auto (${facts.primaryExecutable})"
            rows += "Executable: $currentExe" to {
                val options = buildList<Pair<String, String?>> {
                    add("Auto (${facts.primaryExecutable})" to null)
                    for (candidate in facts.executables) {
                        val label = candidate.arch?.let { "${candidate.relPath} ($it)" } ?: candidate.relPath
                        add(label to candidate.relPath)
                    }
                }
                pickOption("Executable", options, s.executable) { value ->
                    saveGameSettings(entry, s.copy(executable = value)) { showGameSettings(it) }
                }
            }
        }
        val labels = rows.map { it.first }.toTypedArray()
        AlertDialog.Builder(this)
            .setTitle("${entry.name} · Settings")
            .setItems(labels) { _, index -> rows[index].second() }
            .setPositiveButton("Launch") { _, _ -> launchGame(entry) }
            .setNeutralButton("Reset") { _, _ ->
                saveGameSettings(entry, GameSettings()) { showGameSettings(it) }
            }
            .setNegativeButton("Back") { _, _ -> showGameActions(entry) }
            .show()
    }

    private fun <T> pickOption(
        title: String,
        options: List<Pair<String, T>>,
        current: T,
        onSelected: (T) -> Unit,
    ) {
        val labels = options.map { it.first }.toTypedArray()
        val checked = options.indexOfFirst { it.second == current }
        AlertDialog.Builder(this)
            .setTitle(title)
            .setSingleChoiceItems(labels, checked) { dialog, which ->
                dialog.dismiss()
                onSelected(options[which].second)
            }
            .setNegativeButton("Cancel", null)
            .show()
    }

    private fun saveGameSettings(
        entry: GameEntry,
        newSettings: GameSettings,
        onSaved: (GameEntry) -> Unit,
    ) {
        val updated = entry.copy(settings = newSettings)
        workers.execute {
            val result = runCatching { library.saveSettings(entry.id, newSettings) }
            onUi {
                result.onSuccess { onSaved(updated) }
                    .onFailure { notifyUser("Failed to save settings (${it.localizedMessage ?: it})") }
            }
        }
    }

    private fun launchGame(entry: GameEntry) {
        val facts = entry.facts
        if (facts == null) {
            notifyUser(entry.description())
            return
        }
        val effectiveSettings = entry.settings.copy(
            prefixId = entry.settings.prefixId ?: entry.id,
            frameRateCap = entry.settings.frameRateCap ?: targetFps,
        )
        val token = ++launchToken
        showState(GameState.Preparing("Planning ${entry.name}…"))
        workers.execute {
            val planResult = runtime.plan(facts, effectiveSettings)
            onUi {
                if (token != launchToken) return@onUi
                planResult.onSuccess { plan ->
                    if (plan.warnings.isNotEmpty()) {
                        notifyUser(plan.warnings.joinToString("\n"))
                    }
                    activeHandle = runtime.launch(entry.name, entry.dir, plan, surfaceView, sessionHooks)
                }.onFailure { err ->
                    showState(GameState.Idle)
                    notifyUser("Launch plan failed (${err.localizedMessage ?: err})")
                }
            }
        }
    }

    private fun runSelfTest() {
        testButton.isEnabled = false
        notifyUser("Self-test running…")
        workers.execute {
            val device = runCatching { DeviceProbe.collect(applicationContext, runtime.config) }
                .getOrElse { JSONObject().put("error", it.toString()) }
            val execution = runCatching { RuntimeProbeRunner(applicationContext, runtime.config).run() }
                .getOrElse { JSONObject().put("error", it.toString()) }
            val report = JSONObject().put("device", device).put("execution", execution)
            val outcomes = if (execution.has("error")) "Self-test failed (${execution.optString("error")})" else
                listOf("native", "x86", "x64").joinToString(" / ") { "$it ${execution.optJSONObject(it)?.optString("outcome") ?: "unknown"}" }
            val location = runCatching {
                val directory = runtime.config.reportsDir
                check(directory.mkdirs() || directory.isDirectory) { "Cannot create $directory" }
                val file = File(directory, "runtime-probe-${System.currentTimeMillis()}.json")
                file.writeText(report.toString(2))
                "Saved reports/${file.name}"
            }.getOrElse { "Report could not be saved (${it.localizedMessage})" }
            onUi {
                notifyUser("$outcomes\n$location")
                testButton.isEnabled = true
            }
        }
    }

    @Deprecated("Framework back navigation")
    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        if (drawerOpen) {
            setDrawerOpen(false)
            return
        }
        super.onBackPressed()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putBoolean("drawerOpen", drawerOpen)
    }

    override fun onResume() {
        super.onResume()
        activityResumed = true
        surfaceView.onForeground()
        if (!drawerOpen) window.insetsController?.hide(WindowInsets.Type.systemBars())
        syncTelemetryTicker()
    }

    override fun onPause() {
        activityResumed = false
        syncTelemetryTicker()
        surfaceView.onBackground()
        super.onPause()
    }

    override fun onDestroy() {
        activityResumed = false
        telemetry.removeCallbacks(telemetryTick)
        telemetryScheduled = false
        syncBackCallback(false)
        surfaceView.onSnapshot = {}
        activeHandle?.stop()
        activeHandle = null
        runtime.close()
        surfaceView.close()
        workers.shutdown()
        super.onDestroy()
    }

    private fun fpsButtonLabel() = "FPS: ${formatFpsValue(targetFps)}"

    private fun scaleButtonLabel() = "Scale: ${formatScalingMode(currentScaling)}"

    private fun touchButtonLabel() = "Touch: ${formatTouchMode(currentTouchMode)}"

    private fun ffModeButtonLabel() = "FF: ${formatFastForwardMode(currentFastForwardMode)}"

    private fun updateFfOverlayLabel() {
        ffOverlayButton.text = if (surfaceView.snapshot.fastForwardActive) "FF ●" else "FF"
    }

    private fun cycleTargetFps() {
        targetFps = LiveControlsPlan.nextFpsPreset(targetFps)
        fpsButton.text = fpsButtonLabel()
        getSharedPreferences("umeshu_prefs", MODE_PRIVATE).edit().putInt("target_fps", targetFps).apply()
        val handle = activeHandle
        if (handle != null && currentState is GameState.Running) {
            val label = formatFpsValue(targetFps)
            val result = handle.updateLiveSettings(LiveSettingsPatch(frameRateCap = targetFps))
            if (result.isSuccess) {
                notifyUser("Target FPS switched to $label (live)")
            } else if (handle.plan?.liveControls?.supportsLiveFps != true) {
                val gfx = handle.plan?.graphics ?: "current backend"
                notifyUser("Target FPS set to $label ($gfx applies on next launch)")
            } else {
                notifyUser("Target FPS update failed (${result.exceptionOrNull()?.localizedMessage ?: "unknown error"})")
            }
        }
    }

    private fun cycleScalingMode() {
        val modes = ScalingMode.entries
        val nextIndex = (modes.indexOf(currentScaling).takeIf { it >= 0 } ?: 0) + 1
        currentScaling = modes[nextIndex % modes.size]
        scaleButton.text = scaleButtonLabel()
        getSharedPreferences("umeshu_prefs", MODE_PRIVATE).edit()
            .putString("scaling_mode", currentScaling.wire)
            .apply()
        val handle = activeHandle
        if (handle != null && (currentState is GameState.Running || currentState is GameState.Preparing)) {
            handle.updateLiveSettings(LiveSettingsPatch(scaling = currentScaling))
                .onSuccess {
                    if (drawerOpen) updateTelemetry()
                    notifyUser("Scaling switched to ${formatScalingMode(currentScaling)} (live)")
                }
                .onFailure {
                    notifyUser("Scaling update failed (${it.localizedMessage ?: it})")
                }
        } else {
            surfaceView.setScalingMode(currentScaling)
            if (drawerOpen) updateTelemetry()
        }
    }

    private fun cycleTouchMode() {
        val modes = TouchMode.entries
        val nextIndex = (modes.indexOf(currentTouchMode).takeIf { it >= 0 } ?: 0) + 1
        currentTouchMode = modes[nextIndex % modes.size]
        touchButton.text = touchButtonLabel()
        getSharedPreferences("umeshu_prefs", MODE_PRIVATE).edit()
            .putString("touch_mode", currentTouchMode.wire)
            .apply()
        val handle = activeHandle
        if (handle != null && (currentState is GameState.Running || currentState is GameState.Preparing)) {
            handle.updateLiveSettings(LiveSettingsPatch(touchMode = currentTouchMode))
                .onSuccess {
                    if (drawerOpen) updateTelemetry()
                    notifyUser("Touch mode switched to ${formatTouchMode(currentTouchMode)} (live)")
                }
                .onFailure {
                    notifyUser("Touch mode update failed (${it.localizedMessage ?: it})")
                }
        } else {
            surfaceView.setTouchMode(currentTouchMode)
            if (drawerOpen) updateTelemetry()
        }
    }

    private fun cycleFastForwardMode() {
        val modes = FastForwardMode.entries
        val nextIndex = (modes.indexOf(currentFastForwardMode).takeIf { it >= 0 } ?: 0) + 1
        currentFastForwardMode = modes[nextIndex % modes.size]
        ffModeButton.text = ffModeButtonLabel()
        getSharedPreferences("umeshu_prefs", MODE_PRIVATE).edit()
            .putString("fast_forward_mode", currentFastForwardMode.wire)
            .apply()
        val handle = activeHandle
        if (handle != null && (currentState is GameState.Running || currentState is GameState.Preparing)) {
            handle.updateLiveSettings(LiveSettingsPatch(fastForwardMode = currentFastForwardMode))
                .onSuccess {
                    updateFfOverlayLabel()
                    if (drawerOpen) updateTelemetry()
                    notifyUser("Fast-forward switched to ${formatFastForwardMode(currentFastForwardMode)} (live)")
                }
                .onFailure {
                    notifyUser("Fast-forward update failed (${it.localizedMessage ?: it})")
                }
        } else {
            surfaceView.setFastForwardMode(currentFastForwardMode)
            updateFfOverlayLabel()
            if (drawerOpen) updateTelemetry()
        }
    }

    private fun formatResolution(resolution: Resolution?): String =
        resolution?.let { "${it.width}×${it.height}" } ?: "Auto"

    private fun formatScalingMode(mode: ScalingMode): String = when (mode) {
        ScalingMode.FIT -> "Fit"
        ScalingMode.INTEGER -> "Integer"
        ScalingMode.STRETCH -> "Stretch"
        ScalingMode.FILL -> "Fill"
    }

    private fun formatTouchMode(mode: TouchMode): String = when (mode) {
        TouchMode.DIRECT -> "Direct"
        TouchMode.TRACKPAD -> "Trackpad"
    }

    private fun formatFastForwardMode(mode: FastForwardMode): String = when (mode) {
        FastForwardMode.HOLD -> "Hold"
        FastForwardMode.TOGGLE -> "Toggle"
    }

    private fun formatFpsValue(fps: Int): String = if (fps == 0) "Unlim" else "$fps"

    private fun formatFpsSetting(fps: Int?): String = when (fps) {
        null -> "Auto"
        0 -> "Unlimited"
        else -> "$fps"
    }

    private fun formatGraphicsOverride(value: String): String = when (value) {
        "dxvk" -> "DXVK"
        "dxmt" -> "DXMT (Metal)"
        "cnc_ddraw" -> "cnc-ddraw"
        "gdi" -> "GDI"
        else -> "Auto"
    }

    private fun formatLocale(value: String?): String = when (value) {
        "ja_jp_sjis" -> "SJIS"
        "zh_cn_gbk" -> "GBK"
        "zh_tw_big5" -> "Big5"
        "utf8" -> "UTF-8"
        null -> "Auto"
        else -> value
    }

    private fun formatTriState(value: String): String = when (value) {
        "on" -> "On"
        "off" -> "Off"
        else -> "Auto"
    }

    private data class PowerSnapshot(
        val watts: Double?,
        val currentMa: Double?,
        val tempC: Double?,
        val levelPct: Int?,
        val plugged: Boolean,
        val status: Int,
    )

    private companion object {
        const val PICK_GAME = 1001
        const val POWER_POLL_INTERVAL_MS = 1000L
        const val POWER_AVG_WINDOW = 5
    }
}
