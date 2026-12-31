package dev.mygo

import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import io.umeshu.runtime.GameFacts
import io.umeshu.runtime.GameSettings
import io.umeshu.runtime.GameState
import io.umeshu.runtime.LaunchOverrides
import io.umeshu.runtime.LaunchPlan
import io.umeshu.runtime.LiveSettingsPatch
import io.umeshu.runtime.RuntimeComponentKind
import io.umeshu.runtime.ScalingMode
import io.umeshu.runtime.SurfaceSnapshot
import io.umeshu.runtime.UmeshuRuntime
import io.umeshu.runtime.UmeshuRuntimeConfig
import io.umeshu.runtime.ui.UmeshuLaunchRequest
import io.umeshu.runtime.ui.UmeshuSessionListener
import io.umeshu.runtime.ui.UmeshuSessionResult
import io.umeshu.runtime.ui.UmeshuSessions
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

class UmeshuPlugin : MyGoPlugin {
    companion object {
        private const val PLUGIN_ID = "umeshu"
        private var configured = false

        private fun runtimeRoot(context: Context): File {
            val info = context.packageManager.getApplicationInfo(
                context.packageName,
                PackageManager.GET_META_DATA,
            )
            val name = info.metaData?.getString("io.umeshu.mygo.RUNTIME_ROOT")?.takeIf { it.isNotBlank() }
            return File(context.filesDir, name ?: "umeshu")
        }

        @Synchronized
        private fun configure() {
            if (configured) return
            try {
                UmeshuSessions.configure { UmeshuRuntimeConfig.forRoot(it, runtimeRoot(it)) }
            } catch (_: IllegalStateException) {
                // Host already configured the process runtime.
            }
            configured = true
        }
    }

    private val executor: ExecutorService = Executors.newSingleThreadExecutor()

