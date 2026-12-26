package io.umeshu.runtime

import android.annotation.TargetApi
import android.content.Context
import android.os.Build
import android.os.PerformanceHintManager
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.math.roundToLong

/** One foreground surface generation. Serialize all ADPF calls, including close, off the UI thread. */
@TargetApi(Build.VERSION_CODES.S)
internal class RenderHints(
    private val context: Context,
    private val handle: Long,
    private val generation: Int,
) : AutoCloseable {
    private val worker = Executors.newSingleThreadExecutor()
    private val pending = AtomicBoolean()
    private val closed = AtomicBoolean()
    @Volatile private var stopped = false
    private val timing = LongArray(2)
    private var session: PerformanceHintManager.Session? = null
    private var targetNs = 0L

    // Called on the main thread. Coalesce slow Binder calls instead of queueing stale samples.
    fun sample(refreshHz: Float) {
        if (stopped || !refreshHz.isFinite() || refreshHz <= 0 || !pending.compareAndSet(false, true)) return
        try {
            worker.execute {
                try {
                    if (stopped || !UmeshuHostBridge.nativeGetRenderTiming(handle, generation, timing)) return@execute
                    val tid = timing[0].toInt()
                    if (tid <= 0) return@execute
                    val period = (1_000_000_000.0 / refreshHz).roundToLong().coerceAtLeast(1L)
                    if (session == null) {
                        session = context.getSystemService(PerformanceHintManager::class.java)
                            ?.createHintSession(intArrayOf(tid), period)
                        if (session == null) stopped = true
                    } else if (period != targetNs) {
                        session?.updateTargetWorkDuration(period)
                    }
                    targetNs = period
                    if (timing[1] > 0) session?.reportActualWorkDuration(timing[1])
                } catch (_: RuntimeException) {
                    // Some devices expose the service without implementing hints for this app.
                    stopped = true
                    release()
                } finally {
                    pending.set(false)
                }
            }
        } catch (_: RejectedExecutionException) {
            pending.set(false)
        }
    }

    private fun release() {
        runCatching { session?.close() }
        session = null
    }

    override fun close() {
        stopped = true
        if (!closed.compareAndSet(false, true)) return
        runCatching { worker.execute { release() } }
        worker.shutdown()
    }
}
