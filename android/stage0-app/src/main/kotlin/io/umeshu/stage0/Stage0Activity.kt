package io.umeshu.stage0

import android.app.Activity
import android.content.Context
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.Typeface
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowInsets
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import io.umeshu.runtime.DeviceProbe
import io.umeshu.runtime.Stage0EvidenceReport
import io.umeshu.runtime.Stage0ExecRunner
import io.umeshu.runtime.Stage0SurfaceSnapshot
import io.umeshu.runtime.SurfaceBackend
import io.umeshu.runtime.UmeshuSurfaceView
import org.json.JSONObject
import java.util.concurrent.Executors
import kotlin.math.roundToInt

class Stage0Activity : Activity() {
    /** Android recreates the Activity and its SurfaceView on rotation. Only the experiment evidence survives. */
    private class Experiment(val app: Context) {
        val report = Stage0EvidenceReport(app)
        val log = ArrayDeque<String>()
        var device: JSONObject? = null
        var running = false
        var backend = SurfaceBackend.CPU
        var turnip = false
        var changed: (() -> Unit)? = null
        val main = Handler(Looper.getMainLooper())
        fun log(line: String) {
            log.addLast(line)
            if (log.size > 80) log.removeFirst()
            changed?.invoke()
        }
        fun probeDevice() {
            io.execute {
                val result = runCatching { DeviceProbe.collect(app) }.getOrElse { JSONObject().put("error", it.toString()) }
                report.setDevice(result)
                main.post { device = result; changed?.invoke() }
            }
        }
        fun runExecution() {
            if (running) return
            running = true
            log("Running native, x86 and x64 probes…")
            io.execute {
                val result = runCatching { Stage0ExecRunner(app).run() }.getOrElse { JSONObject().put("error", it.toString()) }
                report.setExecution(result)
                main.post {
                    running = false
                    if (result.has("error")) log(result.getString("error"))
                    for (arch in listOf("native", "x86", "x64")) result.optJSONObject(arch)?.let { r ->
                        log("$arch  ${r.optString("outcome")}  ${r.optString("reason")}${r.optString("missing")}")
                    }
                }
            }
        }
    }
    companion object { private val io = Executors.newSingleThreadExecutor() }
    private lateinit var experiment: Experiment
    private lateinit var surface: UmeshuSurfaceView
    private lateinit var pid: TextView
    private lateinit var hud: TextView
    private lateinit var log: TextView
    private lateinit var exec: Button
    private lateinit var turnip: Button
    private val dp get() = resources.displayMetrics.density
    private fun px(value: Int) = (value * dp).roundToInt()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        experiment = lastNonConfigurationInstance as? Experiment ?: Experiment(applicationContext).also { it.probeDevice() }
        val landscape = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
        val root = LinearLayout(this).apply {
            orientation = if (landscape) LinearLayout.HORIZONTAL else LinearLayout.VERTICAL
            setOnApplyWindowInsetsListener { view, insets ->
                val area = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                view.setPadding(area.left, area.top, area.right, area.bottom)
                insets
            }
        }
        surface = UmeshuSurfaceView(this)
        root.addView(surface, if (landscape) LinearLayout.LayoutParams(0, MATCH_PARENT, 1f) else LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        val scroll = ScrollView(this)
        root.addView(scroll, if (landscape) LinearLayout.LayoutParams(px(310), MATCH_PARENT) else LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        val panel = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(px(12), px(8), px(12), px(8)) }
        scroll.addView(panel)
        fun label(size: Float) = TextView(this).apply { textSize = size; typeface = Typeface.MONOSPACE; panel.addView(this) }
        pid = label(14f)
        hud = label(13f)
        fun row() = LinearLayout(this).also { panel.addView(it, MATCH_PARENT, WRAP_CONTENT) }
        fun button(row: LinearLayout, title: String, action: () -> Unit) = Button(this).apply {
            text = title; isAllCaps = false; textSize = 13f
            row.addView(this, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            setOnClickListener { action() }
        }
        val producers = row()
        button(producers, "CPU ↔ Vulkan") {
            val next = if (surface.snapshot.backend == SurfaceBackend.CPU) SurfaceBackend.VULKAN else SurfaceBackend.CPU
            surface.switchProducer(next, experiment.turnip)
        }
        turnip = button(producers, "Turnip off") { surface.switchProducer(surface.snapshot.backend, !experiment.turnip) }
        val actions = row()
        button(actions, "Recreate Surface") { surface.forceRecreateSurface() }
        exec = button(actions, "Run Exec Probe") { experiment.runExecution() }
        button(row(), "Capture & Export Report") {
            val session = experiment
            session.report.captureAndExport(surface, io) { result ->
                session.log(result.fold({ "Report saved\n${it.absolutePath}" }, { "Export failed: $it" }))
            }
        }
        log = label(12f).apply { setTextIsSelectable(true) }
        surface.onSnapshot = { renderHud(it) }
        surface.onEvidence = { name, data ->
            experiment.report.record(name, data)
            if (name in setOf("delivery", "producerSwitch", "release", "touch") || name.endsWith("Failed") || name.endsWith("Error")) {
                experiment.log("$name  $data")
            }
        }
        if (experiment.backend != SurfaceBackend.CPU || experiment.turnip) surface.switchProducer(experiment.backend, experiment.turnip)
        experiment.changed = { refresh() }
        refresh()
        setContentView(root)
    }

    private fun refresh() {
        exec.isEnabled = !experiment.running
        log.text = experiment.log.reversed().joinToString("\n\n")
        renderHud(surface.snapshot)
    }
    private fun renderHud(s: Stage0SurfaceSnapshot) {
        experiment.backend = s.backend
        experiment.turnip = s.useTurnip
        val host = Process.myPid()
        val same = host == s.rendererPid
        pid.text = "Host $host  ·  Renderer ${s.rendererPid ?: "…"}" +
            when { s.rendererPid == null -> ""; same -> "  SAME PID"; else -> "  Separate processes" }
        pid.setTextColor(when { same -> Color.rgb(156, 33, 28); s.rendererPid != null -> Color.rgb(18, 100, 70); else -> Color.DKGRAY })
        val device = experiment.device?.optJSONObject(if (s.useTurnip && s.backend == SurfaceBackend.VULKAN) "turnipVulkan" else "vulkan")
        hud.text = "${s.backend.name} · Gen ${s.generation} · Frame ${s.frame}\n" +
            "Delivery ${s.deliveryMode?.name ?: "…"}\n" +
            "Tile  expected ${s.expectedTile ?: "—"} / acked ${s.ackedTile ?: "—"}\n" +
            "Vulkan  ${device?.optString("deviceName") ?: "unavailable"} ${device?.optString("driverName").orEmpty()} ${device?.optString("driverVersion").orEmpty()}"
        turnip.text = if (s.useTurnip) "Turnip on" else "Turnip off"
    }
    override fun onRetainNonConfigurationInstance(): Any = experiment
    override fun onResume() { super.onResume(); surface.onHostResume() }
    override fun onPause() { surface.onHostPause(); super.onPause() }
    override fun onDestroy() {
        surface.close()
        experiment.changed = null
        super.onDestroy()
    }
}