    @Volatile
    private var launchPending = false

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
            emit(
                "frame",
                sessionId,
                JSONObject()
                    .put("frame", snapshot.frame)
                    .put("width", snapshot.width)
                    .put("height", snapshot.height)
                    .put("content_width", snapshot.contentWidth)
                    .put("content_height", snapshot.contentHeight)
                    .put("scaling", snapshot.scalingMode.wire),
            )
        }

        override fun onExit(sessionId: String, result: UmeshuSessionResult) {
            emit("exit", sessionId, JSONObject().put("result", result.toJson()))
        }
    }

    init {
        UmeshuSessions.addListener(sessionListener)
    }

    private fun emit(type: String, sessionId: String, payload: JSONObject) {
        PluginHost.emit(PLUGIN_ID, "event", payload.put("type", type).put("session_id", sessionId))
    }

    private fun runtime(): UmeshuRuntime {
        configure()
        return UmeshuSessions.runtime(PluginHost.context)
    }

    private fun failure(error: Throwable): PluginFailure {
        val code = when (error) {
            is IllegalArgumentException, is JSONException, is ZipException -> "invalid_argument"
            is FileNotFoundException, is NoSuchFileException -> "not_found"
            is UnsupportedOperationException, is LinkageError -> "unsupported"
            is IllegalStateException ->
                if (error.message.orEmpty().contains("Session is not active")) "session_not_active" else "internal_error"
            else -> "internal_error"
        }
        return PluginFailure(code, error.message ?: error.javaClass.simpleName)
    }

    private fun background(reply: PluginReply, work: () -> JSONObject?) {
        executor.execute {
            try {
                reply.success(work())
            } catch (e: Exception) {
                reply.failure(failure(e))
            } catch (e: LinkageError) {
                reply.failure(failure(e))
            }
        }
    }

    private fun JSONObject.optionalString(key: String): String? =
        if (!has(key) || isNull(key)) null else optString(key).takeIf { it.isNotBlank() }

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

    private fun sourceFile(path: String): File = existingFile(path).also {
        require(it.isFile) { "Expected a component file: $path" }
    }

    private fun checkedPrefix(rt: UmeshuRuntime, id: String): String {
        require(id.isNotBlank() && rt.prefixes.prefixDir(id).name == id) { "Invalid prefix ID: $id" }
        return id
    }

    override fun call(method: String, args: JSONObject, reply: PluginReply) {
        when (method) {
            "isSupported" -> {
                val supported = Build.SUPPORTED_ABIS.contains("arm64-v8a") && Build.VERSION.SDK_INT >= 33
                reply.success(JSONObject().put("supported", supported))
            }
            "backendInfo" -> background(reply) { runtime().backendInfo().toJson() }
            "deviceCaps" -> background(reply) { runtime().deviceCaps().toJson() }
            "settingsSchema" -> background(reply) { runtime().settingsSchema().getOrThrow().toJson() }
            "detect" -> background(reply) {
                runtime().detect(existingFile(args.optString("game_dir"))).getOrThrow().toJson()
            }
            "plan" -> background(reply) {
                val rt = runtime()
                val facts = GameFacts.fromJson(args.getString("facts_json"))
                val settings = args.optionalString("settings_json")?.let(GameSettings::fromJson) ?: GameSettings()
                val plan = rt.plan(facts, settings).getOrThrow()
                val overrides = args.optionalString("overrides_json")
                val effective = if (overrides == null) {
                    plan
                } else {
                    rt.applyOverrides(plan, LaunchOverrides.fromJson(overrides)).getOrThrow()
                }
                effective.toJson()
            }
            "validatePlan" -> background(reply) {
                runtime().validatePlan(LaunchPlan.fromJson(args.getString("plan_json"))).getOrThrow()
                null
            }
            "installComponentFile" -> background(reply) {
                runtime().components.installFile(
                    component(args.getString("kind")),
                    sourceFile(args.getString("path")),
                    args.optionalString("sha256"),
                    args.optionalString("version"),
                ).getOrThrow().toJson()
            }
            "installComponentZip" -> background(reply) {
                runtime().components.installZipArchive(
                    component(args.getString("kind")),
                    sourceFile(args.getString("path")),
                    args.optionalString("sha256"),
                    args.optionalString("version"),
                ).getOrThrow().toJson()
            }
            "removeComponent" -> background(reply) {
                runtime().components.removeComponent(component(args.getString("kind"))).getOrThrow()
                null
            }
            "listPrefixes" -> background(reply) {
                val arr = JSONArray(runtime().prefixes.listPrefixes().map { it.toJson() })
                JSONObject().put("prefixes", arr)
            }
            "deletePrefix" -> background(reply) {
                val rt = runtime()
                rt.prefixes.deletePrefix(checkedPrefix(rt, args.getString("prefix_id"))).getOrThrow()
                null
            }
            "resetPrefix" -> background(reply) {
                val rt = runtime()
                rt.prefixes.resetPrefix(checkedPrefix(rt, args.getString("prefix_id"))).getOrThrow()
                null
            }
            "launch" -> launch(args, reply)
            "updateLiveSettings" -> {
                try {
                    val sessionId = args.getString("session_id")
                    val patchJson = JSONObject(args.getString("patch_json"))
                    patchJson.optionalString("scaling")?.let { value ->
                        require(ScalingMode.entries.any { it.wire == value }) { "Unknown scaling mode: $value" }
                    }
                    UmeshuSessions.updateLiveSettings(sessionId, LiveSettingsPatch.fromJson(patchJson))
                    reply.success(null)
                } catch (e: Exception) {
                    reply.failure(failure(e))
                }
            }
            "stop" -> {
                try {
                    UmeshuSessions.stopSession(args.getString("session_id"))
                    reply.success(null)
                } catch (e: Exception) {
                    reply.failure(failure(e))
                }
            }
            else -> reply.failure(PluginFailure("NoMethod", method))
        }
    }

    private fun launch(args: JSONObject, reply: PluginReply) {
        if (launchPending) {
            reply.failure(PluginFailure("invalid_argument", "A launch is already pending"))
            return
        }
        val activity = PluginHost.activity
        if (activity == null) {
            reply.failure(PluginFailure("unsupported", "No attached activity"))
            return
        }
        configure()
        val intent = try {
            UmeshuLaunchRequest(
                title = args.getString("title"),
                gameDir = args.getString("game_dir"),
                sessionId = args.optionalString("session_id") ?: UUID.randomUUID().toString(),
                planJson = args.optionalString("plan_json"),
                settingsJson = args.optionalString("settings_json"),
                overridesJson = args.optionalString("overrides_json"),
                showOverlay = args.optBoolean("show_overlay", false),
            ).toIntent(activity)
        } catch (e: Exception) {
            reply.failure(failure(e))
            return
        }

        launchPending = true
        try {
            PluginHost.startForResult(intent) { _, data ->
                launchPending = false
                try {
                    val result = checkNotNull(UmeshuSessionResult.fromIntent(data)) {
                        "Missing game activity result"
                    }
                    reply.success(result.toJson())
                } catch (e: Exception) {
                    reply.failure(failure(e))
                }
            }
        } catch (e: Exception) {
            launchPending = false
            reply.failure(failure(e))
        }
    }
}
