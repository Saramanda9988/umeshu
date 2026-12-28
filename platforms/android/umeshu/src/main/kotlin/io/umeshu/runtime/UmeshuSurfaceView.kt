package io.umeshu.runtime

import android.content.Context
import android.graphics.Rect
import android.os.Build
import android.os.RemoteException
import android.text.InputType
import android.view.Choreographer
import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.ViewConfiguration
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputMethodManager
import io.umeshu.runtime.UmeshuHostBridge as Host
import io.umeshu.runtime.UmeshuProtocol as P
import java.util.concurrent.atomic.AtomicInteger
import kotlin.math.roundToInt

/** Main-thread viewport. The session owner supplies a connected handle and destroys it after detach. */
class UmeshuSurfaceView(context: Context) : SurfaceView(context), SurfaceHolder.Callback {
    internal var onFramePresented: ((SurfaceSnapshot) -> Unit)? = null
    var onSnapshot: (SurfaceSnapshot) -> Unit = {}
    @Volatile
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
    private val presenterStats = LongArray(6)
    private val poll = Runnable { pollFrames() }
    private var hints: RenderHints? = null
    private var lastPollNs = 0L
    private val vsync = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!canDispatchInput() || delivery != null) return
            Choreographer.getInstance().postFrameCallback(this)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                hints?.sample(display?.refreshRate ?: 60f)
            }
            if (frameTimeNanos - lastPollNs >= HOST_POLL_INTERVAL_MS * 1_000_000L) {
                lastPollNs = frameTimeNanos
                pollFrames()
            }
        }
    }
    private var softKeyboardVisible = false
    private var activeMouseButton = 0

    // Android devices and Enter variants may share a VK. A null owner denotes
    // the fast-forward control. Keep the VK actually pressed until the last release.
    private data class HeldKey(val vk: Int, val downTime: Long)
    private val heldKeys = mutableMapOf<Pair<Int, Int>?, HeldKey>()

    private val inputController = TouchInputController(
        mapPoint = { vx, vy ->
            if (session != 0L && Host.nativeMapTouch(session, vx, vy, pointer)) {
                pointer[0] to pointer[1]
            } else {
                null
            }
        },
        contentBounds = {
            val cw = snapshot.contentWidth.takeIf { it > 0 } ?: snapshot.width
            val ch = snapshot.contentHeight.takeIf { it > 0 } ?: snapshot.height
            cw to ch
        },
        viewBounds = { snapshot.width to snapshot.height },
        emitMouse = { kind, x, y, code, value ->
            if (canDispatchInput()) {
                Host.nativeSendInputEvent(session, kind, x, y, code, value)
            }
        },
        emitKey = { vk, down ->
            if (down) pressKey(null, vk, 0L) else releaseKey(null)
        },
        scheduleDelayed = { delayMs, action -> postDelayed(action, delayMs) },
        cancelDelayed = { action -> removeCallbacks(action) },
        touchSlopPx = ViewConfiguration.get(context).scaledTouchSlop.toFloat().coerceAtLeast(12f),
        wheelStepPx = (24f * context.resources.displayMetrics.density).coerceAtLeast(24f),
    )

    init {
        isFocusable = true
        isFocusableInTouchMode = true
        holder.addCallback(this)
    }

    private fun canDispatchInput(): Boolean =
        session != 0L && foreground && snapshot.surfaceReady && snapshot.deliveryMode != null

    fun attachSession(handle: Long, surfaceDelivery: ISurfaceDelivery? = null, rendererPid: Int? = null) {
        check(!closed) { "Viewport is closed" }
        require(handle != 0L) { "Expected a connected host session" }
        detachSession()
        session = handle
        delivery = surfaceDelivery
        Host.nativeSetScalingMode(session, snapshot.scalingMode.nativeId, viewport)
        Host.nativeSetUpscalerMode(session, snapshot.upscalerMode.nativeId)
        Host.nativeSetDamageOverlay(session, snapshot.damageOverlay)
        Host.nativeSetFrameDedupEnabled(session, snapshot.frameDedupEnabled)
        snapshot = snapshot.copy(rendererPid = rendererPid, deliveryReason = null)
        sendLifecycle(if (foreground) P.LIFECYCLE_RESUME_FOREGROUND else P.LIFECYCLE_PREPARE_BACKGROUND)
        deliverSurface()
    }

    fun detachSession() {
        if (session == 0L) return
        releaseSurface(P.RELEASE_SHUTDOWN)
        session = 0L
        delivery = null
        snapshot = snapshot.copy(
            rendererPid = null,
            frame = 0,
            contentWidth = 0,
            contentHeight = 0,
            peerCount = 0,
            fastForwardActive = false,
            deduplicatedFrames = 0,
            incrementalFrames = 0,
            fullFrames = 0,
            lastDirtyTiles = 0,
            lastTotalTiles = 0,
            presenterActive = false,
        )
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

    fun setUpscalerMode(mode: UpscalerMode) {
        if (closed || snapshot.upscalerMode == mode) return
        snapshot = snapshot.copy(upscalerMode = mode)
        if (session != 0L) {
            Host.nativeSetUpscalerMode(session, mode.nativeId)
        }
    }

    fun setDamageOverlay(enabled: Boolean) {
        if (closed || snapshot.damageOverlay == enabled) return
        snapshot = snapshot.copy(damageOverlay = enabled)
        if (session != 0L) {
            Host.nativeSetDamageOverlay(session, enabled)
        }
    }

    fun setFrameDedupEnabled(enabled: Boolean) {
        if (closed || snapshot.frameDedupEnabled == enabled) return
        snapshot = snapshot.copy(frameDedupEnabled = enabled)
        if (session != 0L) {
            Host.nativeSetFrameDedupEnabled(session, enabled)
        }
    }

    /** Explicit video playback hint. Automatic coverage tracking remains in the display core. */
    fun setVideoHint(active: Boolean): Boolean =
        session != 0L && Host.nativeSetVideoHint(session, active)

    fun setTouchMode(mode: TouchMode) {
        if (closed || snapshot.touchMode == mode) return
        inputController.setTouchMode(mode)
        snapshot = snapshot.copy(touchMode = mode)
    }

    fun setFastForwardMode(mode: FastForwardMode) {
        if (closed || snapshot.fastForwardMode == mode) return
        inputController.setFastForwardMode(mode)
        snapshot = snapshot.copy(
            fastForwardMode = mode,
            fastForwardActive = inputController.fastForwardActive,
        )
    }

    fun setFastForwardKeyVk(win32Vk: Int) {
        require(win32Vk in 1..255) { "Win32 VK must be in 1..255" }
        val wasActive = inputController.fastForwardActive
        if (wasActive) setFastForwardActive(false)
        inputController.fastForwardKeyVk = win32Vk
    }

    fun setFastForwardActive(active: Boolean): Boolean {
        if (closed) return false
        if (active && !canDispatchInput()) return false
        val changed = inputController.setFastForwardActive(active)
        if (changed || snapshot.fastForwardActive != inputController.fastForwardActive) {
            snapshot = snapshot.copy(fastForwardActive = inputController.fastForwardActive)
        }
        return changed
    }

    fun toggleFastForward(): Boolean = setFastForwardActive(!inputController.fastForwardActive)

    fun showSoftKeyboard(): Boolean {
        if (closed) return false
        requestFocus()
        val imm = context.getSystemService(InputMethodManager::class.java) ?: return false
        val shown = imm.showSoftInput(this, InputMethodManager.SHOW_IMPLICIT)
        softKeyboardVisible = true
        return shown
    }

    fun hideSoftKeyboard(): Boolean {
        val imm = context.getSystemService(InputMethodManager::class.java) ?: return false
        softKeyboardVisible = false
        return imm.hideSoftInputFromWindow(windowToken, 0)
    }

    fun toggleSoftKeyboard(): Boolean = if (softKeyboardVisible) hideSoftKeyboard() else showSoftKeyboard()

    override fun onWindowFocusChanged(hasWindowFocus: Boolean) {
        if (!hasWindowFocus) releaseHeldInputs()
        super.onWindowFocusChanged(hasWindowFocus)
    }

    override fun onFocusChanged(gainFocus: Boolean, direction: Int, previouslyFocusedRect: Rect?) {
        if (!gainFocus) releaseHeldInputs()
        super.onFocusChanged(gainFocus, direction, previouslyFocusedRect)
    }

    override fun onDetachedFromWindow() {
        releaseHeldInputs()
        super.onDetachedFromWindow()
    }

    /** Call before an overlay takes input while the viewport retains focus. */
    fun releaseHeldInputs() {
        if (activeMouseButton != 0 && canDispatchInput()) {
            val (cx, cy) = inputController.currentCursor()
            Host.nativeSendInputEvent(session, P.INPUT_MOUSE_UP, cx, cy, activeMouseButton, 0)
        }
        activeMouseButton = 0
        inputController.releaseAll()
        if (heldKeys.isNotEmpty()) {
            val keys = heldKeys.values.map { it.vk }.distinct()
            heldKeys.clear()
            for (vk in keys) sendKeyEvent(vk, false)
        }
        if (snapshot.fastForwardActive) {
            snapshot = snapshot.copy(fastForwardActive = false)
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
        releaseHeldInputs()
        hideSoftKeyboard()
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
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                    hints = RenderHints(context.applicationContext, session, generation)
                }
                lastPollNs = 0L
                snapshot = snapshot.copy(deliveryMode = SurfaceDeliveryMode.SharedAhbFallback)
                Choreographer.getInstance().postFrameCallback(vsync)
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
        releaseHeldInputs()
        if (snapshot.deliveryMode == null) return
        removeCallbacks(poll)
        Choreographer.getInstance().removeFrameCallback(vsync)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            hints?.close()
            hints = null
        }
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
                val hasStats = Host.nativeGetPresenterStats(session, presenterStats)
                val deduplicated = if (hasStats) presenterStats[0] else snapshot.deduplicatedFrames
                val incremental = if (hasStats) presenterStats[1] else snapshot.incrementalFrames
                val full = if (hasStats) presenterStats[2] else snapshot.fullFrames
                val dirtyTiles = if (hasStats) presenterStats[3].toInt() else snapshot.lastDirtyTiles
                val totalTiles = if (hasStats) presenterStats[4].toInt() else snapshot.lastTotalTiles
                val active = if (hasStats) presenterStats[5] != 0L else snapshot.presenterActive
                if (snapshot.frame != frame || snapshot.contentWidth != w || snapshot.contentHeight != h ||
                    snapshot.rendererPid != pid || snapshot.peerCount != count || snapshot.deliveryReason != error ||
                    snapshot.deduplicatedFrames != deduplicated || snapshot.incrementalFrames != incremental ||
                    snapshot.fullFrames != full || snapshot.lastDirtyTiles != dirtyTiles ||
                    snapshot.lastTotalTiles != totalTiles || snapshot.presenterActive != active) {
                    snapshot = snapshot.copy(
                        frame = frame, contentWidth = w, contentHeight = h, rendererPid = pid,
                        peerCount = count, deliveryReason = error,
                        deduplicatedFrames = deduplicated, incrementalFrames = incremental, fullFrames = full,
                        lastDirtyTiles = dirtyTiles, lastTotalTiles = totalTiles, presenterActive = active,
                    )
                }
            }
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

    private fun extractPointers(event: MotionEvent): List<TouchPointer> =
        List(event.pointerCount) { idx -> TouchPointer(event.getPointerId(idx), event.getX(idx), event.getY(idx)) }

    private fun isHardwareMouse(event: MotionEvent): Boolean =
        event.isFromSource(InputDevice.SOURCE_MOUSE) &&
            event.getToolType(0) == MotionEvent.TOOL_TYPE_MOUSE

    private fun mouseButtonFromState(buttonState: Int): Int = when {
        (buttonState and MotionEvent.BUTTON_SECONDARY) != 0 -> P.MOUSE_RIGHT
        (buttonState and MotionEvent.BUTTON_TERTIARY) != 0 -> P.MOUSE_MIDDLE
        else -> P.MOUSE_LEFT
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (!canDispatchInput()) return false
        if (event.actionMasked == MotionEvent.ACTION_DOWN) requestFocus()

        if (isHardwareMouse(event)) {
            if (Host.nativeMapTouch(session, event.x, event.y, pointer)) {
                inputController.syncCursor(pointer[0], pointer[1])
                when (event.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        activeMouseButton = mouseButtonFromState(event.buttonState)
                        Host.nativeSendInputEvent(session, P.INPUT_MOUSE_DOWN, pointer[0], pointer[1], activeMouseButton, 1)
                    }
                    MotionEvent.ACTION_MOVE -> {
                        Host.nativeSendInputEvent(session, P.INPUT_POINTER_MOVE, pointer[0], pointer[1], 0, 0)
                    }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        val btn = activeMouseButton.takeIf { it != 0 } ?: P.MOUSE_LEFT
                        activeMouseButton = 0
                        Host.nativeSendInputEvent(session, P.INPUT_MOUSE_UP, pointer[0], pointer[1], btn, 0)
                        if (event.actionMasked == MotionEvent.ACTION_UP) performClick()
                    }
                }
            }
            return true
        }

        val now = event.eventTime
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                inputController.onDown(TouchPointer(event.getPointerId(0), event.x, event.y), now)
            }
            MotionEvent.ACTION_POINTER_DOWN -> {
                val idx = event.actionIndex
                val ptr = TouchPointer(event.getPointerId(idx), event.getX(idx), event.getY(idx))
                inputController.onPointerDown(ptr, extractPointers(event), now)
            }
            MotionEvent.ACTION_MOVE -> {
                inputController.onMove(extractPointers(event))
            }
            MotionEvent.ACTION_POINTER_UP -> {
                val idx = event.actionIndex
                inputController.onPointerUp(event.getPointerId(idx), extractPointers(event), now)
            }
            MotionEvent.ACTION_UP -> {
                val idx = event.actionIndex
                inputController.onUp(TouchPointer(event.getPointerId(idx), event.getX(idx), event.getY(idx)), now)
                performClick()
            }
            MotionEvent.ACTION_CANCEL -> {
                inputController.onCancel()
            }
        }
        return true
    }

    override fun onGenericMotionEvent(event: MotionEvent): Boolean {
        if (!canDispatchInput()) return super.onGenericMotionEvent(event)
        when (event.actionMasked) {
            MotionEvent.ACTION_HOVER_MOVE -> {
                if (Host.nativeMapTouch(session, event.x, event.y, pointer)) {
                    inputController.syncCursor(pointer[0], pointer[1])
                    Host.nativeSendInputEvent(session, P.INPUT_POINTER_MOVE, pointer[0], pointer[1], 0, 0)
                    return true
                }
            }
            MotionEvent.ACTION_SCROLL -> {
                val vScroll = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
                if (vScroll != 0f) {
                    val mapped = if (Host.nativeMapTouch(session, event.x, event.y, pointer)) {
                        inputController.syncCursor(pointer[0], pointer[1])
                        pointer[0] to pointer[1]
                    } else {
                        inputController.currentCursor()
                    }
                    val delta = (vScroll * TouchInputController.WHEEL_DELTA).roundToInt()
                    if (delta != 0) {
                        Host.nativeSendInputEvent(session, P.INPUT_MOUSE_WHEEL, mapped.first, mapped.second, 0, delta)
                        return true
                    }
                }
            }
        }
        return super.onGenericMotionEvent(event)
    }

    fun sendMouseClick(button: Int = P.MOUSE_LEFT): Boolean {
        if (!canDispatchInput() || button !in P.MOUSE_LEFT..P.MOUSE_MIDDLE) return false
        inputController.clickAtCurrentCursor(button)
        return true
    }

    fun sendMouseWheel(delta: Int): Boolean {
        if (!canDispatchInput() || delta == 0) return false
        val (cx, cy) = inputController.currentCursor()
        return Host.nativeSendInputEvent(session, P.INPUT_MOUSE_WHEEL, cx, cy, 0, delta) == 0
    }

    fun sendKeyEvent(win32Vk: Int, down: Boolean): Boolean {
        if (session == 0L || !foreground || snapshot.deliveryMode == null || win32Vk !in 1..255) return false
        return Host.nativeSendInputEvent(session, if (down) P.INPUT_KEY_DOWN else P.INPUT_KEY_UP,
            0, 0, win32Vk, if (down) 1 else 0) == 0
    }

    fun sendUnicodeChar(codePoint: Int): Boolean {
        if (session == 0L || !foreground || snapshot.deliveryMode == null) return false
        if (codePoint <= 0 || codePoint > 0x10FFFF || codePoint in 0xD800..0xDFFF) return false
        return Host.nativeSendInputEvent(session, P.INPUT_UNICODE_CHAR, 0, 0, codePoint, 1) == 0
    }

    fun sendText(text: CharSequence): Boolean {
        if (text.isEmpty() || session == 0L || !foreground || snapshot.deliveryMode == null) return false
        var sentAny = false
        var i = 0
        while (i < text.length) {
            val cp = Character.codePointAt(text, i)
            i += Character.charCount(cp)
            when (cp) {
                '\n'.code -> {
                    sentAny = (sendKeyEvent(0x0D, true) && sendKeyEvent(0x0D, false)) || sentAny
                }
                '\r'.code -> Unit
                '\t'.code -> {
                    sentAny = (sendKeyEvent(0x09, true) && sendKeyEvent(0x09, false)) || sentAny
                }
                else -> {
                    sentAny = sendUnicodeChar(cp) || sentAny
                }
            }
        }
        return sentAny
    }

    override fun onCheckIsTextEditor(): Boolean = true

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection {
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        outAttrs.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or
            EditorInfo.IME_FLAG_NO_FULLSCREEN or
            EditorInfo.IME_ACTION_NONE
        return object : BaseInputConnection(this, false) {
            override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean {
                if (!text.isNullOrEmpty()) sendText(text)
                return true
            }

            override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
                val count = beforeLength.coerceAtLeast(0)
                if (count == 0 && afterLength == 0) {
                    sendKeyEvent(0x08, true)
                    sendKeyEvent(0x08, false)
                    return true
                }
                repeat(count) {
                    sendKeyEvent(0x08, true)
                    sendKeyEvent(0x08, false)
                }
                repeat(afterLength.coerceAtLeast(0)) {
                    sendKeyEvent(0x2E, true)
                    sendKeyEvent(0x2E, false)
                }
                return true
            }

            override fun sendKeyEvent(event: KeyEvent): Boolean = dispatchKeyEvent(event)
        }
    }

    // Win32 resolves a generic modifier to its left-hand key by default.
    private fun keyIdentity(vk: Int): Int = when (vk) {
        0x10 -> 0xA0
        0x11 -> 0xA2
        0x12 -> 0xA4
        else -> vk
    }

    private fun pressKey(owner: Pair<Int, Int>?, vk: Int, downTime: Long): Boolean {
        val shared = heldKeys.values.firstOrNull { keyIdentity(it.vk) == keyIdentity(vk) }
        if (shared == null && !sendKeyEvent(vk, true)) return false
        heldKeys[owner] = HeldKey(shared?.vk ?: vk, downTime)
        return true
    }

    private fun releaseKey(owner: Pair<Int, Int>?, downTime: Long = 0L): Boolean {
        val held = heldKeys[owner] ?: return true
        if (downTime < held.downTime) return true
        heldKeys.remove(owner)
        return heldKeys.values.any { it.vk == held.vk } || sendKeyEvent(held.vk, false)
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        val vk = virtualKey(keyCode)
        if (vk != 0) {
            val owner = event.deviceId to keyCode
            if (event.repeatCount == 0) return pressKey(owner, vk, event.downTime)
            // A repeat after focus loss must never start a fresh press.
            val held = heldKeys[owner] ?: return true
            return event.downTime < held.downTime || sendKeyEvent(held.vk, true)
        }
        val cp = event.unicodeChar
        if (cp > 0 && (cp and KeyCharacterMap.COMBINING_ACCENT) == 0 &&
            (event.metaState and KeyEvent.META_CTRL_MASK) == 0 && cp != '\n'.code) {
            if (sendUnicodeChar(cp)) return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean {
        val vk = virtualKey(keyCode)
        if (vk != 0) return releaseKey(event.deviceId to keyCode, event.downTime)
        return super.onKeyUp(keyCode, event)
    }

    @Suppress("DEPRECATION")
    override fun onKeyMultiple(keyCode: Int, repeatCount: Int, event: KeyEvent): Boolean {
        if (keyCode == KeyEvent.KEYCODE_UNKNOWN && !event.characters.isNullOrEmpty()) {
            if (sendText(event.characters)) return true
        }
        return super.onKeyMultiple(keyCode, repeatCount, event)
    }

    override fun performClick(): Boolean { super.performClick(); return true }

    fun close() {
        if (closed) return
        closed = true
        releaseHeldInputs()
        hideSoftKeyboard()
        detachSession()
        holder.removeCallback(this)
        snapshot = snapshot.copy(surfaceReady = false, width = 0, height = 0)
    }

    companion object {
        private const val HOST_POLL_INTERVAL_MS = 250L
        private val generations = AtomicInteger()

        /** Map an Android [KeyEvent] keyCode to its Win32 virtual key code, or `0` if unmapped. */
        internal fun virtualKey(keyCode: Int): Int = when (keyCode) {
            KeyEvent.KEYCODE_SPACE -> 0x20
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> 0x0D
            KeyEvent.KEYCODE_ESCAPE -> 0x1B
            KeyEvent.KEYCODE_TAB -> 0x09
            KeyEvent.KEYCODE_DEL -> 0x08
            KeyEvent.KEYCODE_FORWARD_DEL -> 0x2E
            KeyEvent.KEYCODE_INSERT -> 0x2D
            KeyEvent.KEYCODE_MOVE_HOME -> 0x24
            KeyEvent.KEYCODE_MOVE_END -> 0x23
            KeyEvent.KEYCODE_PAGE_UP -> 0x21
            KeyEvent.KEYCODE_PAGE_DOWN -> 0x22
            KeyEvent.KEYCODE_DPAD_LEFT -> 0x25
            KeyEvent.KEYCODE_DPAD_UP -> 0x26
            KeyEvent.KEYCODE_DPAD_RIGHT -> 0x27
            KeyEvent.KEYCODE_DPAD_DOWN -> 0x28
            KeyEvent.KEYCODE_SHIFT_LEFT -> 0xA0
            KeyEvent.KEYCODE_SHIFT_RIGHT -> 0xA1
            KeyEvent.KEYCODE_CTRL_LEFT -> 0xA2
            KeyEvent.KEYCODE_CTRL_RIGHT -> 0xA3
            KeyEvent.KEYCODE_ALT_LEFT -> 0xA4
            KeyEvent.KEYCODE_ALT_RIGHT -> 0xA5
            KeyEvent.KEYCODE_META_LEFT -> 0x5B
            KeyEvent.KEYCODE_META_RIGHT -> 0x5C
            KeyEvent.KEYCODE_CAPS_LOCK -> 0x14
            KeyEvent.KEYCODE_NUM_LOCK -> 0x90
            KeyEvent.KEYCODE_SCROLL_LOCK -> 0x91
            KeyEvent.KEYCODE_SYSRQ -> 0x2C
            KeyEvent.KEYCODE_BREAK -> 0x13
            KeyEvent.KEYCODE_MENU -> 0x5D
            KeyEvent.KEYCODE_SEMICOLON -> 0xBA
            KeyEvent.KEYCODE_EQUALS -> 0xBB
            KeyEvent.KEYCODE_COMMA -> 0xBC
            KeyEvent.KEYCODE_MINUS -> 0xBD
            KeyEvent.KEYCODE_PERIOD -> 0xBE
            KeyEvent.KEYCODE_SLASH -> 0xBF
            KeyEvent.KEYCODE_GRAVE -> 0xC0
            KeyEvent.KEYCODE_LEFT_BRACKET -> 0xDB
            KeyEvent.KEYCODE_BACKSLASH -> 0xDC
            KeyEvent.KEYCODE_RIGHT_BRACKET -> 0xDD
            KeyEvent.KEYCODE_APOSTROPHE -> 0xDE
            KeyEvent.KEYCODE_NUMPAD_MULTIPLY -> 0x6A
            KeyEvent.KEYCODE_NUMPAD_ADD -> 0x6B
            KeyEvent.KEYCODE_NUMPAD_SUBTRACT -> 0x6D
            KeyEvent.KEYCODE_NUMPAD_DOT -> 0x6E
            KeyEvent.KEYCODE_NUMPAD_DIVIDE -> 0x6F
            in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z -> 'A'.code + (keyCode - KeyEvent.KEYCODE_A)
            in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> '0'.code + (keyCode - KeyEvent.KEYCODE_0)
            in KeyEvent.KEYCODE_NUMPAD_0..KeyEvent.KEYCODE_NUMPAD_9 -> 0x60 + (keyCode - KeyEvent.KEYCODE_NUMPAD_0)
            in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F12 -> 0x70 + (keyCode - KeyEvent.KEYCODE_F1)
            else -> 0
        }
    }
}
