package io.umeshu.runtime

import io.umeshu.runtime.UmeshuProtocol as P
import kotlin.math.hypot
import kotlin.math.roundToInt

/** Snapshot of one touch contact in view coordinates. */
internal data class TouchPointer(val id: Int, val x: Float, val y: Float)

/**
 * Pure gesture, virtual trackpad, and fast-forward input state machine.
 * Kept free of Android framework dependencies so every transition can be unit-tested on the JVM.
 */
internal class TouchInputController(
    private val mapPoint: (Float, Float) -> Pair<Int, Int>?,
    private val contentBounds: () -> Pair<Int, Int>,
    private val viewBounds: () -> Pair<Int, Int>,
    private val emitMouse: (kind: Int, x: Int, y: Int, code: Int, value: Int) -> Unit,
    private val emitKey: (vk: Int, down: Boolean) -> Boolean,
    private val scheduleDelayed: (Long, Runnable) -> Unit,
    private val cancelDelayed: (Runnable) -> Unit,
    var touchSlopPx: Float = 24f,
    var wheelStepPx: Float = 48f,
    var multiTouchGraceMs: Long = 75L,
    var clickHoldMs: Long = DEFAULT_CLICK_HOLD_MS,
    var tapTimeoutMs: Long = 280L,
    var doubleTapTimeoutMs: Long = 280L,
    var trackpadSensitivity: Float = 1.0f,
    var fastForwardKeyVk: Int = VK_CONTROL,
) {
    private enum class GestureState {
        IDLE,
        SINGLE_FINGER,
        TRACKPAD_DRAG,
        TWO_FINGER,
        TWO_FINGER_ENDING,
    }

    var touchMode: TouchMode = TouchMode.DIRECT
        private set
    var fastForwardMode: FastForwardMode = FastForwardMode.HOLD
        private set
    var fastForwardActive: Boolean = false
        private set

    var cursorX: Int = 0
        private set
    var cursorY: Int = 0
        private set
    private var cursorInitialized = false
    private var cursorAccumX = 0f
    private var cursorAccumY = 0f

    private var state = GestureState.IDLE
    private var primaryId = -1
    private var primaryDownX = 0f
    private var primaryDownY = 0f
    private var primaryLastX = 0f
    private var primaryLastY = 0f
    private var primaryDownTimeMs = 0L
    private var primaryMoved = false

    private var pendingDirectLeftDown = false
    private var pendingDownContentX = 0
    private var pendingDownContentY = 0
    private var leftButtonHeld = false

    private var lastSingleTapTimeMs = Long.MIN_VALUE
    private var lastSingleTapViewX = 0f
    private var lastSingleTapViewY = 0f

    private var secondId = -1
    private var secondDownX = 0f
    private var secondDownY = 0f
    private var twoFingerDownTimeMs = 0L
    private var twoFingerLastAvgY = 0f
    private var twoFingerMoved = false
    private var wheelAccumPx = 0f
    private var pendingRightClick = false
    private var rightClickX = 0
    private var rightClickY = 0
    private var pendingClickReleaseButton = 0
    private var pendingClickReleaseX = 0
    private var pendingClickReleaseY = 0

    private val releasePendingClick = Runnable {
        val button = pendingClickReleaseButton
        if (button == 0) return@Runnable
        pendingClickReleaseButton = 0
        emitMouse(P.INPUT_MOUSE_UP, pendingClickReleaseX, pendingClickReleaseY, button, 0)
    }

    private val commitDirectLeftDown = Runnable {
        if (!pendingDirectLeftDown || state != GestureState.SINGLE_FINGER || touchMode != TouchMode.DIRECT) return@Runnable
        pendingDirectLeftDown = false
        leftButtonHeld = true
        cursorX = pendingDownContentX
        cursorY = pendingDownContentY
        cursorInitialized = true
        emitMouse(P.INPUT_MOUSE_DOWN, cursorX, cursorY, P.MOUSE_LEFT, 1)
    }

    fun setTouchMode(mode: TouchMode) {
        if (touchMode == mode) return
        cancelTouchGesture()
        touchMode = mode
        if (mode == TouchMode.TRACKPAD) ensureCursorInitialized()
    }

    fun setFastForwardMode(mode: FastForwardMode) {
        if (fastForwardMode == mode) return
        setFastForwardActive(false)
        fastForwardMode = mode
    }

    fun setFastForwardActive(active: Boolean): Boolean {
        if (fastForwardActive == active) return false
        val sent = emitKey(fastForwardKeyVk, active)
        if (active && !sent) return false
        fastForwardActive = active
        return true
    }

    fun toggleFastForward(): Boolean = setFastForwardActive(!fastForwardActive)

    fun syncCursor(x: Int, y: Int) {
        val (cw, ch) = contentBounds()
        if (cw > 0 && ch > 0) {
            cursorX = x.coerceIn(0, cw - 1)
            cursorY = y.coerceIn(0, ch - 1)
        } else {
            cursorX = x.coerceAtLeast(0)
            cursorY = y.coerceAtLeast(0)
        }
        cursorInitialized = true
        cursorAccumX = cursorX.toFloat()
        cursorAccumY = cursorY.toFloat()
    }

    fun currentCursor(): Pair<Int, Int> {
        ensureCursorInitialized()
        return cursorX to cursorY
    }

    fun releaseAll() {
        cancelTouchGesture()
        setFastForwardActive(false)
    }

    fun clickAtCurrentCursor(button: Int) {
        ensureCursorInitialized()
        emitSyntheticClick(cursorX, cursorY, button)
    }

    private fun flushPendingClickRelease() {
        if (pendingClickReleaseButton == 0) return
        cancelDelayed(releasePendingClick)
        releasePendingClick.run()
    }

    private fun emitSyntheticClick(x: Int, y: Int, button: Int) {
        flushPendingClickRelease()
        emitMouse(P.INPUT_MOUSE_DOWN, x, y, button, 1)
        if (clickHoldMs > 0L) {
            pendingClickReleaseButton = button
            pendingClickReleaseX = x
            pendingClickReleaseY = y
            scheduleDelayed(clickHoldMs, releasePendingClick)
        } else {
            emitMouse(P.INPUT_MOUSE_UP, x, y, button, 0)
        }
    }

    fun onDown(pointer: TouchPointer, timeMs: Long) {
        cancelTouchGesture()
        primaryId = pointer.id
        primaryDownX = pointer.x
        primaryDownY = pointer.y
        primaryLastX = pointer.x
        primaryLastY = pointer.y
        primaryDownTimeMs = timeMs
        primaryMoved = false

        when (touchMode) {
            TouchMode.DIRECT -> {
                val mapped = mapPoint(pointer.x, pointer.y) ?: return
                state = GestureState.SINGLE_FINGER
                pendingDownContentX = mapped.first
                pendingDownContentY = mapped.second
                syncCursor(mapped.first, mapped.second)
                pendingDirectLeftDown = true
                if (multiTouchGraceMs > 0L) {
                    scheduleDelayed(multiTouchGraceMs, commitDirectLeftDown)
                } else {
                    commitDirectLeftDown.run()
                }
            }
            TouchMode.TRACKPAD -> {
                ensureCursorInitialized()
                val isDoubleTap = lastSingleTapTimeMs != Long.MIN_VALUE &&
                    (timeMs - lastSingleTapTimeMs) <= doubleTapTimeoutMs &&
                    hypot((pointer.x - lastSingleTapViewX).toDouble(), (pointer.y - lastSingleTapViewY).toDouble()) <= touchSlopPx * 2.5
                if (isDoubleTap) {
                    lastSingleTapTimeMs = Long.MIN_VALUE
                    state = GestureState.TRACKPAD_DRAG
                    leftButtonHeld = true
                    emitMouse(P.INPUT_MOUSE_DOWN, cursorX, cursorY, P.MOUSE_LEFT, 1)
                } else {
                    state = GestureState.SINGLE_FINGER
                }
            }
        }
    }

    fun onPointerDown(second: TouchPointer, allPointers: List<TouchPointer>, timeMs: Long) {
        if (state == GestureState.TWO_FINGER || state == GestureState.TWO_FINGER_ENDING) return
        flushPendingClickRelease()
        if (pendingDirectLeftDown) {
            cancelDelayed(commitDirectLeftDown)
            pendingDirectLeftDown = false
        }
        if (leftButtonHeld) {
            leftButtonHeld = false
            emitMouse(P.INPUT_MOUSE_UP, cursorX, cursorY, P.MOUSE_LEFT, 0)
        }
        val first = allPointers.firstOrNull { it.id == primaryId } ?: allPointers.firstOrNull { it.id != second.id } ?: return
        primaryId = first.id
        primaryDownX = first.x
        primaryDownY = first.y
        primaryLastX = first.x
        primaryLastY = first.y
        secondId = second.id
        secondDownX = second.x
        secondDownY = second.y
        twoFingerDownTimeMs = timeMs
        twoFingerLastAvgY = (first.y + second.y) * 0.5f
        twoFingerMoved = false
        wheelAccumPx = 0f
        pendingRightClick = false
        state = GestureState.TWO_FINGER
        ensureCursorInitialized()
    }

    fun onMove(allPointers: List<TouchPointer>) {
        when (state) {
            GestureState.SINGLE_FINGER -> {
                val p = allPointers.firstOrNull { it.id == primaryId } ?: return
                val dist = hypot((p.x - primaryDownX).toDouble(), (p.y - primaryDownY).toDouble()).toFloat()
                if (dist > touchSlopPx) primaryMoved = true

                if (touchMode == TouchMode.DIRECT) {
                    if (pendingDirectLeftDown && primaryMoved) {
                        cancelDelayed(commitDirectLeftDown)
                        commitDirectLeftDown.run()
                    }
                    if (leftButtonHeld) {
                        val mapped = mapPoint(p.x, p.y)
                        if (mapped != null) {
                            syncCursor(mapped.first, mapped.second)
                            emitMouse(P.INPUT_POINTER_MOVE, cursorX, cursorY, 0, 0)
                        }
                    }
                } else {
                    moveTrackpadCursor(p.x - primaryLastX, p.y - primaryLastY)
                }
                primaryLastX = p.x
                primaryLastY = p.y
            }
            GestureState.TRACKPAD_DRAG -> {
                val p = allPointers.firstOrNull { it.id == primaryId } ?: return
                moveTrackpadCursor(p.x - primaryLastX, p.y - primaryLastY)
                primaryLastX = p.x
                primaryLastY = p.y
            }
            GestureState.TWO_FINGER -> {
                val p1 = allPointers.firstOrNull { it.id == primaryId } ?: return
                val p2 = allPointers.firstOrNull { it.id == secondId } ?: return
                val d1 = hypot((p1.x - primaryDownX).toDouble(), (p1.y - primaryDownY).toDouble()).toFloat()
                val d2 = hypot((p2.x - secondDownX).toDouble(), (p2.y - secondDownY).toDouble()).toFloat()
                if (d1 > touchSlopPx || d2 > touchSlopPx) twoFingerMoved = true

                val avgY = (p1.y + p2.y) * 0.5f
                wheelAccumPx += (avgY - twoFingerLastAvgY)
                twoFingerLastAvgY = avgY

                if (twoFingerMoved && wheelStepPx > 0f) {
                    if (touchMode == TouchMode.DIRECT) {
                        val mid = mapPoint((p1.x + p2.x) * 0.5f, avgY)
                        if (mid != null) syncCursor(mid.first, mid.second)
                    } else {
                        ensureCursorInitialized()
                    }
                    while (wheelAccumPx >= wheelStepPx) {
                        wheelAccumPx -= wheelStepPx
                        emitMouse(P.INPUT_MOUSE_WHEEL, cursorX, cursorY, 0, WHEEL_DELTA)
                    }
                    while (wheelAccumPx <= -wheelStepPx) {
                        wheelAccumPx += wheelStepPx
                        emitMouse(P.INPUT_MOUSE_WHEEL, cursorX, cursorY, 0, -WHEEL_DELTA)
                    }
                }
            }
            GestureState.IDLE, GestureState.TWO_FINGER_ENDING -> Unit
        }
    }

    fun onPointerUp(liftedId: Int, allPointers: List<TouchPointer>, timeMs: Long) {
        if (state != GestureState.TWO_FINGER) return
        if (liftedId != primaryId && liftedId != secondId) return
        if (!twoFingerMoved && (timeMs - twoFingerDownTimeMs) <= tapTimeoutMs) {
            val p1 = allPointers.firstOrNull { it.id == primaryId }
            val p2 = allPointers.firstOrNull { it.id == secondId }
            val target = if (touchMode == TouchMode.DIRECT && p1 != null && p2 != null) {
                mapPoint((p1.x + p2.x) * 0.5f, (p1.y + p2.y) * 0.5f)
            } else {
                ensureCursorInitialized()
                cursorX to cursorY
            }
            if (target != null) {
                pendingRightClick = true
                rightClickX = target.first
                rightClickY = target.second
                syncCursor(target.first, target.second)
            }
        }
        state = GestureState.TWO_FINGER_ENDING
    }

    fun onUp(pointer: TouchPointer, timeMs: Long) {
        if (pendingDirectLeftDown) {
            cancelDelayed(commitDirectLeftDown)
            pendingDirectLeftDown = false
            val mapped = mapPoint(pointer.x, pointer.y) ?: (pendingDownContentX to pendingDownContentY)
            syncCursor(mapped.first, mapped.second)
            emitSyntheticClick(cursorX, cursorY, P.MOUSE_LEFT)
            resetGesture()
            return
        }

        when (state) {
            GestureState.TWO_FINGER, GestureState.TWO_FINGER_ENDING -> {
                if (pendingRightClick) {
                    emitSyntheticClick(rightClickX, rightClickY, P.MOUSE_RIGHT)
                }
            }
            GestureState.TRACKPAD_DRAG -> {
                if (leftButtonHeld) {
                    leftButtonHeld = false
                    emitMouse(P.INPUT_MOUSE_UP, cursorX, cursorY, P.MOUSE_LEFT, 0)
                }
            }
            GestureState.SINGLE_FINGER -> {
                if (touchMode == TouchMode.DIRECT) {
                    val mapped = mapPoint(pointer.x, pointer.y)
                    if (mapped != null) syncCursor(mapped.first, mapped.second)
                    if (leftButtonHeld) {
                        leftButtonHeld = false
                        emitMouse(P.INPUT_MOUSE_UP, cursorX, cursorY, P.MOUSE_LEFT, 0)
                    }
                } else {
                    if (!primaryMoved && (timeMs - primaryDownTimeMs) <= tapTimeoutMs) {
                        ensureCursorInitialized()
                        emitSyntheticClick(cursorX, cursorY, P.MOUSE_LEFT)
                        lastSingleTapTimeMs = timeMs
                        lastSingleTapViewX = pointer.x
                        lastSingleTapViewY = pointer.y
                    }
                }
            }
            GestureState.IDLE -> Unit
        }
        resetGesture()
    }

    fun onCancel() = cancelTouchGesture()

    private fun cancelTouchGesture() {
        flushPendingClickRelease()
        if (pendingDirectLeftDown) {
            cancelDelayed(commitDirectLeftDown)
            pendingDirectLeftDown = false
        }
        if (leftButtonHeld) {
            leftButtonHeld = false
            emitMouse(P.INPUT_MOUSE_UP, cursorX, cursorY, P.MOUSE_LEFT, 0)
        }
        resetGesture()
    }

    private fun resetGesture() {
        state = GestureState.IDLE
        primaryId = -1
        secondId = -1
        primaryMoved = false
        twoFingerMoved = false
        wheelAccumPx = 0f
        pendingRightClick = false
    }

    private fun ensureCursorInitialized() {
        val (cw, ch) = contentBounds()
        if (cw <= 0 || ch <= 0) return
        if (!cursorInitialized) {
            cursorX = cw / 2
            cursorY = ch / 2
            cursorAccumX = cursorX.toFloat()
            cursorAccumY = cursorY.toFloat()
            cursorInitialized = true
        } else {
            cursorX = cursorX.coerceIn(0, cw - 1)
            cursorY = cursorY.coerceIn(0, ch - 1)
            cursorAccumX = cursorAccumX.coerceIn(0f, (cw - 1).toFloat())
            cursorAccumY = cursorAccumY.coerceIn(0f, (ch - 1).toFloat())
        }
    }

    private fun moveTrackpadCursor(dx: Float, dy: Float) {
        val (cw, ch) = contentBounds()
        if (cw <= 0 || ch <= 0) return
        ensureCursorInitialized()
        val (vw, vh) = viewBounds()
        val scale = if (vw > 0 && vh > 0) {
            val scaleX = cw.toFloat() / vw.toFloat()
            val scaleY = ch.toFloat() / vh.toFloat()
            maxOf(scaleX, scaleY) * trackpadSensitivity
        } else {
            trackpadSensitivity
        }
        cursorAccumX = (cursorAccumX + dx * scale).coerceIn(0f, (cw - 1).toFloat())
        cursorAccumY = (cursorAccumY + dy * scale).coerceIn(0f, (ch - 1).toFloat())
        val nextX = cursorAccumX.roundToInt().coerceIn(0, cw - 1)
        val nextY = cursorAccumY.roundToInt().coerceIn(0, ch - 1)
        if (nextX != cursorX || nextY != cursorY) {
            cursorX = nextX
            cursorY = nextY
            emitMouse(P.INPUT_POINTER_MOVE, cursorX, cursorY, 0, 0)
        }
    }

    companion object {
        const val WHEEL_DELTA = 120
        const val VK_CONTROL = 0x11
        /** Hold synthetic tap clicks long enough for GetAsyncKeyState-polling engines (e.g. BGI). */
        const val DEFAULT_CLICK_HOLD_MS = 80L
    }
}
