package io.umeshu.mobile.automation

import java.io.File
import kotlin.math.hypot

data class RecordedPointer(
    val id: Int,
    val viewX: Float,
    val viewY: Float,
)

/**
 * Records manual human input interactions (touch, hardware mouse, keyboard, text) into
 * `<DIR>/inputs.ndjson` using mapped game content coordinates and relative `at_ms` timestamps.
 *
 * Pure Kotlin state machine — free of Android framework dependencies so every gesture and
 * recording path is unit-testable on the JVM.
 */
class ManualInputRecorder(
    private val mapViewToContent: (Float, Float) -> Pair<Int, Int>?,
    private val onRecord: (TimedInput) -> Unit,
    private val touchSlopPx: Float = 16f,
    private val tapTimeoutMs: Long = 280L,
) {
    private var baseTimeMs: Long? = null
    private var lastAtMs: Long = 0L

    // Hardware mouse tracking
    private var lastMoveX: Int = Int.MIN_VALUE
    private var lastMoveY: Int = Int.MIN_VALUE

    // Touch gesture tracking (DIRECT mapped coordinates)
    private enum class TouchPhase {
        IDLE,
        SINGLE_PENDING,
        SINGLE_DRAG,
        TWO_FINGER,
        TWO_FINGER_ENDING,
    }

    private var phase = TouchPhase.IDLE
    private var primaryId = -1
    private var primaryDownViewX = 0f
    private var primaryDownViewY = 0f
    private var primaryDownContentX = 0
    private var primaryDownContentY = 0
    private var primaryLastContentX = 0
    private var primaryLastContentY = 0

    private var secondId = -1
    private var secondDownViewX = 0f
    private var secondDownViewY = 0f
    private var twoFingerDownMs = 0L
    private var twoFingerMoved = false
    private var pendingRightClickX = 0
    private var pendingRightClickY = 0
    private var pendingRightClick = false

    @Synchronized
    fun resetClock(nowMs: Long) {
        baseTimeMs = nowMs
        lastAtMs = 0L
    }

    private fun relativeMs(nowMs: Long): Long {
        val base = baseTimeMs ?: nowMs.also { baseTimeMs = it }
        val delta = (nowMs - base).coerceAtLeast(0L)
        if (delta > lastAtMs) lastAtMs = delta
        return lastAtMs
    }

    private fun emit(nowMs: Long, command: AutomationCommand) {
        onRecord(TimedInput(relativeMs(nowMs), command))
    }

    @Synchronized
    fun onHardwareMouseDown(viewX: Float, viewY: Float, button: MouseButton, nowMs: Long) {
        val (cx, cy) = mapViewToContent(viewX, viewY) ?: return
        lastMoveX = cx
        lastMoveY = cy
        emit(nowMs, AutomationCommand.MouseDown(cx, cy, button))
    }

    @Synchronized
    fun onHardwareMouseMove(viewX: Float, viewY: Float, nowMs: Long) {
        val (cx, cy) = mapViewToContent(viewX, viewY) ?: return
        if (cx == lastMoveX && cy == lastMoveY) return
        lastMoveX = cx
        lastMoveY = cy
        emit(nowMs, AutomationCommand.Move(cx, cy))
    }

    @Synchronized
    fun onHardwareMouseUp(viewX: Float, viewY: Float, button: MouseButton, nowMs: Long) {
        val (cx, cy) = mapViewToContent(viewX, viewY) ?: return
        lastMoveX = cx
        lastMoveY = cy
        emit(nowMs, AutomationCommand.MouseUp(cx, cy, button))
    }

    @Synchronized
    fun onTouchDown(pointer: RecordedPointer, nowMs: Long) {
        if (phase == TouchPhase.SINGLE_DRAG) {
            emit(nowMs, AutomationCommand.MouseUp(primaryLastContentX, primaryLastContentY, MouseButton.LEFT))
        }
        resetTouch()
        val mapped = mapViewToContent(pointer.viewX, pointer.viewY) ?: return
        primaryId = pointer.id
        primaryDownViewX = pointer.viewX
        primaryDownViewY = pointer.viewY
        primaryDownContentX = mapped.first
        primaryDownContentY = mapped.second
        primaryLastContentX = mapped.first
        primaryLastContentY = mapped.second
        phase = TouchPhase.SINGLE_PENDING
    }

    @Synchronized
    fun onTouchPointerDown(second: RecordedPointer, allPointers: List<RecordedPointer>, nowMs: Long) {
        if (phase == TouchPhase.TWO_FINGER || phase == TouchPhase.TWO_FINGER_ENDING) return
        if (phase == TouchPhase.SINGLE_DRAG) {
            emit(nowMs, AutomationCommand.MouseUp(primaryLastContentX, primaryLastContentY, MouseButton.LEFT))
        }
        val first = allPointers.firstOrNull { it.id == primaryId }
            ?: allPointers.firstOrNull { it.id != second.id }
            ?: return
        primaryId = first.id
        primaryDownViewX = first.viewX
        primaryDownViewY = first.viewY
        secondId = second.id
        secondDownViewX = second.viewX
        secondDownViewY = second.viewY
        twoFingerDownMs = nowMs
        twoFingerMoved = false
        pendingRightClick = false
        phase = TouchPhase.TWO_FINGER
    }

    @Synchronized
    fun onTouchMove(allPointers: List<RecordedPointer>, nowMs: Long) {
        when (phase) {
            TouchPhase.SINGLE_PENDING -> {
                val p = allPointers.firstOrNull { it.id == primaryId } ?: return
                val dist = hypot((p.viewX - primaryDownViewX).toDouble(), (p.viewY - primaryDownViewY).toDouble()).toFloat()
                if (dist > touchSlopPx) {
                    phase = TouchPhase.SINGLE_DRAG
                    emit(nowMs, AutomationCommand.MouseDown(primaryDownContentX, primaryDownContentY, MouseButton.LEFT))
                    val mapped = mapViewToContent(p.viewX, p.viewY)
                    if (mapped != null && (mapped.first != primaryLastContentX || mapped.second != primaryLastContentY)) {
                        primaryLastContentX = mapped.first
                        primaryLastContentY = mapped.second
                        emit(nowMs, AutomationCommand.Move(mapped.first, mapped.second))
                    }
                }
            }
            TouchPhase.SINGLE_DRAG -> {
                val p = allPointers.firstOrNull { it.id == primaryId } ?: return
                val mapped = mapViewToContent(p.viewX, p.viewY) ?: return
                if (mapped.first != primaryLastContentX || mapped.second != primaryLastContentY) {
                    primaryLastContentX = mapped.first
                    primaryLastContentY = mapped.second
                    emit(nowMs, AutomationCommand.Move(mapped.first, mapped.second))
                }
            }
            TouchPhase.TWO_FINGER -> {
                val p1 = allPointers.firstOrNull { it.id == primaryId } ?: return
                val p2 = allPointers.firstOrNull { it.id == secondId } ?: return
                val d1 = hypot((p1.viewX - primaryDownViewX).toDouble(), (p1.viewY - primaryDownViewY).toDouble()).toFloat()
                val d2 = hypot((p2.viewX - secondDownViewX).toDouble(), (p2.viewY - secondDownViewY).toDouble()).toFloat()
                if (d1 > touchSlopPx || d2 > touchSlopPx) twoFingerMoved = true
            }
            TouchPhase.IDLE, TouchPhase.TWO_FINGER_ENDING -> Unit
        }
    }

    @Synchronized
    fun onTouchPointerUp(liftedId: Int, allPointers: List<RecordedPointer>, nowMs: Long) {
        if (phase != TouchPhase.TWO_FINGER) return
        if (liftedId != primaryId && liftedId != secondId) return
        if (!twoFingerMoved && (nowMs - twoFingerDownMs) <= tapTimeoutMs) {
            val p1 = allPointers.firstOrNull { it.id == primaryId }
            val p2 = allPointers.firstOrNull { it.id == secondId }
            if (p1 != null && p2 != null) {
                val mid = mapViewToContent((p1.viewX + p2.viewX) * 0.5f, (p1.viewY + p2.viewY) * 0.5f)
                if (mid != null) {
                    pendingRightClick = true
                    pendingRightClickX = mid.first
                    pendingRightClickY = mid.second
                }
            }
        }
        phase = TouchPhase.TWO_FINGER_ENDING
    }

    @Synchronized
    fun onTouchUp(pointer: RecordedPointer, nowMs: Long) {
        when (phase) {
            TouchPhase.SINGLE_PENDING -> {
                val mapped = mapViewToContent(pointer.viewX, pointer.viewY)
                    ?: (primaryDownContentX to primaryDownContentY)
                emit(nowMs, AutomationCommand.Click(mapped.first, mapped.second, MouseButton.LEFT))
            }
            TouchPhase.SINGLE_DRAG -> {
                val mapped = mapViewToContent(pointer.viewX, pointer.viewY)
                    ?: (primaryLastContentX to primaryLastContentY)
                primaryLastContentX = mapped.first
                primaryLastContentY = mapped.second
                emit(nowMs, AutomationCommand.MouseUp(mapped.first, mapped.second, MouseButton.LEFT))
            }
            TouchPhase.TWO_FINGER, TouchPhase.TWO_FINGER_ENDING -> {
                if (pendingRightClick) {
                    emit(nowMs, AutomationCommand.Click(pendingRightClickX, pendingRightClickY, MouseButton.RIGHT))
                }
            }
            TouchPhase.IDLE -> Unit
        }
        resetTouch()
    }

    @Synchronized
    fun onTouchCancel(nowMs: Long) {
        if (phase == TouchPhase.SINGLE_DRAG) {
            emit(nowMs, AutomationCommand.MouseUp(primaryLastContentX, primaryLastContentY, MouseButton.LEFT))
        }
        resetTouch()
    }

    @Synchronized
    fun onKeyDown(vkCode: Int, repeatCount: Int, nowMs: Long) {
        if (repeatCount != 0 || vkCode !in AutomationCommand.MIN_VK..AutomationCommand.MAX_VK) return
        emit(nowMs, AutomationCommand.KeyDown(vkCode))
    }

    @Synchronized
    fun onKeyUp(vkCode: Int, nowMs: Long) {
        if (vkCode !in AutomationCommand.MIN_VK..AutomationCommand.MAX_VK) return
        emit(nowMs, AutomationCommand.KeyUp(vkCode))
    }

    @Synchronized
    fun onText(text: String, nowMs: Long) {
        if (text.isEmpty() || text.length > AutomationCommand.MAX_TEXT_LENGTH || '\u0000' in text) return
        emit(nowMs, AutomationCommand.Text(text))
    }

    private fun resetTouch() {
        phase = TouchPhase.IDLE
        primaryId = -1
        secondId = -1
        twoFingerMoved = false
        pendingRightClick = false
    }
}

/**
 * Thread-safe NDJSON sink that appends recorded [TimedInput] items to `<DIR>/inputs.ndjson`.
 */
class AutomationInputsFileWriter(private val file: File) {
    private val lock = Any()

    fun append(input: TimedInput) {
        synchronized(lock) {
            AutomationPaths.appendLine(file, input.toJson().toJsonString())
        }
    }
}
