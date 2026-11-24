package io.umeshu.mobile

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.SystemClock
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.widget.Button
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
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
    private lateinit var hud: ScrollView
    private lateinit var sessionStatus: TextView
    private lateinit var deviceStatus: TextView
    private lateinit var telemetry: TextView
    private lateinit var message: TextView
    private lateinit var toggle: Button
    private lateinit var compactStop: Button
    private lateinit var stopButton: Button
    private lateinit var x86Button: Button
    private lateinit var x64Button: Button
    private lateinit var importButton: Button
    private lateinit var refreshButton: Button
    private lateinit var gamesButton: Button
    private lateinit var testButton: Button
    private var hudVisible = true

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.setDecorFitsSystemWindows(false)
        library = GameLibraryStore(applicationContext)
        surfaceView = UmeshuSurfaceView(this)
        gameSession = GameSession(this, surfaceView)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setOnApplyWindowInsetsListener { view, insets ->
                val safe = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                view.setPadding(safe.left, safe.top, safe.right, safe.bottom)
                insets
            }
        }
        sessionStatus = TextView(this).apply {
            setSingleLine()
            ellipsize = TextUtils.TruncateAt.END
            accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE
        }
        toggle = button("Hide HUD") { setHudVisible(!hudVisible) }
        compactStop = button("Stop") { gameSession.stop() }
        val strip = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(8), 0, dp(4), 0)
            addView(sessionStatus, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            addView(compactStop)
            addView(toggle)
        }
        root.addView(strip, MATCH_PARENT, WRAP_CONTENT)

        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(8), 0, dp(8), dp(4))
        }
        deviceStatus = TextView(this)
        telemetry = TextView(this)
        message = TextView(this).apply { visibility = View.GONE }
        panel.addView(deviceStatus)
        panel.addView(telemetry)
        panel.addView(message)
        x86Button = button("GDI x86") { gameSession.launchGdiProbe("x86", 640, 480) }
        x64Button = button("GDI x64") { gameSession.launchGdiProbe("x64", 640, 480) }
        importButton = button("Import Game") { pickGame() }
        gamesButton = button("Games…") { openGames() }
        stopButton = button("Stop") { gameSession.stop() }
        testButton = button("Self-Test") { runSelfTest() }
        refreshButton = button("Refresh") { refreshStatus() }
        val actions = LinearLayout(this).apply {
            for (action in listOf(x86Button, x64Button, importButton, gamesButton, stopButton, testButton, refreshButton)) {
                addView(action)
            }
        }
        panel.addView(HorizontalScrollView(this).apply { addView(actions) }, MATCH_PARENT, WRAP_CONTENT)
        // Leave space for the game even with a landscape viewport or a large accessibility font.
        hud = object : ScrollView(this) {
            override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
                val limit = MeasureSpec.getSize(heightMeasureSpec) / 2
                super.onMeasure(widthMeasureSpec, MeasureSpec.makeMeasureSpec(limit, MeasureSpec.AT_MOST))
            }
        }.apply { addView(panel) }
        root.addView(hud, MATCH_PARENT, WRAP_CONTENT)
        root.addView(surfaceView, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        setContentView(root)
        window.insetsController?.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        surfaceView.isFocusableInTouchMode = true
        surfaceView.onSnapshot = { if (hudVisible) updateTelemetry() }
        gameSession.onStateChanged = { state -> onUi { showState(state) } }
        setHudVisible(savedInstanceState?.getBoolean("hudVisible", true) ?: true)
        showState(gameSession.currentState)
        refreshStatus()
    }

    private fun dp(value: Int) = (value * resources.displayMetrics.density + 0.5f).toInt()

    private fun button(label: String, action: () -> Unit) = Button(this).apply {
        text = label
        isAllCaps = false
        setOnClickListener { action() }
    }

    private fun setHudVisible(visible: Boolean) {
        hudVisible = visible
        hud.visibility = if (visible) View.VISIBLE else View.GONE
        toggle.text = if (visible) "Hide HUD" else "Show HUD"
        compactStop.visibility = if (visible) View.GONE else View.VISIBLE
        if (visible) {
            window.insetsController?.show(WindowInsets.Type.systemBars())
            updateTelemetry()
        } else {
            window.insetsController?.hide(WindowInsets.Type.systemBars())
            surfaceView.requestFocus()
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
        when (state) {
            is GameSession.State.Running -> surfaceView.requestFocus()
            is GameSession.State.Failed -> notifyUser(listOfNotNull(state.error, state.logDir?.path).joinToString("\n"))
            is GameSession.State.Exited -> notifyUser(listOfNotNull(state.summary, state.logDir?.path).joinToString("\n"))
            else -> Unit
        }
        val active = state is GameSession.State.Preparing || state is GameSession.State.Running
        compactStop.isEnabled = active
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
            "wineaaudio ${staged(device.optBoolean("wineAAudioPresent"))} · cnc-ddraw ${staged(device.optBoolean("cncDdrawStaged"))}"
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

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putBoolean("hudVisible", hudVisible)
    }

    override fun onResume() {
        super.onResume()
        surfaceView.onForeground()
    }

    override fun onPause() {
        surfaceView.onBackground()
        super.onPause()
    }

    override fun onDestroy() {
        gameSession.onStateChanged = {}
        surfaceView.onSnapshot = {}
        gameSession.close()
        surfaceView.close()
        workers.shutdown()
        super.onDestroy()
    }

    private companion object { const val PICK_GAME = 1001 }
}
