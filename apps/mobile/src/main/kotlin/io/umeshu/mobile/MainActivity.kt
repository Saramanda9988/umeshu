package io.umeshu.mobile

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Bundle
import android.os.SystemClock
import android.view.Gravity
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
import io.umeshu.runtime.DeviceProbe
import io.umeshu.runtime.GameSession
import io.umeshu.runtime.RuntimeProbeRunner
import io.umeshu.runtime.UmeshuSurfaceView
import org.json.JSONObject
import java.io.File
import java.util.concurrent.Executors

class MainActivity : Activity() {
    private val workers = Executors.newFixedThreadPool(2)
    private lateinit var library: GameLibraryStore
    private lateinit var gameSession: GameSession
    private lateinit var surfaceView: UmeshuSurfaceView
    private lateinit var menuButton: Button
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
    private lateinit var testButton: Button
    private var targetFps = 60
    private var drawerOpen = true
    private var gameRunning = false
    private var backCallbackRegistered = false
    private val backCallback = OnBackInvokedCallback { setDrawerOpen(false) }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.setDecorFitsSystemWindows(false)
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
        }
        library = GameLibraryStore(applicationContext)
        surfaceView = UmeshuSurfaceView(this)
        gameSession = GameSession(this, surfaceView)
        targetFps = getSharedPreferences("umeshu_prefs", MODE_PRIVATE).getInt("target_fps", 60)
            .takeIf { it in FPS_PRESETS } ?: 60
        gameSession.setTargetFps(targetFps)

        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
        }
        root.addView(surfaceView, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))

        menuButton = Button(this).apply {
            text = "Menu"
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
            setOnClickListener { setDrawerOpen(!drawerOpen) }
        }
        val menuParams = FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.START).apply {
            setMargins(dp(12), dp(12), 0, 0)
        }
        root.addView(menuButton, menuParams)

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
        fpsButton = button("FPS: $targetFps") { cycleTargetFps() }
        importButton = button("Import Game") { pickGame() }
        stopButton = button("Stop") { gameSession.stop() }
        x86Button = button("GDI x86") { gameSession.launchGdiProbe("x86", 640, 480) }
        x64Button = button("GDI x64") { gameSession.launchGdiProbe("x64", 640, 480) }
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
            addView(buttonRow(gamesButton, fpsButton), LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = dp(4) })
            addView(buttonRow(importButton, stopButton), MATCH_PARENT, WRAP_CONTENT)
            addView(buttonRow(x86Button, x64Button), MATCH_PARENT, WRAP_CONTENT)
            addView(buttonRow(testButton, refreshButton), MATCH_PARENT, WRAP_CONTENT)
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
            (menuButton.layoutParams as FrameLayout.LayoutParams).apply {
                leftMargin = safe.left + dp(12)
                topMargin = safe.top + dp(12)
            }
            menuButton.requestLayout()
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
        surfaceView.onSnapshot = { if (drawerOpen) updateTelemetry() }
        gameSession.onStateChanged = { state -> onUi { showState(state) } }
        setDrawerOpen(savedInstanceState?.getBoolean("drawerOpen", true) ?: true)
        showState(gameSession.currentState)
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
        menuButton.visibility = if (open) View.GONE else View.VISIBLE
        menuButton.alpha = if (gameRunning) 0.45f else 0.85f
        syncBackCallback(open)
        if (open) {
            window.insetsController?.show(WindowInsets.Type.systemBars())
            updateTelemetry()
        } else {
            window.insetsController?.hide(WindowInsets.Type.systemBars())
            surfaceView.requestFocus()
        }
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

    private fun showState(state: GameSession.State) {
        sessionStatus.text = when (state) {
            GameSession.State.Idle -> "Idle"
            is GameSession.State.Preparing -> "Preparing · ${state.message}"
            is GameSession.State.Running -> "Running · ${state.title} · Wine PID ${state.winePid}"
            is GameSession.State.Exited -> "Exited · ${state.title} · ${state.exitCode ?: "unknown code"}"
            is GameSession.State.Failed -> "Failed · ${state.title}"
        }
        gameRunning = state is GameSession.State.Running
        when (state) {
            is GameSession.State.Running -> {
                setDrawerOpen(false)
                surfaceView.requestFocus()
            }
            is GameSession.State.Failed -> {
                notifyUser(listOfNotNull(state.error, state.logDir?.path).joinToString("\n"))
                setDrawerOpen(true)
            }
            is GameSession.State.Exited -> {
                notifyUser(listOfNotNull(state.summary, state.logDir?.path).joinToString("\n"))
                setDrawerOpen(true)
            }
            else -> menuButton.alpha = 0.85f
        }
        val active = state is GameSession.State.Preparing || state is GameSession.State.Running
        stopButton.isEnabled = active
        x86Button.isEnabled = !active
        x64Button.isEnabled = !active
    }

    private fun updateTelemetry() {
        val s = surfaceView.snapshot
        telemetry.text = "Frame ${s.frame} · Content ${s.contentWidth}×${s.contentHeight} · View ${s.width}×${s.height}" +
            " · Peers ${s.peerCount} · Renderer PID ${s.rendererPid ?: "—"} · ${s.deliveryReason ?: "Awaiting surface delivery"}"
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
            val text = runCatching { describeDevice(DeviceProbe.collect(applicationContext)) }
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
        val launchDirs = setOf(File(device.getString("nativeLibraryDir")), File(filesDir, "wine/bin"))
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
            "DXVK x86 ${staged(device.optBoolean("dxvkX86Staged"))} · DXVK x64 ${staged(device.optBoolean("dxvkX64Staged"))} · " +
            "Turnip ${staged(device.optBoolean("turnipStaged") && device.optBoolean("vkLoaderStaged"))}"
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
        val detected = profile ?: return detectError ?: "Game profile unavailable"
        val dlls = detected.toJson().optString("winedlloverrides").ifBlank { "none" }
        return "${detected.summary()}\nDLL overrides · $dlls"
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
                            val profile = entry.profile
                            if (profile == null) notifyUser(entry.description())
                            else gameSession.launchGame(entry.name, profile, entry.id)
                        }
                    }
                    dialog.show()
                }.onFailure { notifyUser("Library scan failed (${it.localizedMessage})") }
            }
        }
    }

    private fun runSelfTest() {
        testButton.isEnabled = false
        notifyUser("Self-test running…")
        workers.execute {
            val device = runCatching { DeviceProbe.collect(applicationContext) }
                .getOrElse { JSONObject().put("error", it.toString()) }
            val execution = runCatching { RuntimeProbeRunner(applicationContext).run() }
                .getOrElse { JSONObject().put("error", it.toString()) }
            val report = JSONObject().put("device", device).put("execution", execution)
            val outcomes = if (execution.has("error")) "Self-test failed (${execution.optString("error")})" else
                listOf("native", "x86", "x64").joinToString(" / ") { "$it ${execution.optJSONObject(it)?.optString("outcome") ?: "unknown"}" }
            val location = runCatching {
                val directory = File(getExternalFilesDir(null) ?: filesDir, "reports")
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
        surfaceView.onForeground()
        if (!drawerOpen) window.insetsController?.hide(WindowInsets.Type.systemBars())
    }

    override fun onPause() {
        surfaceView.onBackground()
        super.onPause()
    }

    override fun onDestroy() {
        syncBackCallback(false)
        gameSession.onStateChanged = {}
        surfaceView.onSnapshot = {}
        gameSession.close()
        surfaceView.close()
        workers.shutdown()
        super.onDestroy()
    }

    private fun cycleTargetFps() {
        val nextIndex = (FPS_PRESETS.indexOf(targetFps).takeIf { it >= 0 } ?: 0) + 1
        targetFps = FPS_PRESETS[nextIndex % FPS_PRESETS.size]
        fpsButton.text = "FPS: $targetFps"
        getSharedPreferences("umeshu_prefs", MODE_PRIVATE).edit().putInt("target_fps", targetFps).apply()
        gameSession.setTargetFps(targetFps)
        val state = gameSession.currentState
        if (state is GameSession.State.Running && state.profile.graphics == "cnc_ddraw") {
            notifyUser("Target FPS set to $targetFps (cnc-ddraw applies on next launch)")
        } else if (state is GameSession.State.Running && state.profile.graphics == "dxvk_vulkan") {
            notifyUser("Target FPS switched to $targetFps (live)")
        }
    }

    private companion object {
        const val PICK_GAME = 1001
        val FPS_PRESETS = intArrayOf(60, 45, 30)
    }
}
