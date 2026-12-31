package io.umeshu.flutter

import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import io.flutter.embedding.engine.plugins.FlutterPlugin
import io.flutter.embedding.engine.plugins.activity.ActivityAware
import io.flutter.embedding.engine.plugins.activity.ActivityPluginBinding
import io.flutter.plugin.common.PluginRegistry
import io.umeshu.runtime.GameFacts
import io.umeshu.runtime.GameSettings
import io.umeshu.runtime.GameState
import io.umeshu.runtime.LaunchOverrides
import io.umeshu.runtime.LaunchPlan
import io.umeshu.runtime.LiveSettingsPatch
import io.umeshu.runtime.RuntimeComponentKind
import io.umeshu.runtime.ScalingMode
import io.umeshu.runtime.SurfaceSnapshot
import io.umeshu.runtime.UmeshuRuntimeConfig
import io.umeshu.runtime.ui.UmeshuLaunchRequest
import io.umeshu.runtime.ui.UmeshuSessionListener
import io.umeshu.runtime.ui.UmeshuSessionResult
import io.umeshu.runtime.ui.UmeshuSessions
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject
import java.io.File
import java.io.FileNotFoundException
import java.nio.file.NoSuchFileException
import java.util.UUID
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.zip.ZipException
import kotlin.coroutines.Continuation
import kotlin.coroutines.resumeWithException
import kotlin.coroutines.suspendCoroutine

private fun flutterError(error: Throwable): FlutterError {
    val code = when (error) {
        is IllegalArgumentException, is JSONException, is ZipException -> "invalid_argument"
        is FileNotFoundException, is NoSuchFileException -> "not_found"
        is UnsupportedOperationException, is LinkageError -> "unsupported"
        is IllegalStateException ->
            if (error.message.orEmpty().contains("Session is not active")) "session_not_active" else "internal_error"
        else -> "internal_error"
    }
    return FlutterError(code, error.message ?: error.javaClass.simpleName)
}

private inline fun <T> withFlutterErrors(action: () -> T): T = try {
    action()
} catch (e: Exception) {
    throw flutterError(e)
} catch (e: LinkageError) {
    throw flutterError(e)
}

private fun JSONObject.optionalString(key: String): String? =
    if (isNull(key)) null else getString(key)

private fun component(id: String): RuntimeComponentKind = when (val kind = RuntimeComponentKind.fromId(id)) {
    null -> throw UnsupportedOperationException("Unknown component: $id")
    RuntimeComponentKind.WINE_UNIX, RuntimeComponentKind.VK_LOADER ->
        throw UnsupportedOperationException("$id is packaged with the APK")
    else -> kind
}

private fun existingFile(path: String): File {
    require(path.isNotBlank()) { "Missing file path" }
    return File(path).also { if (!it.exists()) throw FileNotFoundException(path) }
}

