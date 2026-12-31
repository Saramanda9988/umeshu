package io.umeshu.runtime

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.nio.file.Files

interface GameHandle {
    val pid: Int?
    val plan: LaunchPlan?
    fun stop()
    fun state(): GameState
    fun updateLiveSettings(patch: LiveSettingsPatch): Result<Unit>
}

interface UmeshuRuntime : AutoCloseable {
    val config: UmeshuRuntimeConfig
    val prefixes: PrefixStore
    val components: RuntimeComponentManager
    fun backendInfo(): BackendInfo
    fun activeHandle(): GameHandle?
    fun applyOverrides(plan: LaunchPlan, overrides: LaunchOverrides): Result<LaunchPlan> = runCatching {
        overrides.applyTo(plan)
    }

    fun deviceCaps(): DeviceCaps
    fun settingsSchema(): Result<SettingsSchema>
    fun detect(gameDir: File, hooks: UmeshuHooks = UmeshuHooks.NONE): Result<GameFacts>
    fun migrateLegacyProfile(legacyJson: String): Result<MigratedProfile>
    fun plan(
        facts: GameFacts,
        settings: GameSettings = GameSettings(),
        caps: DeviceCaps = deviceCaps(),
    ): Result<LaunchPlan>
    /** Plan with the device's capabilities, merging overrides before deriving the launch plan. */
    fun planLaunch(
        facts: GameFacts,
        settings: GameSettings,
        overrides: LaunchOverrides? = null,
    ): Result<LaunchPlan> = if (overrides == null) {
        plan(facts, settings)
    } else {
        planWithOverrides(facts, settings, overrides, deviceCaps())
    }

    fun validatePlan(plan: LaunchPlan): Result<Unit>
    fun prepare(
        plan: LaunchPlan,
        gameDir: File,
        hooks: UmeshuHooks = UmeshuHooks.NONE,
        onProgress: (String) -> Unit = {},
    ): Result<Unit>
    fun launch(
        title: String,
        gameDir: File,
        plan: LaunchPlan,
        surface: UmeshuSurfaceView,
        hooks: UmeshuHooks = UmeshuHooks.NONE,
    ): GameHandle
    fun launchGdiProbe(
        arch: String = "x86",
        width: Int = 640,
        height: Int = 480,
        surface: UmeshuSurfaceView,
        hooks: UmeshuHooks = UmeshuHooks.NONE,
    ): GameHandle
}

