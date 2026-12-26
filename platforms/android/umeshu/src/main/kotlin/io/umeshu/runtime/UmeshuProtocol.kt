package io.umeshu.runtime

object UmeshuProtocol {
    const val PROTOCOL_VERSION = 2
    const val BACKEND_GDI_SURFACE = 1
    const val BACKEND_VULKAN_SWAPCHAIN = 2
    const val DELIVERY_BINDER_APARCEL = 1
    const val DELIVERY_BINDER_JAVA_SURFACE = 2
    const val DELIVERY_SHARED_AHB_FALLBACK = 3
    const val RELEASE_DESTROYED = 1
    const val RELEASE_RECREATED = 2
    const val RELEASE_PRODUCER_SWITCH = 3
    const val RELEASE_BACKGROUND = 4
    const val RELEASE_SHUTDOWN = 5
    const val ACK_ATTACHED = 1
    const val ACK_RELEASED = 2
    const val ACK_FAILED = 3
    const val ACK_FRAME_PRESENTED = 4
    const val SURFACE_FLAG_USE_TURNIP = 1
    const val WINDOW_VISIBLE_PRIMARY = 1
    const val WINDOW_RESIZED = 2
    const val WINDOW_DESTROYED = 3
    const val WINDOW_VISIBLE_POPUP = 4
    const val WINDOW_FLAG_POPUP = 1
    const val WINDOW_FLAG_MODAL = 1 shl 1
    const val WINDOW_FLAG_DISABLED = 1 shl 2
    const val WINDOW_FLAG_SWAPCHAIN_INACTIVE = 1 shl 3
    const val MOUSE_LEFT = 1
    const val MOUSE_RIGHT = 2
    const val MOUSE_MIDDLE = 3
    const val INPUT_POINTER_MOVE = 1
    const val INPUT_MOUSE_DOWN = 2
    const val INPUT_MOUSE_UP = 3
    const val INPUT_MOUSE_WHEEL = 4
    const val INPUT_KEY_DOWN = 5
    const val INPUT_KEY_UP = 6
    const val INPUT_UNICODE_CHAR = 7
    const val LIFECYCLE_RESUME_FOREGROUND = 1
    const val LIFECYCLE_PREPARE_BACKGROUND = 2
    const val LIFECYCLE_REQUEST_SHUTDOWN = 3
}

enum class SurfaceBackend(val id: Int) {
    CPU(UmeshuProtocol.BACKEND_GDI_SURFACE), VULKAN(UmeshuProtocol.BACKEND_VULKAN_SWAPCHAIN)
}

enum class SurfaceDeliveryMode(val id: Int) {
    BinderAParcel(UmeshuProtocol.DELIVERY_BINDER_APARCEL),
    BinderJavaSurface(UmeshuProtocol.DELIVERY_BINDER_JAVA_SURFACE),
    SharedAhbFallback(UmeshuProtocol.DELIVERY_SHARED_AHB_FALLBACK)
}

data class SurfaceAck(
    val generation: Int,
    val state: Int,
    val producer: Int,
    val rendererPid: Int,
    val frameNumber: Long,
    val statusCode: Int
)

data class SurfaceSnapshot(
    val generation: Int = 0,
    val width: Int = 0,
    val height: Int = 0,
    val backend: SurfaceBackend = SurfaceBackend.CPU,
    val useTurnip: Boolean = false,
    val rendererPid: Int? = null,
    val deliveryMode: SurfaceDeliveryMode? = null,
    val deliveryReason: String? = null,
    val frame: Long = 0,
    val surfaceReady: Boolean = false,
    val contentWidth: Int = 0,
    val contentHeight: Int = 0,
    val peerCount: Int = 0,
    val scalingMode: ScalingMode = ScalingMode.FIT,
    val touchMode: TouchMode = TouchMode.DIRECT,
    val fastForwardMode: FastForwardMode = FastForwardMode.HOLD,
    val fastForwardActive: Boolean = false,
    val upscalerMode: UpscalerMode = UpscalerMode.OFF,
    val damageOverlay: Boolean = false,
    val frameDedupEnabled: Boolean = true,
    val deduplicatedFrames: Long = 0,
    val incrementalFrames: Long = 0,
    val fullFrames: Long = 0,
    val lastDirtyTiles: Int = 0,
    val lastTotalTiles: Int = 0,
    val presenterActive: Boolean = false,
)
