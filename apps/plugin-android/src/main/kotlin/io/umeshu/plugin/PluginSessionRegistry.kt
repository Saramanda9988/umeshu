package io.umeshu.plugin

import android.content.Context
import android.os.RemoteCallbackList
import android.os.RemoteException
import io.umeshu.runtime.GameState
import io.umeshu.runtime.LiveSettingsPatch
import io.umeshu.runtime.SurfaceSnapshot
import io.umeshu.runtime.plugin.IUmeshuBackendCallback
import io.umeshu.runtime.ui.UmeshuSessionListener
import io.umeshu.runtime.ui.UmeshuSessionResult
import io.umeshu.runtime.ui.UmeshuSessions
import org.json.JSONObject

internal object PluginSessionRegistry : UmeshuSessionListener {
    private val callbacks = RemoteCallbackList<IUmeshuBackendCallback>()

    init {
        UmeshuSessions.addListener(this)
    }

    fun runtime(context: Context) = UmeshuSessions.runtime(context)
    fun activeSessionJson(): JSONObject? = UmeshuSessions.activeSession()?.let { session ->
        session.toJson().apply {
            UmeshuSessions.activeDiagnostics(session.sessionId)?.let { put("diagnostics", it.toJson()) }
        }
    }
    fun updateLiveSettings(id: String?, patch: LiveSettingsPatch) = UmeshuSessions.updateLiveSettings(id, patch)
    fun stopSession(id: String?) = UmeshuSessions.stopSession(id)

    fun register(callback: IUmeshuBackendCallback) { callbacks.register(callback) }
    fun unregister(callback: IUmeshuBackendCallback) { callbacks.unregister(callback) }

    // Only main-thread hooks broadcast, so RemoteCallbackList never has overlapping broadcasts.
    private inline fun broadcast(send: (IUmeshuBackendCallback) -> Unit) {
        val count = callbacks.beginBroadcast()
        try {
            for (index in 0 until count) {
                try {
                    send(callbacks.getBroadcastItem(index))
                } catch (_: RemoteException) {
                    // A manager may disconnect between beginBroadcast and delivery.
                }
            }
        } finally {
            callbacks.finishBroadcast()
        }
    }

    override fun onLifecycle(sessionId: String, state: GameState) {
        val json = state.toJson().toString()
        broadcast { it.onLifecycleEvent(sessionId, json) }
    }

    override fun onFrame(sessionId: String, snapshot: SurfaceSnapshot) {
        val json = JSONObject().put("frame", snapshot.frame).put("generation", snapshot.generation)
            .put("width", snapshot.width).put("height", snapshot.height)
            .put("content_width", snapshot.contentWidth).put("content_height", snapshot.contentHeight)
            .put("scaling", snapshot.scalingMode.wire).toString()
        broadcast { it.onFrameStats(sessionId, json) }
    }

    override fun onExit(sessionId: String, result: UmeshuSessionResult) {
        val json = result.toJson().toString()
        broadcast { it.onExit(sessionId, json) }
    }
}
