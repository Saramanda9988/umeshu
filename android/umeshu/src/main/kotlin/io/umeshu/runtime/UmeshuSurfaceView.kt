package io.umeshu.runtime

import android.content.Context
import android.os.Build
import android.os.RemoteException
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import io.umeshu.runtime.UmeshuHostBridge as Host
import io.umeshu.runtime.UmeshuProtocol as P
import java.util.concurrent.atomic.AtomicInteger

/** Main-thread viewport. The session owner supplies a connected handle and destroys it after detach. */
class UmeshuSurfaceView(context: Context) : SurfaceView(context), SurfaceHolder.Callback {
    internal var onFramePresented: ((SurfaceSnapshot) -> Unit)? = null
    var onSnapshot: (SurfaceSnapshot) -> Unit = {}
    var snapshot = SurfaceSnapshot()
        private set(value) {
            val previousFrame = field.frame
            field = value
            onSnapshot(value)
            if (value.frame > 0L && value.frame != previousFrame) {
                onFramePresented?.invoke(value)
            }
        }

    private var session = 0L
    private var delivery: ISurfaceDelivery? = null
    private var foreground = false
    private var closed = false
    private var epoch = 0
    private val flags get() = if (snapshot.useTurnip) P.SURFACE_FLAG_USE_TURNIP else 0
    private val viewport = IntArray(4)
    private val pointer = IntArray(3)
    private val ack = LongArray(8)
    private val poll = Runnable { pollFrames() }

    init {
        isFocusable = true
        isFocusableInTouchMode = true
        holder.addCallback(this)
    }

    fun attachSession(handle: Long, surfaceDelivery: ISurfaceDelivery? = null, rendererPid: Int? = null) {
        check(!closed) { "Viewport is closed" }
        require(handle != 0L) { "Expected a connected host session" }
        detachSession()
        session = handle
        delivery = surfaceDelivery
        Host.nativeSetScalingMode(session, snapshot.scalingMode.nativeId, viewport)
        snapshot = snapshot.copy(rendererPid = rendererPid, deliveryReason = null)
        sendLifecycle(if (foreground) P.LIFECYCLE_RESUME_FOREGROUND else P.LIFECYCLE_PREPARE_BACKGROUND)
        deliverSurface()
    }

    fun detachSession() {
        if (session == 0L) return
        releaseSurface(P.RELEASE_SHUTDOWN)
        session = 0L
        delivery = null
        snapshot = snapshot.copy(rendererPid = null, frame = 0, contentWidth = 0, contentHeight = 0, peerCount = 0)
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        snapshot = snapshot.copy(surfaceReady = true)
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        releaseSurface(P.RELEASE_RECREATED)
        snapshot = snapshot.copy(width = width, height = height, surfaceReady = holder.surface.isValid)
        deliverSurface()
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        releaseSurface(P.RELEASE_DESTROYED)
        snapshot = snapshot.copy(surfaceReady = false, width = 0, height = 0)
    }

    fun setBackend(backend: SurfaceBackend) = configure(backend, snapshot.useTurnip)
    fun setUseTurnip(useTurnip: Boolean) = configure(snapshot.backend, useTurnip)

    fun setScalingMode(mode: ScalingMode) {
        if (closed || snapshot.scalingMode == mode) return
        snapshot = snapshot.copy(scalingMode = mode)
        if (session != 0L) {
            Host.nativeSetScalingMode(session, mode.nativeId, viewport)
        }
    }

    private fun configure(backend: SurfaceBackend, useTurnip: Boolean) {
        if (closed || (snapshot.backend == backend && snapshot.useTurnip == useTurnip)) return
        val replaceQueue = snapshot.deliveryMode != null && snapshot.backend != backend
        releaseSurface(P.RELEASE_PRODUCER_SWITCH)
        snapshot = snapshot.copy(backend = backend, useTurnip = useTurnip)
        if (session != 0L) Host.nativeSendProducerSwitch(session, snapshot.generation, backend.id, flags)
        if (replaceQueue && visibility == VISIBLE) {
            // A CPU window can retain its BufferQueue connection after unlock. Give the new
            // producer a fresh queue and deliver it from the replacement holder callback.
            snapshot = snapshot.copy(surfaceReady = false)
            visibility = INVISIBLE
            postOnAnimation { postOnAnimation { if (!closed && visibility == INVISIBLE) visibility = VISIBLE } }
        } else {
            deliverSurface()
        }
    }

    fun onForeground() {
        if (closed || foreground) return
        foreground = true
        sendLifecycle(P.LIFECYCLE_RESUME_FOREGROUND)
        deliverSurface()
    }

