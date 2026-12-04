package io.umeshu.plugin

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.os.RemoteCallbackList
import android.os.RemoteException
import android.os.SystemClock
import io.umeshu.runtime.DefaultUmeshuRuntime
import io.umeshu.runtime.GameHandle
import io.umeshu.runtime.GameState
import io.umeshu.runtime.LiveSettingsPatch
import io.umeshu.runtime.SurfaceSnapshot
import io.umeshu.runtime.UmeshuRuntime
import io.umeshu.runtime.plugin.IUmeshuBackendCallback
import org.json.JSONObject
import java.io.File

internal object PluginSessionRegistry {
    private var runtimeInstance: UmeshuRuntime? = null
    private val callbacks = RemoteCallbackList<IUmeshuBackendCallback>()
    private val main = Handler(Looper.getMainLooper())

    @Synchronized
    fun runtime(context: Context): UmeshuRuntime = runtimeInstance
        ?: DefaultUmeshuRuntime(context.applicationContext).also { runtimeInstance = it }

    // The Activity and runtime observation hooks mutate sessions on the main thread.
    // Binder readers capture one session, even if a new intent replaces it during a call.
    class Session(val id: String, val title: String, val gameDir: File, val cancelPlanning: (Session) -> Unit) {
        @Volatile var handle: GameHandle? = null
        @Volatile var state: GameState = GameState.Preparing("Resolving launch plan")
        var finished = false
        var lastFrameMs = -500L

        fun stop() {
            if (!finished) handle?.stop() ?: cancelPlanning(this)
        }
    }

    @Volatile private var active: Session? = null

    fun begin(session: Session) {
        val previous = active
        active = session
        previous?.stop()
        lifecycle(session, session.state)
    }

    fun activeSessionJson(): JSONObject? = active?.let {
        JSONObject().put("session_id", it.id).put("title", it.title)
            .put("game_dir", it.gameDir.path).put("state", it.state.toJson())
    }

    private fun session(id: String?): Session {
        val current = active
        check(current != null && (id.isNullOrBlank() || id == current.id)) { "Session is not active" }
        return current
    }

    fun updateLiveSettings(id: String?, patch: LiveSettingsPatch) {
        val handle = checkNotNull(session(id).handle) { "Session is still preparing" }
        handle.updateLiveSettings(patch).getOrThrow()
    }

    fun stopSession(id: String?) {
        val target = session(id)
        main.post { target.stop() }
    }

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

    fun lifecycle(session: Session, state: GameState) {
        session.state = state
        val json = state.toJson().toString()
        broadcast { it.onLifecycleEvent(session.id, json) }
    }

    fun frame(session: Session, snapshot: SurfaceSnapshot) {
        val now = SystemClock.elapsedRealtime()
        if (active !== session || now - session.lastFrameMs < 500L) return
        session.lastFrameMs = now
        val json = JSONObject().put("frame", snapshot.frame).put("generation", snapshot.generation)
            .put("width", snapshot.width).put("height", snapshot.height)
            .put("content_width", snapshot.contentWidth).put("content_height", snapshot.contentHeight)
            .put("scaling", snapshot.scalingMode.wire).toString()
        broadcast { it.onFrameStats(session.id, json) }
    }

    fun exit(session: Session, exitCode: Int?, abnormal: Boolean, logDir: File?, summary: String) {
        session.finished = true
        if (active === session) active = null
        val json = JSONObject().put("title", session.title).put("exit_code", exitCode ?: JSONObject.NULL)
            .put("abnormal", abnormal).put("log_dir", logDir?.path ?: JSONObject.NULL)
            .put("summary", summary).toString()
        broadcast { it.onExit(session.id, json) }
    }
}