class UmeshuPlugin : FlutterPlugin, ActivityAware, PluginRegistry.ActivityResultListener,
    UmeshuHostApi {

    companion object {
        private const val LAUNCH_REQUEST = 0x554D
        private var configured = false

        fun runtimeRoot(context: Context): File {
            val info = context.packageManager.getApplicationInfo(context.packageName, PackageManager.GET_META_DATA)
            val name = info.metaData?.getString("io.umeshu.flutter.RUNTIME_ROOT")?.takeIf { it.isNotBlank() }
            return File(context.filesDir, name ?: "umeshu")
        }

        @Synchronized
        private fun configure() {
            if (configured) return
            try {
                UmeshuSessions.configure { UmeshuRuntimeConfig.forRoot(it, runtimeRoot(it)) }
            } catch (_: IllegalStateException) {
                // The host has already initialized the process runtime.
            }
            configured = true
        }
    }

    private lateinit var context: Context
    private val runtime get() = UmeshuSessions.runtime(context)
    private val main = Handler(Looper.getMainLooper())
    private lateinit var executor: ExecutorService
    private lateinit var eventScope: CoroutineScope
    private lateinit var events: UmeshuEventsApi
    private var activityBinding: ActivityPluginBinding? = null
    private var pendingLaunch: Continuation<String>? = null

    override fun onAttachedToEngine(binding: FlutterPlugin.FlutterPluginBinding) {
        context = binding.applicationContext
        configure()
        executor = Executors.newSingleThreadExecutor()
        eventScope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
        events = UmeshuEventsApi(binding.binaryMessenger)
        UmeshuHostApi.setUp(binding.binaryMessenger, this)
        UmeshuSessions.addListener(sessionListener)
    }

    override fun onDetachedFromEngine(binding: FlutterPlugin.FlutterPluginBinding) {
        UmeshuSessions.removeListener(sessionListener)
        eventScope.cancel()
        UmeshuHostApi.setUp(binding.binaryMessenger, null)
        onDetachedFromActivity()
        executor.shutdown()
    }

    override fun onAttachedToActivity(binding: ActivityPluginBinding) {
        activityBinding = binding
        binding.addActivityResultListener(this)
    }

    override fun onDetachedFromActivityForConfigChanges() {
        activityBinding?.removeActivityResultListener(this)
        activityBinding = null
    }

    override fun onReattachedToActivityForConfigChanges(binding: ActivityPluginBinding) =
        onAttachedToActivity(binding)

    override fun onDetachedFromActivity() {
        onDetachedFromActivityForConfigChanges()
        val pending = pendingLaunch
        pendingLaunch = null
        pending?.resumeWithException(FlutterError("unsupported", "Host activity detached"))
    }

    private suspend fun <T> background(work: () -> T): T = suspendCoroutine { reply ->
        executor.execute {
            val result = runCatching { withFlutterErrors(work) }
            main.post { reply.resumeWith(result) }
        }
    }

    override suspend fun isSupported() =
        Build.SUPPORTED_ABIS.contains("arm64-v8a") && Build.VERSION.SDK_INT >= 33

    override suspend fun backendInfo() = background { runtime.backendInfo().toJson().toString() }
    override suspend fun deviceCaps() = background { runtime.deviceCaps().toJson().toString() }
    override suspend fun settingsSchema() = background { runtime.settingsSchema().getOrThrow().toJson().toString() }

    override suspend fun detect(gameDir: String) = background {
        runtime.detect(existingFile(gameDir)).getOrThrow().toJson().toString()
    }

    override suspend fun plan(factsJson: String, settingsJson: String?, overridesJson: String?) = background {
        val facts = GameFacts.fromJson(factsJson)
        val settings = settingsJson?.takeUnless(String::isBlank)?.let(GameSettings::fromJson) ?: GameSettings()
        val plan = runtime.plan(facts, settings).getOrThrow()
        val effective = if (overridesJson.isNullOrBlank()) plan
            else runtime.applyOverrides(plan, LaunchOverrides.fromJson(overridesJson)).getOrThrow()
        effective.toJson().toString()
    }

    override suspend fun validatePlan(planJson: String) = background {
        runtime.validatePlan(LaunchPlan.fromJson(planJson)).getOrThrow()
    }

    private fun source(path: String) = existingFile(path).also {
        require(it.isFile) { "Expected a component file: $path" }
    }

    override suspend fun installComponentFile(kind: String, path: String, sha256: String?, version: String?) =
        background {
            runtime.components.installFile(component(kind), source(path), sha256?.takeUnless(String::isBlank),
                version?.takeUnless(String::isBlank)).getOrThrow().toJson().toString()
        }

    override suspend fun installComponentZip(kind: String, path: String, sha256: String?, version: String?) =
        background {
            runtime.components.installZipArchive(component(kind), source(path), sha256?.takeUnless(String::isBlank),
                version?.takeUnless(String::isBlank)).getOrThrow().toJson().toString()
        }

    override suspend fun removeComponent(kind: String) = background {
        runtime.components.removeComponent(component(kind)).getOrThrow()
    }

    override suspend fun listPrefixes() = background {
        JSONArray(runtime.prefixes.listPrefixes().map { it.toJson() }).toString()
    }

    private fun checkedPrefix(id: String): String {
        require(id.isNotBlank() && runtime.prefixes.prefixDir(id).name == id) { "Invalid prefix ID: $id" }
        return id
    }

    override suspend fun deletePrefix(prefixId: String) = background {
        runtime.prefixes.deletePrefix(checkedPrefix(prefixId)).getOrThrow()
    }

    override suspend fun resetPrefix(prefixId: String) = background {
        runtime.prefixes.resetPrefix(checkedPrefix(prefixId)).getOrThrow()
    }

    override suspend fun launch(requestJson: String): String {
        val activity = activityBinding?.activity ?: throw FlutterError("unsupported", "No attached activity")
        if (pendingLaunch != null) throw FlutterError("invalid_argument", "A launch is already pending")
        val intent = withFlutterErrors {
            val json = JSONObject(requestJson)
            UmeshuLaunchRequest(
                title = json.getString("title"),
                gameDir = json.getString("game_dir"),
                sessionId = json.optionalString("session_id") ?: UUID.randomUUID().toString(),
                planJson = json.optionalString("plan_json"),
                settingsJson = json.optionalString("settings_json"),
                overridesJson = json.optionalString("overrides_json"),
                showOverlay = json.optBoolean("show_overlay", false),
            ).toIntent(activity)
        }
        return suspendCoroutine { reply ->
            pendingLaunch = reply
            try {
                withFlutterErrors { activity.startActivityForResult(intent, LAUNCH_REQUEST) }
            } catch (e: FlutterError) {
                pendingLaunch = null
                reply.resumeWithException(e)
            }
        }
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?): Boolean {
        if (requestCode != LAUNCH_REQUEST) return false
        val reply = pendingLaunch ?: return false
        pendingLaunch = null
        reply.resumeWith(runCatching {
            withFlutterErrors {
                checkNotNull(UmeshuSessionResult.fromIntent(data)) { "Missing game activity result" }
                    .toJson().toString()
            }
        })
        return true
    }

    override suspend fun updateLiveSettings(sessionId: String, patchJson: String) = withFlutterErrors {
        val json = JSONObject(patchJson)
        json.optionalString("scaling")?.let { value ->
            require(ScalingMode.entries.any { it.wire == value }) { "Unknown scaling mode: $value" }
        }
        UmeshuSessions.updateLiveSettings(sessionId, LiveSettingsPatch.fromJson(json))
    }

    override suspend fun stop(sessionId: String) = withFlutterErrors { UmeshuSessions.stopSession(sessionId) }

    private fun emit(type: String, sessionId: String, payload: JSONObject) {
        val json = payload.put("type", type).put("session_id", sessionId).toString()
        eventScope.launch {
            try {
                events.onEvent(json)
            } catch (_: FlutterError) {
                // Dart may not have subscribed to session events yet.
            }
        }
    }

    private val sessionListener = object : UmeshuSessionListener {
        override fun onLifecycle(sessionId: String, state: GameState) {
            val payload = JSONObject()
            val name = when (state) {
                GameState.Idle -> "idle"
                is GameState.Preparing -> {
                    payload.put("message", state.message)
                    "preparing"
                }
                is GameState.Running -> {
                    payload.put("wine_pid", state.winePid)
                    "running"
                }
                is GameState.Exited -> {
                    payload.put("message", state.summary)
                    "exited"
                }
                is GameState.Failed -> {
                    payload.put("message", state.error)
                    "failed"
                }
            }
            state.diagnostics?.let { payload.put("diagnostics", it.toJson()) }
            emit("lifecycle", sessionId, payload.put("state", name))
        }

        override fun onFrame(sessionId: String, snapshot: SurfaceSnapshot) {
            emit("frame", sessionId, JSONObject().put("frame", snapshot.frame)
                .put("width", snapshot.width).put("height", snapshot.height)
                .put("content_width", snapshot.contentWidth).put("content_height", snapshot.contentHeight)
                .put("scaling", snapshot.scalingMode.wire))
        }

        override fun onExit(sessionId: String, result: UmeshuSessionResult) {
            emit("exit", sessionId, JSONObject().put("result", result.toJson()))
        }
    }
}