    fun onBackground() {
        if (!foreground) return
        foreground = false
        sendLifecycle(P.LIFECYCLE_PREPARE_BACKGROUND)
        releaseSurface(P.RELEASE_BACKGROUND)
    }

    private fun sendLifecycle(command: Int) {
        if (session != 0L) Host.nativeSendLifecycleCmd(session, command, ++epoch)
    }

    private fun deliverSurface() {
        val surface = holder.surface
        val w = snapshot.width
        val h = snapshot.height
        if (session == 0L || !foreground || !snapshot.surfaceReady || !surface.isValid ||
            w <= 0 || h <= 0 || snapshot.deliveryMode != null) return
        val remote = delivery
        if (remote != null && !Host.nativeSetViewSize(session, width, height, viewport)) return
        val generation = generations.incrementAndGet()
        val producer = snapshot.backend.id
        snapshot = snapshot.copy(generation = generation, frame = if (remote == null) snapshot.frame else 0, deliveryReason = null)
        if (remote == null) {
            val rc = Host.nativeAttachHostSurface(session, surface, generation, w, h, producer, flags)
            if (rc == 0) {
                snapshot = snapshot.copy(deliveryMode = SurfaceDeliveryMode.SharedAhbFallback)
                postDelayed(poll, HOST_POLL_INTERVAL_MS)
            } else snapshot = snapshot.copy(deliveryReason = "Host surface attach returned $rc")
            return
        }
        var mode = SurfaceDeliveryMode.BinderJavaSurface
        var reason = "API ${Build.VERSION.SDK_INT} uses Java Surface delivery"
        if (Build.VERSION.SDK_INT >= 34) {
            try {
                val status = remote.nativeWindowBinder?.let {
                    Host.nativeDeliverWindowViaAParcel(it, surface, generation, w, h, producer, flags)
                }
                when (status) {
                    0 -> { mode = SurfaceDeliveryMode.BinderAParcel; reason = "AParcel accepted" }
                    null -> reason = "Native Binder endpoint unavailable"
                    else -> reason = "AParcel returned $status"
                }
            } catch (e: RemoteException) { reason = "Native Binder endpoint failed ($e)" }
        }
        if (mode == SurfaceDeliveryMode.BinderJavaSurface) {
            try {
                val status = remote.deliverJavaSurface(surface, generation, w, h, producer, flags)
                if (status != 0) {
                    snapshot = snapshot.copy(deliveryReason = "$reason. Java Surface returned $status")
                    return
                }
            } catch (e: RemoteException) {
                snapshot = snapshot.copy(deliveryReason = "$reason. Java Surface failed ($e)")
                return
            }
        }
        val status = Host.nativeSendSurfaceDelivered(session, generation, w, h, producer, mode.id, flags)
        snapshot = snapshot.copy(deliveryMode = mode, deliveryReason = reason)
        if (status == 0) postOnAnimation(poll) else {
            releaseSurface(P.RELEASE_RECREATED)
            snapshot = snapshot.copy(deliveryReason = "Surface notification returned $status")
        }
    }

    private fun releaseSurface(reason: Int) {
        if (snapshot.deliveryMode == null) return
        removeCallbacks(poll)
        val generation = snapshot.generation
        if (delivery == null) {
            val rc = Host.nativeDetachHostSurface(session, generation, reason)
            snapshot = snapshot.copy(deliveryMode = null, deliveryReason = if (rc == 0) null else "Host surface detach returned $rc")
            return
        }
        Host.nativeSendSurfaceRelease(session, generation, reason)
        val error = try {
            delivery?.releaseSurface(generation, reason)?.takeIf { it != 0 }?.let { "Surface release returned $it" }
        } catch (e: RemoteException) { "Surface release failed ($e)" }
        snapshot = snapshot.copy(deliveryMode = null, deliveryReason = error, frame = 0)
        if (error != null) {
            // The previous producer may still own the queue. Require the owner to reconnect.
            delivery = null
            session = 0L
            snapshot = snapshot.copy(rendererPid = null)
        }
    }

