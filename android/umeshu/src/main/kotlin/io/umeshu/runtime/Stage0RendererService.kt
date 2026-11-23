package io.umeshu.runtime

import android.app.Service
import android.content.Intent
import android.os.Build
import android.os.IBinder
import android.view.Surface

class Stage0RendererService : Service() {
    private var endpoint: IBinder? = null
    private val binder = object : ISurfaceDelivery.Stub() {
        override fun getRendererPid() = Stage0RendererNative.nativeGetPid()

        @Synchronized override fun startSession(socketPath: String, turnipPath: String?): Boolean {
            shutdown()
            if (!Stage0RendererNative.nativeStartControlLoop(socketPath, turnipPath)) return false
            if (Build.VERSION.SDK_INT >= 34) {
                endpoint = Stage0RendererNative.nativeCreateAIBinderEndpoint(socketPath, turnipPath)
            }
            return true
        }

        @Synchronized override fun getNativeWindowBinder(): IBinder? = endpoint

        @Synchronized override fun deliverJavaSurface(surface: Surface, generation: Int, width: Int, height: Int, producer: Int, flags: Int): Int =
            try {
                Stage0RendererNative.nativeDeliverJavaSurface(surface, generation, width, height, producer, flags)
            } finally {
                surface.release() // This process owns the copy unmarshalled by AIDL.
            }

        @Synchronized override fun releaseSurface(generation: Int, reason: Int) =
            Stage0RendererNative.nativeReleaseSurface(generation, reason)

        @Synchronized override fun shutdown() {
            Stage0RendererNative.nativeShutdown()
            endpoint = null
        }
    }

    override fun onBind(intent: Intent): IBinder = binder
    override fun onDestroy() {
        binder.shutdown()
        super.onDestroy()
    }
}
