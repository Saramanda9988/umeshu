package io.umeshu.runtime.ui

import android.content.Context
import android.content.Intent
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import io.umeshu.runtime.DefaultUmeshuRuntime
import io.umeshu.runtime.DiagnosticSource
import io.umeshu.runtime.GameHandle
import io.umeshu.runtime.GameState
import io.umeshu.runtime.LiveSettingsPatch
import io.umeshu.runtime.SessionDiagnostics
import io.umeshu.runtime.SurfaceSnapshot
import io.umeshu.runtime.UmeshuRuntime
import io.umeshu.runtime.UmeshuRuntimeConfig
import io.umeshu.runtime.plugin.UmeshuPluginContract as Contract
import org.json.JSONObject
import java.io.File
import java.util.concurrent.CopyOnWriteArrayList

/** Events are delivered on the main thread, with at most two frame updates per second per session. */
interface UmeshuSessionListener {
    fun onLifecycle(sessionId: String, state: GameState) {}
    fun onFrame(sessionId: String, snapshot: SurfaceSnapshot) {}
    fun onExit(sessionId: String, result: UmeshuSessionResult) {}
}

data class UmeshuSessionInfo(val sessionId: String, val title: String, val gameDir: String, val state: GameState) {
    fun toJson(): JSONObject = JSONObject().put("session_id", sessionId).put("title", title)
        .put("game_dir", gameDir).put("state", state.toJson())
}

data class UmeshuSessionResult(
    val sessionId: String,
    val title: String,
    val exitCode: Int?,
    val abnormal: Boolean,
    val logDir: String?,
    val summary: String,
    val diagnostics: SessionDiagnostics? = null,
) {
    fun toJson(): JSONObject = JSONObject().put("session_id", sessionId).put("title", title)
        .put("exit_code", exitCode ?: JSONObject.NULL).put("abnormal", abnormal)
        .put("log_dir", logDir ?: JSONObject.NULL).put("summary", summary)
        .apply { diagnostics?.let { put("diagnostics", it.toJson()) } }

    internal fun toIntent(): Intent = Intent().apply {
        putExtra(Contract.EXTRA_SESSION_ID, sessionId)
        putExtra(Contract.EXTRA_TITLE, title)
        putExtra(Contract.EXTRA_RESULT_EXIT_CODE, exitCode ?: -1)
        putExtra(Contract.EXTRA_RESULT_ABNORMAL, abnormal)
        putExtra(Contract.EXTRA_RESULT_LOG_DIR, logDir)
        putExtra(Contract.EXTRA_RESULT_SUMMARY, summary)
        diagnostics?.let { putExtra(Contract.EXTRA_RESULT_DIAGNOSTICS, it.toJson().toString()) }
    }

    companion object {
        fun fromIntent(data: Intent?): UmeshuSessionResult? {
            val id = data?.getStringExtra(Contract.EXTRA_SESSION_ID)?.takeUnless(String::isBlank) ?: return null
            return UmeshuSessionResult(
                sessionId = id,
                title = data.getStringExtra(Contract.EXTRA_TITLE).orEmpty(),
                exitCode = data.getIntExtra(Contract.EXTRA_RESULT_EXIT_CODE, -1).takeUnless { it == -1 },
                abnormal = data.getBooleanExtra(Contract.EXTRA_RESULT_ABNORMAL, false),
                logDir = data.getStringExtra(Contract.EXTRA_RESULT_LOG_DIR),
                summary = data.getStringExtra(Contract.EXTRA_RESULT_SUMMARY) ?: return null,
                diagnostics = data.getStringExtra(Contract.EXTRA_RESULT_DIAGNOSTICS)?.let {
                    runCatching { SessionDiagnostics.fromJson(JSONObject(it)) }.getOrNull()
                },
            )
        }
    }
}

object UmeshuSessions {
    private val main = Handler(Looper.getMainLooper())
    private val listeners = CopyOnWriteArrayList<UmeshuSessionListener>()
    private var configFactory: (Context) -> UmeshuRuntimeConfig = UmeshuRuntimeConfig.Companion::default
    private var runtimeInstance: UmeshuRuntime? = null

    @Synchronized
    fun configure(factory: (Context) -> UmeshuRuntimeConfig) {
        check(runtimeInstance == null) { "Runtime has already been created" }
        configFactory = factory
    }

    @Synchronized
    fun runtime(context: Context): UmeshuRuntime {
        val app = context.applicationContext
        return runtimeInstance ?: DefaultUmeshuRuntime(app, configFactory(app)).also { runtimeInstance = it }
    }

    fun addListener(listener: UmeshuSessionListener) { listeners.addIfAbsent(listener) }
    fun removeListener(listener: UmeshuSessionListener) { listeners.remove(listener) }

    // The Activity owns session transitions on the main thread. Binder callers capture a
    // particular session so a concurrent replacement never redirects their control request.
    internal class Session(val id: String, val title: String, val gameDir: File, val cancelPlanning: (Session) -> Unit) {
        @Volatile var handle: GameHandle? = null
        @Volatile var state: GameState = GameState.Preparing("Resolving launch plan")
        var finished = false
        var lastFrameMs = -500L

        fun stop() {
            if (!finished) handle?.stop() ?: cancelPlanning(this)
        }
    }

    @Volatile private var active: Session? = null

    fun activeSession(): UmeshuSessionInfo? = active?.let { UmeshuSessionInfo(it.id, it.title, it.gameDir.path, it.state) }

    /** Poll by ID to avoid mixing evidence across consecutive launches. */
    fun activeDiagnostics(sessionId: String): SessionDiagnostics? {
        val current = active?.takeIf { it.id == sessionId } ?: return null
        return current.state.diagnostics ?: (current.handle as? DiagnosticSource)?.diagnosticSnapshot()
    }

    private fun session(id: String?): Session {
        val current = active
        check(current != null && (id.isNullOrBlank() || id == current.id)) { "Session is not active" }
        return current
    }

    fun updateLiveSettings(sessionId: String?, patch: LiveSettingsPatch) {
        val handle = checkNotNull(session(sessionId).handle) { "Session is still preparing" }
        handle.updateLiveSettings(patch).getOrThrow()
    }

    fun stopSession(sessionId: String?) {
        val target = session(sessionId)
        main.post { target.stop() }
    }

    internal fun begin(session: Session) {
        val previous = active
        active = session
        previous?.stop()
        lifecycle(session, session.state)
    }

    private fun onMain(action: () -> Unit) {
        if (Looper.myLooper() == Looper.getMainLooper()) action() else main.post(action)
    }

    internal fun lifecycle(session: Session, state: GameState) = onMain {
        if (session.finished) return@onMain
        session.state = state
        listeners.forEach { it.onLifecycle(session.id, state) }
    }

    internal fun frame(session: Session, snapshot: SurfaceSnapshot) = onMain {
        val now = SystemClock.elapsedRealtime()
        if (active !== session || now - session.lastFrameMs < 500L) return@onMain
        session.lastFrameMs = now
        listeners.forEach { it.onFrame(session.id, snapshot) }
    }

    internal fun exit(session: Session, result: UmeshuSessionResult) = onMain {
        if (session.finished) return@onMain
        session.finished = true
        if (active === session) active = null
        listeners.forEach { it.onExit(session.id, result) }
    }
}
