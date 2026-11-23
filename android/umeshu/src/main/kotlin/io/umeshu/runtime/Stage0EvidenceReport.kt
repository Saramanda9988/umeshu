package io.umeshu.runtime

import android.content.Context
import android.graphics.Bitmap
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.util.AtomicFile
import android.view.PixelCopy
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.util.concurrent.Executor

class Stage0EvidenceReport(context: Context) {
    private val app = context.applicationContext
    private val main = Handler(Looper.getMainLooper())
    private val history = JSONArray()
    private val screenshots = JSONArray()
    private var device: JSONObject? = null
    private var execution: JSONObject? = null

    @Synchronized fun setDevice(info: JSONObject) { device = info }
    @Synchronized fun setExecution(result: JSONObject) { execution = result }
    @Synchronized fun record(type: String, data: JSONObject) {
        history.put(JSONObject().put("type", type).put("timeMs", System.currentTimeMillis()).put("data", data))
    }

    @Synchronized private fun report(s: Stage0SurfaceSnapshot, capture: JSONObject): String {
        screenshots.put(capture)
        return JSONObject().apply {
            put("protocolVersion", UmeshuProtocol.PROTOCOL_VERSION)
            put("timeMs", System.currentTimeMillis())
            put("device", device ?: JSONObject.NULL)
            put("hostPid", Process.myPid())
            put("rendererPid", s.rendererPid ?: JSONObject.NULL)
            put("separateProcess", s.rendererPid?.let { it != Process.myPid() } ?: JSONObject.NULL)
            put("generation", s.generation)
            put("producer", s.backend.name)
            put("turnipRequested", s.useTurnip)
            put("deliveryMode", s.deliveryMode?.name ?: JSONObject.NULL)
            put("deliveryReason", s.deliveryReason ?: JSONObject.NULL)
            put("latestFrame", s.frame)
            put("history", history)
            put("execution", execution ?: JSONObject.NULL)
            put("screenshots", screenshots)
        }.toString(2)
    }

    /** Call on the UI thread. Even a failed PixelCopy produces a report with the status. */
    fun captureAndExport(view: UmeshuSurfaceView, io: Executor, done: (Result<File>) -> Unit) {
        val s = view.snapshot
        val id = "stage0-${System.currentTimeMillis()}-${System.nanoTime()}"
        val rect = view.holder.surfaceFrame
        fun export(bitmap: Bitmap?, error: String?) {
            val sameGeneration = view.snapshot.generation == s.generation
            io.execute {
                val result = runCatching {
                    val dir = app.getExternalFilesDir("stage0-reports") ?: throw IOException("External app directory unavailable")
                    val capture = JSONObject().put("generation", s.generation).put("rendererPid", s.rendererPid ?: JSONObject.NULL)
                        .put("producer", s.backend.name).put("lastObservedFrame", s.frame)
                    val png = File(dir, "$id.png")
                    try {
                        when {
                            error != null -> capture.put("error", error)
                            !sameGeneration -> capture.put("error", "Generation changed during PixelCopy")
                            bitmap != null -> {
                                png.outputStream().use { check(bitmap.compress(Bitmap.CompressFormat.PNG, 100, it)) { "PNG encode failed" } }
                                capture.put("path", png.absolutePath)
                            }
                        }
                    } catch (e: Exception) { png.delete(); capture.put("error", e.toString()) }
                    val file = File(dir, "$id.json")
                    val atomic = AtomicFile(file)
                    val stream = atomic.startWrite()
                    try {
                        stream.write(report(s, capture).toByteArray(Charsets.UTF_8))
                        atomic.finishWrite(stream)
                    } catch (e: Exception) { atomic.failWrite(stream); throw e }
                    file
                }
                bitmap?.recycle()
                main.post { done(result) }
            }
        }
        if (!view.holder.surface.isValid || rect.isEmpty) { export(null, "Surface unavailable"); return }
        val bitmap = Bitmap.createBitmap(rect.width(), rect.height(), Bitmap.Config.ARGB_8888)
        try {
            PixelCopy.request(view, bitmap, { status -> export(bitmap, if (status == PixelCopy.SUCCESS) null else "PixelCopy status $status") }, main)
        } catch (e: IllegalArgumentException) { export(bitmap, e.toString()) }
    }
}
