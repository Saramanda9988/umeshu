package io.umeshu.runtime

import android.os.IBinder
import android.view.Surface

object UmeshuHostBridge {
    init { System.loadLibrary("umeshu_android_jni") }

    external fun nativeProbeVulkan(turnipPath: String?): String
    external fun nativeCreateHostSession(socketPath: String, contentWidth: Int, contentHeight: Int): Long
    external fun nativeDestroyHostSession(handle: Long)
    external fun nativeAcceptRenderer(handle: Long, displayW: Int, displayH: Int, maxRefreshMhz: Int, timeoutMs: Int): Int
    external fun nativeSetViewSize(handle: Long, viewW: Int, viewH: Int, outRect: IntArray): Boolean
    external fun nativeMapTouch(handle: Long, viewX: Float, viewY: Float, outMapped: IntArray): Boolean
    external fun nativeSendSurfaceDelivered(handle: Long, generation: Int, width: Int, height: Int, producer: Int, deliveryMode: Int, flags: Int): Int
    external fun nativeSendSurfaceRelease(handle: Long, generation: Int, reason: Int): Int
    external fun nativeSendProducerSwitch(handle: Long, generation: Int, targetProducer: Int, flags: Int): Int
    external fun nativeSendInputEvent(handle: Long, kind: Int, contentX: Int, contentY: Int, code: Int, value: Int): Int
    external fun nativeSendLifecycleCmd(handle: Long, command: Int, epoch: Int): Int
    external fun nativePollSurfaceAck(handle: Long, timeoutMs: Int, outAck: LongArray): Int
    external fun nativeDeliverWindowViaAParcel(binder: IBinder, surface: Surface, generation: Int, width: Int, height: Int, producer: Int, flags: Int): Int
    external fun nativeGetPageSize(): Long
}