class DefaultUmeshuRuntime @JvmOverloads constructor(
    context: Context,
    override val config: UmeshuRuntimeConfig = UmeshuRuntimeConfig.default(context),
) : UmeshuRuntime {
    private val appContext = context.applicationContext
    override val prefixes: PrefixStore = DefaultPrefixStore(config)
    override val components = RuntimeComponentManager(appContext, config)
    private val session = GameSession(appContext, config, ::validatePlan)

    override fun backendInfo(): BackendInfo = BackendInfo(readiness = components.inspect())

    override fun activeHandle(): GameHandle? = session.activeHandle()

    override fun deviceCaps(): DeviceCaps = DeviceProbe.collectDeviceCaps(appContext, config)

    override fun settingsSchema(): Result<SettingsSchema> = runCatching {
        val raw = UmeshuHostBridge.nativeSettingsSchema()
            ?: error("Native settings schema is unavailable")
        SettingsSchema.fromJson(raw)
    }

    override fun detect(gameDir: File, hooks: UmeshuHooks): Result<GameFacts> = runCatching {
        require(gameDir.isDirectory) { "Select a game directory that exists: $gameDir" }
        val raw = UmeshuHostBridge.nativeDetectGameDir(gameDir.absolutePath)
            ?: error("No game profile found in $gameDir. Check that the directory contains a readable x86 or x64 Windows executable.")
        val detected = GameFacts.fromJson(raw)
        hooks.onDetected(gameDir, detected)
    }

    override fun migrateLegacyProfile(legacyJson: String): Result<MigratedProfile> = runCatching {
        val raw = UmeshuHostBridge.nativeMigrateLegacyProfile(legacyJson)
            ?: error("Failed to migrate legacy profile JSON")
        MigratedProfile.fromJson(raw)
    }

    override fun plan(
        facts: GameFacts,
        settings: GameSettings,
        caps: DeviceCaps,
    ): Result<LaunchPlan> = planWithOverrides(facts, settings, null, caps)

    override fun validatePlan(plan: LaunchPlan): Result<Unit> = runCatching {
        val error = UmeshuHostBridge.nativeValidateLaunchPlan(plan.toJson().toString())
        if (error != null) {
            throw IllegalArgumentException(error)
        }
    }

    override fun prepare(
        plan: LaunchPlan,
        gameDir: File,
        hooks: UmeshuHooks,
        onProgress: (String) -> Unit,
    ): Result<Unit> = runCatching {
        validatePlan(plan).getOrThrow()
        val manager = PrefixManager(appContext, config)
        val prefix = manager.prefixDir(plan.prefixId)
        val logs = config.logRoot
        Files.createDirectories(logs.toPath())
        var ts = System.currentTimeMillis()
        while (File(logs, "prepare-$ts").exists()) ts++
        val logDir = File(logs, "prepare-$ts")
        check(logDir.mkdir()) { "Cannot create $logDir" }
        manager.ensureReady(prefix, gameDir, plan, logDir, hooks, onProgress).getOrThrow()
    }

    override fun launch(
        title: String,
        gameDir: File,
        plan: LaunchPlan,
        surface: UmeshuSurfaceView,
        hooks: UmeshuHooks,
    ): GameHandle = session.launch(title, gameDir, plan, surface, hooks)

    override fun launchGdiProbe(
        arch: String,
        width: Int,
        height: Int,
        surface: UmeshuSurfaceView,
        hooks: UmeshuHooks,
    ): GameHandle = session.launchDeferred("GDI Probe ($arch)", surface, hooks) {
        require(arch == "x86" || arch == "x64") { "Unsupported probe architecture $arch" }
        val exe = StagedRuntime(appContext, config).ensureGdiProbe(arch)
            ?: error("Stage gdi_probe_$arch.exe in runtime/probes or bundle it in assets/probes")
        val probeDir = requireNotNull(exe.absoluteFile.parentFile) { "Invalid probe path: $exe" }
        val facts = GameFacts(
            schemaVersion = PROFILE_SCHEMA_VERSION,
            primaryExecutable = exe.name,
            executables = listOf(ExecutableCandidate(relPath = exe.name, arch = arch, score = 100)),
            arch = arch,
            engine = "generic_windows",
            detectedLocale = "utf8",
            recommendedGraphics = "gdi_dirty_surface",
        )
        val settings = GameSettings(
            extraArgs = listOf("--width", "$width", "--height", "$height"),
            graphicsOverride = "gdi",
            prefixId = "gdi-probe",
        )
        val launchPlan = plan(facts, settings).getOrThrow()
        probeDir to launchPlan
    }

    override fun close() {
        session.close()
    }
}

private fun planWithOverrides(
    facts: GameFacts,
    settings: GameSettings,
    overrides: LaunchOverrides?,
    caps: DeviceCaps,
): Result<LaunchPlan> = runCatching {
    val raw = UmeshuHostBridge.nativePlanLaunchWithOverrides(
        facts.toJson().toString(),
        settings.toJson().toString(),
        overrides?.toJson()?.toString(),
        caps.toJson().toString(),
    )
    val obj = JSONObject(raw)
    if (obj.has("error") && !obj.isNull("error")) {
        throw PlanFailure(obj.getString("error"), obj.optJSONObject("diagnostics"))
    }
    val ok = obj.optJSONObject("ok")
        ?: error("Malformed launch plan response from native planner")
    LaunchPlan.fromJson(ok).copy(missingRuntimeDlls = facts.missingRuntimeDlls)
}
