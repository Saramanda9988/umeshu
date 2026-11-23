package io.umeshu.runtime

import android.os.IBinder
import android.view.Surface

object Stage0RendererNative {
    init { System.loadLibrary("umeshu_stage0_renderer") }

    external fun nativeGetPid(): Int
    external fun nativeCreateAIBinderEndpoint(socketPath: String, turnipPath: String?): IBinder?
    external fun nativeStartControlLoop(socketPath: String, turnipPath: String?): Boolean
    external fun nativeDeliverJavaSurface(surface: Surface, generation: Int, width: Int, height: Int, producer: Int, flags: Int): Int
    external fun nativeReleaseSurface(generation: Int, reason: Int): Int
    external fun nativeShutdown()
}
