package io.umeshu.mobile

import android.app.Activity
import android.os.Bundle
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowInsets
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import io.umeshu.runtime.DeviceProbe
import io.umeshu.runtime.RuntimeProbeRunner
import io.umeshu.runtime.UmeshuSurfaceView
import org.json.JSONObject
import java.io.File
import java.util.concurrent.Executors

class MainActivity : Activity() {
    private val workers = Executors.newFixedThreadPool(2)
    private lateinit var surfaceView: UmeshuSurfaceView
    private lateinit var deviceStatus: TextView
    private lateinit var testStatus: TextView
    private lateinit var refreshButton: Button
    private lateinit var testButton: Button

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.setDecorFitsSystemWindows(false)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setOnApplyWindowInsetsListener { view, insets ->
                val safe = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                view.setPadding(safe.left, safe.top, safe.right, safe.bottom)
                insets
            }
        }
        val hud = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val pad = (8 * resources.displayMetrics.density).toInt()
            setPadding(pad, pad, pad, 0)
        }
        deviceStatus = TextView(this)
        testStatus = TextView(this).apply {
            accessibilityLiveRegion = android.view.View.ACCESSIBILITY_LIVE_REGION_POLITE
        }
        testButton = Button(this).apply {
            text = "Run Self-Test"
            isAllCaps = false
            setOnClickListener { runSelfTest() }
        }
        refreshButton = Button(this).apply {
            text = "Refresh Status"
            isAllCaps = false
            setOnClickListener { refreshStatus() }
        }
        val actions = LinearLayout(this).apply {
            addView(testButton)
            addView(refreshButton)
        }
        hud.addView(deviceStatus)
        hud.addView(testStatus)
        hud.addView(actions)
        root.addView(hud, MATCH_PARENT, WRAP_CONTENT)
        surfaceView = UmeshuSurfaceView(this)
        root.addView(surfaceView, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        setContentView(root)
        refreshStatus()
    }

    private fun refreshStatus() {
        refreshButton.isEnabled = false
        deviceStatus.text = "Checking device and runtime…"
        workers.execute {
            val text = runCatching { describeDevice(DeviceProbe.collect(applicationContext)) }
                .getOrElse { "Device status unavailable (${it.localizedMessage})" }
            runOnUiThread {
                if (!isDestroyed) {
                    deviceStatus.text = text
                    refreshButton.isEnabled = true
                }
            }
        }
    }

    private fun describeDevice(device: JSONObject): String {
        val files = device.getJSONArray("stagedFiles")
        val paths = (0 until files.length()).map { File(files.getString(it)) }
        val launchDirs = setOf(File(device.getString("nativeLibraryDir")), File(filesDir, "wine/bin"))
        val launchers = paths.filter { it.parentFile in launchDirs }.map { it.name }
        val wine = launchers.any { it in setOf("wine", "libwine_unix.so", "libwine.so") } &&
            launchers.any { it in setOf("wineserver", "libwineserver.so") }
        fun staged(present: Boolean) = if (present) "staged" else "missing"
        fun field(key: String) = device.optString(key).ifBlank { "unknown" }
        return "${field("model")} · ${field("socModel")} · ${field("gpu")} · API ${field("apiLevel")}\n" +
            "Wine launchers ${staged(wine)} · FEX x86 ${staged(paths.any { it.name == "libwow64fex.dll" })} · " +
            "FEX x64 ${staged(paths.any { it.name == "libarm64ecfex.dll" })}"
    }

    private fun runSelfTest() {
        testButton.isEnabled = false
        testStatus.text = "Self-test running…"
        workers.execute {
            val device = runCatching { DeviceProbe.collect(applicationContext) }
                .getOrElse { JSONObject().put("error", it.toString()) }
            val execution = runCatching { RuntimeProbeRunner(applicationContext).run() }
                .getOrElse { JSONObject().put("error", it.toString()) }
            val report = JSONObject().put("device", device).put("execution", execution)
            val outcomes = if (execution.has("error")) "Self-test failed (${execution.getString("error")})" else
                listOf("native", "x86", "x64").joinToString(" / ") { "$it ${execution.getJSONObject(it).getString("outcome")}" }
            val location = runCatching {
                val directory = File(getExternalFilesDir(null) ?: filesDir, "reports")
                check(directory.mkdirs() || directory.isDirectory) { "Cannot create $directory" }
                val file = File(directory, "runtime-probe-${System.currentTimeMillis()}.json")
                file.writeText(report.toString(2))
                "Saved reports/${file.name}"
            }.getOrElse { "Report could not be saved (${it.localizedMessage})" }
            runOnUiThread {
                if (!isDestroyed) {
                    testStatus.text = "$outcomes\n$location"
                    testButton.isEnabled = true
                }
            }
        }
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
        surfaceView.close()
        workers.shutdown()
        super.onDestroy()
    }
}
