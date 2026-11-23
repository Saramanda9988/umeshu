package io.umeshu.runtime

import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.RemoteException
import android.os.SystemClock
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import io.umeshu.runtime.UmeshuHostBridge as Host
import io.umeshu.runtime.UmeshuProtocol as P
import org.json.JSONObject
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

class UmeshuSurfaceView(context: Context) : SurfaceView(context), SurfaceHolder.Callback {
    var onSnapshot: (Stage0SurfaceSnapshot) -> Unit = {}
    var onEvidence: (String, JSONObject) -> Unit = { _, _ -> }
    var snapshot = Stage0SurfaceSnapshot()
        private set(value) { field = value; onSnapshot(value) }

    private val main = Handler(Looper.getMainLooper())
    private val reader = Executors.newSingleThreadScheduledExecutor()
    private var polling: java.util.concurrent.ScheduledFuture<*>? = null
    // Serializes socket reads and handle destruction. The UI takes exclusive read ownership during release.
    private val readLock = Any()
    private var handle = 0L
    private var service: ISurfaceDelivery? = null
    private var bound = false
    private var connected = false
    private var foreground = false
    private var closed = false
    private var attached = false
    private var surfaceReady = false
    private var epoch = 0
    private val pendingTouches = ArrayDeque<JSONObject>()
    private val flags get() = if (snapshot.useTurnip) P.SURFACE_FLAG_USE_TURNIP else 0
    private val connection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName, binder: IBinder) {
            if (closed) return
            service = ISurfaceDelivery.Stub.asInterface(binder)
            connect()
        }
        override fun onServiceDisconnected(name: ComponentName) {
            event("rendererDisconnected")
            service = null
            discardSession()
        }
        override fun onBindingDied(name: ComponentName) {
            onServiceDisconnected(name)
            if (bound) context.unbindService(this)
            bound = false
            if (!closed) bindRenderer()
        }
    }

    init { holder.addCallback(this) }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        bindRenderer()
    }

    private fun bindRenderer() {
        if (!bound && !closed) {
            bound = context.bindService(Intent(context, Stage0RendererService::class.java), connection, Context.BIND_AUTO_CREATE)
            if (!bound) event("bindFailed")
        }
    }

    private fun connect() {
        val remote = service ?: return
        if (connected || closed) return
        val socket = File(context.cacheDir, "s${System.nanoTime().toString(16)}").path
        synchronized(readLock) { handle = Host.nativeCreateHostSession(socket, CONTENT_W, CONTENT_H) }
        if (handle == 0L) { event("socketCreateFailed"); return }
        try {
            val pid = remote.rendererPid
            val turnip = StagedRuntime(context).turnip?.path
            val displayMode = display?.mode
            val w = displayMode?.physicalWidth ?: width.coerceAtLeast(1)
            val h = displayMode?.physicalHeight ?: height.coerceAtLeast(1)
            val refresh = ((display?.refreshRate ?: 60f) * 1000).toInt()
            val started = remote.startSession(socket, turnip)
            val result = if (started) Host.nativeAcceptRenderer(handle, w, h, refresh, 1500) else -1
            if (!started || result != pid || pid == android.os.Process.myPid()) {
                event("handshakeFailed", "socketPidOrError" to result, "binderPid" to pid, "started" to started)
                stopSession()
                return
            }
            snapshot = snapshot.copy(rendererPid = pid)
            synchronized(readLock) { connected = true }
            event("connected", "rendererPid" to pid)
            lifecycle(if (foreground) P.LIFECYCLE_RESUME_FOREGROUND else P.LIFECYCLE_PREPARE_BACKGROUND)
            attachSurface()
        } catch (e: RemoteException) {
            event("connectionError", "error" to e.toString())
            stopSession()
        }
    }

    override fun surfaceCreated(holder: SurfaceHolder) = replaceSurface()
    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) = replaceSurface()
    private fun replaceSurface() {
        if (closed) return
        release(P.RELEASE_RECREATED)
        surfaceReady = true
        nextGeneration()
        attachSurface()
    }

    private fun nextGeneration() {
        snapshot = snapshot.copy(generation = generations.incrementAndGet(), deliveryMode = null, deliveryReason = null,
            frame = 0, expectedTile = null, ackedTile = null)
        event("generation", "width" to holder.surfaceFrame.width(), "height" to holder.surfaceFrame.height())
    }

    private fun attachSurface() {
        val remote = service ?: return
        val surface = holder.surface
        if (!connected || !foreground || !surfaceReady || attached || !surface.isValid) return
        val w = holder.surfaceFrame.width()
        val h = holder.surfaceFrame.height()
        if (w <= 0 || h <= 0 || !Host.nativeSetViewSize(handle, width, height, IntArray(4))) return
        val generation = snapshot.generation
        val producer = snapshot.backend.id
        var mode = SurfaceDeliveryMode.BinderJavaSurface
        var reason = "API ${Build.VERSION.SDK_INT} uses Java Surface delivery"
        try {
            if (Build.VERSION.SDK_INT >= 34) {
                try {
                    val endpoint = remote.nativeWindowBinder
                    if (endpoint == null) reason = "Native Binder endpoint unavailable" else {
                        val rc = Host.nativeDeliverWindowViaAParcel(endpoint, surface, generation, w, h, producer, flags)
                        if (rc == 0) { mode = SurfaceDeliveryMode.BinderAParcel; reason = "AParcel accepted" }
                        else reason = "AParcel returned $rc"
                    }
                } catch (e: RemoteException) { reason = "Native endpoint: $e" }
            }
            if (mode == SurfaceDeliveryMode.BinderJavaSurface) {
                val rc = remote.deliverJavaSurface(surface, generation, w, h, producer, flags)
                if (rc != 0) {
                    snapshot = snapshot.copy(deliveryReason = "$reason; Java Surface returned $rc")
                    event("deliveryFailed", "reason" to snapshot.deliveryReason)
                    return
                }
            }
            attached = true
            snapshot = snapshot.copy(deliveryMode = mode, deliveryReason = reason)
            val rc = Host.nativeSendSurfaceDelivered(handle, generation, w, h, producer, mode.id, flags)
            event("delivery", "mode" to mode.name, "reason" to reason, "status" to rc)
            if (rc != 0) release(P.RELEASE_RECREATED)
        } catch (e: RemoteException) {
            event("deliveryFailed", "reason" to reason, "error" to e.toString())
            stopSession()
        }
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        surfaceReady = false
        release(P.RELEASE_DESTROYED)
    }

    private fun release(reason: Int) {
        if (!attached) return
        attached = false
        while (pendingTouches.isNotEmpty()) finishTouch(null, "released")
        val gen = snapshot.generation
        var released: SurfaceAck? = null
        var binderStatus: Int?
        val sendStatus: Int
        synchronized(readLock) {
            sendStatus = Host.nativeSendSurfaceRelease(handle, gen, reason)
            binderStatus = try { service?.releaseSurface(gen, reason) } catch (_: RemoteException) { null }
            val deadline = SystemClock.elapsedRealtime() + 500
            while (sendStatus == 0) {
                val remaining = (deadline - SystemClock.elapsedRealtime()).toInt()
                if (remaining <= 0) break
                val ack = readAck(remaining) ?: break
                if (ack.generation == gen && ack.state == P.ACK_RELEASED && ack.rendererPid == snapshot.rendererPid) {
                    released = ack
                    break
                }
            }
        }
        event("release", "reason" to reason, "socketStatus" to sendStatus, "binderStatus" to binderStatus,
            "acknowledged" to (released != null), "lastFrame" to released?.frameNumber, "ackStatus" to released?.statusCode)
        if (binderStatus != 0 || released?.statusCode != 0) stopSession()
    }

    fun switchProducer(target: SurfaceBackend, useTurnip: Boolean) {
        if (closed || (target == snapshot.backend && useTurnip == snapshot.useTurnip)) return
        val previous = snapshot.backend
        val oldGeneration = snapshot.generation
        release(P.RELEASE_PRODUCER_SWITCH)
        snapshot = snapshot.copy(backend = target, useTurnip = useTurnip)
        val rc = if (connected) Host.nativeSendProducerSwitch(handle, oldGeneration, target.id, flags) else null
        event("producerSwitch", "from" to previous.name, "to" to target.name, "status" to rc)
        if (surfaceReady) {
            // Some CPU window implementations retain their BufferQueue API connection after unlock.
            // Give the next producer a fresh queue and attach only from its SurfaceHolder callbacks.
            surfaceReady = false
            forceRecreateSurface()
        }
        if (!connected) connect()
    }

    fun forceRecreateSurface() {
        if (closed) return
        visibility = INVISIBLE
        // Let SurfaceView process the hidden traversal before requesting its replacement.
        postOnAnimation { postOnAnimation { if (!closed) visibility = VISIBLE } }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (!attached || !foreground) return false
        val kind = when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> P.INPUT_MOUSE_DOWN
            MotionEvent.ACTION_MOVE -> P.INPUT_POINTER_MOVE
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> P.INPUT_MOUSE_UP
            else -> return true
        }
        val mapped = IntArray(3)
        if (Host.nativeMapTouch(handle, event.x, event.y, mapped)) {
            val rc = Host.nativeSendInputEvent(handle, kind, mapped[0], mapped[1], if (kind == P.INPUT_POINTER_MOVE) 0 else 1,
                if (kind == P.INPUT_MOUSE_DOWN) 1 else 0)
            // The renderer presents once on attach, then on down or a tile change, in socket order.
            if (kind == P.INPUT_MOUSE_DOWN || snapshot.expectedTile != mapped[2]) {
                val after = maxOf(1L, snapshot.frame, pendingTouches.lastOrNull()?.getLong("expectedFrame") ?: 0L)
                val touch = JSONObject().put("generation", snapshot.generation).put("kind", kind).put("viewX", event.x.toDouble())
                    .put("viewY", event.y.toDouble()).put("contentX", mapped[0]).put("contentY", mapped[1])
                    .put("expectedTile", mapped[2]).put("expectedFrame", after + 1).put("sendStatus", rc)
                if (rc == 0) pendingTouches.addLast(touch) else onEvidence("touch", touch.put("result", "sendFailed"))
            }
            snapshot = snapshot.copy(expectedTile = mapped[2])
        }
        if (event.actionMasked == MotionEvent.ACTION_UP) performClick()
        return true
    }
    override fun performClick(): Boolean { super.performClick(); return true }

    private fun finishTouch(ack: SurfaceAck?, result: String) {
        val touch = pendingTouches.removeFirstOrNull() ?: return
        touch.put("result", result).put("ackedTile", ack?.activeTile ?: JSONObject.NULL)
            .put("ackFrame", ack?.frameNumber ?: JSONObject.NULL)
        onEvidence("touch", touch)
    }

    private fun readAck(timeout: Int): SurfaceAck? {
        val a = LongArray(8)
        if (Host.nativePollSurfaceAck(handle, timeout, a) <= 0) return null
        return SurfaceAck(a[2].toInt(), a[3].toInt(), a[4].toInt(), a[5].toInt(), a[1], a[6].toInt(), a[7].toInt())
    }

    private fun poll() {
        synchronized(readLock) {
            if (!connected) return
            val session = handle
            repeat(32) {
                val ack = readAck(0) ?: return
                main.post { if (connected && handle == session && attached && ack.generation == snapshot.generation &&
                    ack.rendererPid == snapshot.rendererPid && ack.producer == snapshot.backend.id) applyAck(ack) }
            }
        }
    }

    private fun applyAck(ack: SurfaceAck) {
        if (ack.state == P.ACK_FRAME_PRESENTED && ack.frameNumber >= snapshot.frame) {
            snapshot = snapshot.copy(frame = ack.frameNumber, ackedTile = ack.activeTile)
            pendingTouches.firstOrNull()?.let {
                if (ack.frameNumber >= it.getLong("expectedFrame")) {
                    finishTouch(ack, if (ack.activeTile == it.getInt("expectedTile")) "matched" else "mismatch")
                }
            }
        } else event("surfaceAck", "state" to ack.state, "frame" to ack.frameNumber, "status" to ack.statusCode)
    }

    fun onHostResume() {
        if (closed) return
        foreground = true
        if (polling == null) polling = reader.scheduleWithFixedDelay(::poll, 0, 12, TimeUnit.MILLISECONDS)
        if (connected) { lifecycle(P.LIFECYCLE_RESUME_FOREGROUND); attachSurface() } else connect()
    }
    fun onHostPause() {
        foreground = false
        polling?.cancel(false)
        polling = null
        if (connected) lifecycle(P.LIFECYCLE_PREPARE_BACKGROUND)
        if (attached) { release(P.RELEASE_BACKGROUND); nextGeneration() }
    }
    private fun lifecycle(command: Int) {
        val rc = Host.nativeSendLifecycleCmd(handle, command, ++epoch)
        event("lifecycle", "command" to command, "epoch" to epoch, "status" to rc)
    }
    fun close() {
        if (closed) return
        closed = true
        holder.removeCallback(this)
        release(P.RELEASE_SHUTDOWN)
        if (connected) lifecycle(P.LIFECYCLE_REQUEST_SHUTDOWN)
        stopSession()
        reader.shutdownNow()
        if (bound) { context.unbindService(connection); bound = false }
        service = null
    }
    private fun stopSession() {
        try { service?.shutdown() } catch (e: RemoteException) { event("shutdownError", "error" to e.toString()) }
        discardSession()
    }
    private fun discardSession() {
        synchronized(readLock) {
            connected = false
            if (handle != 0L) Host.nativeDestroyHostSession(handle)
            handle = 0
        }
        attached = false
        while (pendingTouches.isNotEmpty()) finishTouch(null, "disconnected")
        snapshot = snapshot.copy(rendererPid = null, deliveryMode = null)
    }
    private fun event(name: String, vararg fields: Pair<String, Any?>) {
        val data = JSONObject().put("generation", snapshot.generation).put("producer", snapshot.backend.name)
            .put("useTurnip", snapshot.useTurnip)
        fields.forEach { (key, value) -> data.put(key, value ?: JSONObject.NULL) }
        onEvidence(name, data)
    }
    companion object {
        private val generations = AtomicInteger()
        private const val CONTENT_W = 1280
        private const val CONTENT_H = 720
    }
}