    private fun pollFrames() {
        if (snapshot.deliveryMode == null) return
        if (delivery == null) {
            if (!Host.nativeGetHostSnapshot(session, ack)) {
                detachSession()
                return
            }
            if (ack[5].toInt() == snapshot.generation) {
                val frame = ack[0]
                val w = ack[1].toInt()
                val h = ack[2].toInt()
                val pid = ack[3].toInt().takeIf { it > 0 }
                val count = ack[4].toInt()
                val error = if (ack[6].toInt() == P.ACK_FAILED || ack[7] != 0L) "Renderer failed (${ack[7]})" else null
                if (snapshot.frame != frame || snapshot.contentWidth != w || snapshot.contentHeight != h ||
                    snapshot.rendererPid != pid || snapshot.peerCount != count || snapshot.deliveryReason != error) {
                    snapshot = snapshot.copy(frame = frame, contentWidth = w, contentHeight = h, rendererPid = pid,
                        peerCount = count, deliveryReason = error)
                }
            }
            if (snapshot.deliveryMode != null) postDelayed(poll, HOST_POLL_INTERVAL_MS)
            return
        }
        var frame = snapshot.frame
        for (i in 0 until 32) {
            val result = Host.nativePollSurfaceAck(session, 0, ack)
            if (result == 0) break
            if (result < 0) {
                detachSession()
                snapshot = snapshot.copy(deliveryReason = "Surface acknowledgement returned $result")
                return
            }
            if (result != 1) continue // JNI consumed a stale acknowledgement.
            val current = SurfaceAck(ack[2].toInt(), ack[3].toInt(), ack[4].toInt(), ack[5].toInt(), ack[1], ack[7].toInt())
            if (current.generation != snapshot.generation || current.producer != snapshot.backend.id ||
                (snapshot.rendererPid != null && current.rendererPid != snapshot.rendererPid)) continue
            if (current.state == P.ACK_FAILED || current.statusCode != 0) {
                releaseSurface(P.RELEASE_RECREATED)
                snapshot = snapshot.copy(deliveryReason = "Renderer failed (${current.statusCode})")
                return
            }
            if (current.state == P.ACK_FRAME_PRESENTED) frame = maxOf(frame, current.frameNumber)
        }
        if (frame != snapshot.frame) snapshot = snapshot.copy(frame = frame)
        if (snapshot.deliveryMode != null) postOnAnimation(poll)
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (session == 0L || !foreground || !snapshot.surfaceReady || snapshot.deliveryMode == null) return false
        if (event.actionMasked == MotionEvent.ACTION_DOWN) requestFocus()
        val kind = when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> P.INPUT_MOUSE_DOWN
            MotionEvent.ACTION_MOVE -> P.INPUT_POINTER_MOVE
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> P.INPUT_MOUSE_UP
            else -> return true
        }
        if (Host.nativeMapTouch(session, event.x, event.y, pointer)) {
            Host.nativeSendInputEvent(session, kind, pointer[0], pointer[1],
                if (kind == P.INPUT_POINTER_MOVE) 0 else 1, if (kind == P.INPUT_MOUSE_DOWN) 1 else 0)
        }
        if (event.actionMasked == MotionEvent.ACTION_UP) performClick()
        return true
    }

    fun sendKeyEvent(win32Vk: Int, down: Boolean): Boolean {
        if (session == 0L || !foreground || snapshot.deliveryMode == null || win32Vk !in 1..255) return false
        return Host.nativeSendInputEvent(session, if (down) P.INPUT_KEY_DOWN else P.INPUT_KEY_UP,
            0, 0, win32Vk, if (down) 1 else 0) == 0
    }

    private fun virtualKey(keyCode: Int) = when (keyCode) {
        KeyEvent.KEYCODE_SPACE -> 0x20
        KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> 0x0d
        KeyEvent.KEYCODE_ESCAPE -> 0x1b
        KeyEvent.KEYCODE_TAB -> 0x09
        KeyEvent.KEYCODE_DEL -> 0x08
        KeyEvent.KEYCODE_DPAD_LEFT -> 0x25
        KeyEvent.KEYCODE_DPAD_UP -> 0x26
        KeyEvent.KEYCODE_DPAD_RIGHT -> 0x27
        KeyEvent.KEYCODE_DPAD_DOWN -> 0x28
        in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z -> 'A'.code + (keyCode - KeyEvent.KEYCODE_A)
        in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> '0'.code + (keyCode - KeyEvent.KEYCODE_0)
        else -> 0
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean =
        sendKeyEvent(virtualKey(keyCode), true) || super.onKeyDown(keyCode, event)

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean =
        sendKeyEvent(virtualKey(keyCode), false) || super.onKeyUp(keyCode, event)

    override fun performClick(): Boolean { super.performClick(); return true }

    fun close() {
        if (closed) return
        closed = true
        detachSession()
        holder.removeCallback(this)
        snapshot = snapshot.copy(surfaceReady = false, width = 0, height = 0)
    }

    private companion object {
        const val HOST_POLL_INTERVAL_MS = 250L
        val generations = AtomicInteger()
    }
}
