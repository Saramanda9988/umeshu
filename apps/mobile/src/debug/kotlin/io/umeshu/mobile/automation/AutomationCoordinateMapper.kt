package io.umeshu.mobile.automation

import kotlin.math.floor
import kotlin.math.max
import kotlin.math.min
import kotlin.math.nextDown
import kotlin.math.roundToInt

/**
 * Pure Kotlin viewport layout & coordinate mapper matching `crates/umeshu-host/src/geometry.rs`.
 * Keeps Android automation coordinate mapping (`content <-> view`) and in-app capture cropping
 * mathematically identical to `nativeMapTouch` and `ASurfaceControl` geometry across all scaling modes.
 */
enum class AutomationScalingMode(val wire: String) {
    FIT("fit"),
    INTEGER("integer"),
    STRETCH("stretch"),
    FILL("fill");

    companion object {
        fun fromWire(value: String?): AutomationScalingMode =
            entries.firstOrNull { it.wire.equals(value?.trim(), ignoreCase = true) } ?: FIT
    }
}

data class ViewportRect(
    val x: Int,
    val y: Int,
    val width: Int,
    val height: Int,
) {
    val right: Int get() = x + width
    val bottom: Int get() = y + height
}

data class CaptureCrop(
    val srcInView: ViewportRect,
    val outputWidth: Int,
    val outputHeight: Int,
)

data class ViewportLayout(
    val contentWidth: Int,
    val contentHeight: Int,
    val viewWidth: Int,
    val viewHeight: Int,
    val dst: ViewportRect,
    val scaleX: Double,
    val scaleY: Double,
) {
    /**
     * Inverse of presentation transform: maps view coordinates to game content coordinates.
     * Matches `umeshu_host::geometry::Letterbox::view_to_content`.
     */
    fun viewToContent(viewX: Float, viewY: Float): Pair<Int, Int> {
        fun mapAxis(
            point: Float,
            extent: Int,
            origin: Int,
            rendered: Int,
            content: Int,
            scale: Double,
        ): Double = if (rendered > extent) {
            val visible = point.coerceIn(0f, extent.toFloat().nextDown())
            (visible.toDouble() - origin.toDouble()) * content.toDouble() / rendered.toDouble()
        } else {
            (point.toDouble() - origin.toDouble()) / scale
        }

        val cx = mapAxis(viewX, viewWidth, dst.x, dst.width, contentWidth, scaleX)
        val cy = mapAxis(viewY, viewHeight, dst.y, dst.height, contentHeight, scaleY)
        val mappedX = floor(cx).coerceIn(0.0, (contentWidth - 1).toDouble()).toInt()
        val mappedY = floor(cy).coerceIn(0.0, (contentHeight - 1).toDouble()).toInt()
        return mappedX to mappedY
    }

    /**
     * Forward transform: maps a game content pixel `(contentX, contentY)` to the exact view coordinate
     * at the center of that pixel so `nativeMapTouch` maps it back to `(contentX, contentY)`.
     * Returns `null` if `(contentX, contentY)` is out of content bounds or cropped outside the view.
     */
    fun contentToView(contentX: Int, contentY: Int): Pair<Float, Float>? {
        if (contentX !in 0 until contentWidth || contentY !in 0 until contentHeight) return null

        fun forwardAxis(
            coord: Int,
            extent: Int,
            origin: Int,
            rendered: Int,
            content: Int,
            scale: Double,
        ): Float? {
            val raw = if (rendered > extent) {
                origin.toDouble() + ((coord.toDouble() + 0.5) * rendered.toDouble()) / content.toDouble()
            } else {
                origin.toDouble() + (coord.toDouble() + 0.5) * scale
            }
            val maxVisible = extent.toFloat().nextDown()
            if (rendered > extent && (raw < 0.0 || raw >= extent.toDouble())) {
                return null
            }
            val candidate = raw.toFloat().coerceIn(0f, maxVisible)
            return candidate
        }

        val vx = forwardAxis(contentX, viewWidth, dst.x, dst.width, contentWidth, scaleX) ?: return null
        val vy = forwardAxis(contentY, viewHeight, dst.y, dst.height, contentHeight, scaleY) ?: return null
        return vx to vy
    }

    /**
     * Computes the visible game viewport rectangle inside the SurfaceView for in-app capture,
     * stripping pillarbox/letterbox margins. When uncropped, outputs at native game content size so
     * captured PNG pixels align 1:1 with mapped input coordinates.
     */
    fun captureCropInView(): CaptureCrop {
        val left = dst.x.coerceIn(0, viewWidth)
        val top = dst.y.coerceIn(0, viewHeight)
        val right = dst.right.coerceIn(left, viewWidth)
        val bottom = dst.bottom.coerceIn(top, viewHeight)
        val srcWidth = max(1, right - left)
        val srcHeight = max(1, bottom - top)
        val cropped = dst.width > viewWidth || dst.height > viewHeight
        val outWidth = if (cropped) srcWidth else contentWidth
        val outHeight = if (cropped) srcHeight else contentHeight
        return CaptureCrop(
            srcInView = ViewportRect(left, top, srcWidth, srcHeight),
            outputWidth = max(1, outWidth),
            outputHeight = max(1, outHeight),
        )
    }

    companion object {
        fun layout(
            contentWidth: Int,
            contentHeight: Int,
            viewWidth: Int,
            viewHeight: Int,
            mode: AutomationScalingMode,
        ): ViewportLayout? {
            if (contentWidth <= 0 || contentHeight <= 0 || viewWidth <= 0 || viewHeight <= 0) return null
            val sx = viewWidth.toDouble() / contentWidth.toDouble()
            val sy = viewHeight.toDouble() / contentHeight.toDouble()
            val fit = min(sx, sy)
            val (scaleX, scaleY) = when (mode) {
                AutomationScalingMode.FIT -> fit to fit
                AutomationScalingMode.INTEGER -> {
                    val s = if (fit < 1.0) fit else floor(fit)
                    s to s
                }
                AutomationScalingMode.STRETCH -> sx to sy
                AutomationScalingMode.FILL -> {
                    val s = max(sx, sy)
                    s to s
                }
            }
            val dstWidth = max(1, (contentWidth.toDouble() * scaleX).roundToInt())
            val dstHeight = max(1, (contentHeight.toDouble() * scaleY).roundToInt())
            val dstX = Math.floorDiv(viewWidth.toLong() - dstWidth.toLong(), 2L).toInt()
            val dstY = Math.floorDiv(viewHeight.toLong() - dstHeight.toLong(), 2L).toInt()
            return ViewportLayout(
                contentWidth = contentWidth,
                contentHeight = contentHeight,
                viewWidth = viewWidth,
                viewHeight = viewHeight,
                dst = ViewportRect(dstX, dstY, dstWidth, dstHeight),
                scaleX = scaleX,
                scaleY = scaleY,
            )
        }
    }
}
