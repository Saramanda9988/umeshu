package com.margelo.nitro.umeshu

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import androidx.annotation.Keep
import com.facebook.proguard.annotations.DoNotStrip
import com.facebook.react.bridge.BaseActivityEventListener
import com.facebook.react.bridge.ReactApplicationContext
import com.margelo.nitro.NitroModules
import com.margelo.nitro.core.Promise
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

private class UmeshuNativeException(val code: String, message: String) :
  RuntimeException("umeshu:$code:$message")

private fun nativeError(error: Throwable): UmeshuNativeException {
  if (error is UmeshuNativeException) return error
  val code = when (error) {
    is IllegalArgumentException, is JSONException, is ZipException -> "invalid_argument"
    is FileNotFoundException, is NoSuchFileException -> "not_found"
    is UnsupportedOperationException, is LinkageError -> "unsupported"
    is IllegalStateException ->
      if (error.message.orEmpty().contains("Session is not active")) "session_not_active" else "internal_error"
    else -> "internal_error"
  }
  return UmeshuNativeException(code, error.message ?: error.javaClass.simpleName)
}

private inline fun <T> withNativeErrors(action: () -> T): T = try {
  action()
} catch (e: Exception) {
  throw nativeError(e)
} catch (e: LinkageError) {
  throw nativeError(e)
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

@DoNotStrip
@Keep
class HybridUmeshuHost : HybridUmeshuHostSpec() {
  companion object {
    private const val LAUNCH_REQUEST = 0x554D
    private var configured = false

    fun runtimeRoot(context: Context): File {
      val info = context.packageManager.getApplicationInfo(
        context.packageName,
        PackageManager.GET_META_DATA,
      )
      val name = info.metaData?.getString("io.umeshu.rn.RUNTIME_ROOT")?.takeIf { it.isNotBlank() }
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

  private val main = Handler(Looper.getMainLooper())
  private val executor: ExecutorService = Executors.newSingleThreadExecutor()
  private val launchLock = Any()

  @Volatile
  private var eventCallback: ((String) -> Unit)? = null

  private var listenerRegistered = false
  private var pendingLaunch: Promise<String>? = null
  private var attachedContext: ReactApplicationContext? = null

  private val activityEventListener = object : BaseActivityEventListener() {
    override fun onActivityResult(activity: Activity, requestCode: Int, resultCode: Int, data: Intent?) {
      if (requestCode != LAUNCH_REQUEST) return
      val reply = synchronized(launchLock) {
        val current = pendingLaunch
        pendingLaunch = null
        current
      } ?: return
      try {
        val result = withNativeErrors {
          checkNotNull(UmeshuSessionResult.fromIntent(data)) { "Missing game activity result" }
            .toJson().toString()
        }
        reply.resolve(result)
      } catch (e: Throwable) {
        reply.reject(nativeError(e))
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

  private fun emit(type: String, sessionId: String, payload: JSONObject) {
    val cb = eventCallback ?: return
    val json = payload.put("type", type).put("session_id", sessionId).toString()
    try {
      cb(json)
    } catch (_: Throwable) {
      // JS runtime may have torn down the callback.
    }
  }

  private fun reactContext(): ReactApplicationContext =
    NitroModules.applicationContext
      ?: throw UmeshuNativeException("unsupported", "No ReactApplicationContext available")

  private fun runtime(): UmeshuRuntime {
    configure()
    return UmeshuSessions.runtime(reactContext().applicationContext)
  }

  private fun <T> background(work: () -> T): Promise<T> {
    val promise = Promise<T>()
    executor.execute {
      try {
        val value = withNativeErrors(work)
        promise.resolve(value)
      } catch (e: Throwable) {
        promise.reject(nativeError(e))
      }
    }
    return promise
  }

  private fun source(path: String) = existingFile(path).also {
    require(it.isFile) { "Expected a component file: $path" }
  }

  private fun checkedPrefix(rt: UmeshuRuntime, id: String): String {
    require(id.isNotBlank() && rt.prefixes.prefixDir(id).name == id) { "Invalid prefix ID: $id" }
    return id
  }

  override fun isSupported(): Promise<Boolean> =
    Promise.resolved(Build.SUPPORTED_ABIS.contains("arm64-v8a") && Build.VERSION.SDK_INT >= 33)

  override fun backendInfo(): Promise<String> = background {
    runtime().backendInfo().toJson().toString()
  }

  override fun deviceCaps(): Promise<String> = background {
    runtime().deviceCaps().toJson().toString()
  }

  override fun settingsSchema(): Promise<String> = background {
    runtime().settingsSchema().getOrThrow().toJson().toString()
  }

  override fun detect(gameDir: String): Promise<String> = background {
    runtime().detect(existingFile(gameDir)).getOrThrow().toJson().toString()
  }

  override fun plan(factsJson: String, settingsJson: String?, overridesJson: String?): Promise<String> = background {
    val rt = runtime()
    val facts = GameFacts.fromJson(factsJson)
    val settings = settingsJson?.takeUnless(String::isBlank)?.let(GameSettings::fromJson) ?: GameSettings()
    val plan = rt.plan(facts, settings).getOrThrow()
    val effective = if (overridesJson.isNullOrBlank()) {
      plan
    } else {
      rt.applyOverrides(plan, LaunchOverrides.fromJson(overridesJson)).getOrThrow()
    }
    effective.toJson().toString()
  }

  override fun validatePlan(planJson: String): Promise<Unit> = background {
    runtime().validatePlan(LaunchPlan.fromJson(planJson)).getOrThrow()
  }

  override fun installComponentFile(kind: String, path: String, sha256: String?, version: String?): Promise<String> =
    background {
      runtime().components.installFile(
        component(kind),
        source(path),
        sha256?.takeUnless(String::isBlank),
        version?.takeUnless(String::isBlank),
      ).getOrThrow().toJson().toString()
    }

  override fun installComponentZip(kind: String, path: String, sha256: String?, version: String?): Promise<String> =
    background {
      runtime().components.installZipArchive(
        component(kind),
        source(path),
        sha256?.takeUnless(String::isBlank),
        version?.takeUnless(String::isBlank),
      ).getOrThrow().toJson().toString()
    }

  override fun removeComponent(kind: String): Promise<Unit> = background {
    runtime().components.removeComponent(component(kind)).getOrThrow()
  }

  override fun listPrefixes(): Promise<String> = background {
    JSONArray(runtime().prefixes.listPrefixes().map { it.toJson() }).toString()
  }

  override fun deletePrefix(prefixId: String): Promise<Unit> = background {
    val rt = runtime()
    rt.prefixes.deletePrefix(checkedPrefix(rt, prefixId)).getOrThrow()
  }

  override fun resetPrefix(prefixId: String): Promise<Unit> = background {
    val rt = runtime()
    rt.prefixes.resetPrefix(checkedPrefix(rt, prefixId)).getOrThrow()
  }

  override fun launch(requestJson: String): Promise<String> {
    val promise = Promise<String>()
    val ctx = try {
      reactContext()
    } catch (e: Throwable) {
      promise.reject(nativeError(e))
      return promise
    }
    configure()
    val activity = ctx.currentActivity
    if (activity == null) {
      promise.reject(UmeshuNativeException("unsupported", "No attached activity"))
      return promise
    }
    val intent = try {
      withNativeErrors {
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
    } catch (e: Throwable) {
      promise.reject(nativeError(e))
      return promise
    }

    synchronized(launchLock) {
      if (pendingLaunch != null) {
        promise.reject(UmeshuNativeException("invalid_argument", "A launch is already pending"))
        return promise
      }
      if (attachedContext !== ctx) {
        attachedContext?.removeActivityEventListener(activityEventListener)
        ctx.addActivityEventListener(activityEventListener)
        attachedContext = ctx
      }
      pendingLaunch = promise
    }

    main.post {
      try {
        withNativeErrors {
          @Suppress("DEPRECATION")
          activity.startActivityForResult(intent, LAUNCH_REQUEST)
        }
      } catch (e: Throwable) {
        synchronized(launchLock) {
          if (pendingLaunch === promise) pendingLaunch = null
        }
        promise.reject(nativeError(e))
      }
    }
    return promise
  }

  override fun updateLiveSettings(sessionId: String, patchJson: String): Promise<Unit> =
    try {
      withNativeErrors {
        val json = JSONObject(patchJson)
        json.optionalString("scaling")?.let { value ->
          require(ScalingMode.entries.any { it.wire == value }) { "Unknown scaling mode: $value" }
        }
        UmeshuSessions.updateLiveSettings(sessionId, LiveSettingsPatch.fromJson(json))
      }
      Promise.resolved(Unit)
    } catch (e: Throwable) {
      Promise.rejected(nativeError(e))
    }

  override fun stop(sessionId: String): Promise<Unit> =
    try {
      withNativeErrors { UmeshuSessions.stopSession(sessionId) }
      Promise.resolved(Unit)
    } catch (e: Throwable) {
      Promise.rejected(nativeError(e))
    }

  override fun setEventListener(callback: ((eventJson: String) -> Unit)?) {
    synchronized(this) {
      eventCallback = callback
      if (callback != null && !listenerRegistered) {
        UmeshuSessions.addListener(sessionListener)
        listenerRegistered = true
      } else if (callback == null && listenerRegistered) {
        UmeshuSessions.removeListener(sessionListener)
        listenerRegistered = false
      }
    }
  }

  override fun dispose() {
    setEventListener(null)
    val pending = synchronized(launchLock) {
      attachedContext?.removeActivityEventListener(activityEventListener)
      attachedContext = null
      val current = pendingLaunch
      pendingLaunch = null
      current
    }
    pending?.reject(UmeshuNativeException("unsupported", "Host disposed"))
    executor.shutdown()
    super.dispose()
  }
}
