package io.umeshu.runtime

import org.json.JSONArray
import org.json.JSONObject
import java.io.File

const val PROFILE_SCHEMA_VERSION: Int = 1
const val LAUNCH_SCHEMA_VERSION: Int = 1

internal fun JSONObject.optNullableString(key: String): String? =
    if (!has(key) || isNull(key)) null else getString(key)

private fun JSONObject.optStringOrDefault(key: String, default: String): String =
    optNullableString(key) ?: default

internal fun JSONObject.optNullableInt(key: String): Int? =
    if (!has(key) || isNull(key)) null else getInt(key)

private fun JSONObject.optNullableBoolean(key: String): Boolean? =
    if (!has(key) || isNull(key)) null else getBoolean(key)

internal fun JSONObject.optStringList(key: String): List<String> {
    val arr = optJSONArray(key) ?: return emptyList()
    return List(arr.length()) { arr.getString(it) }
}

internal fun JSONObject.optStringMap(key: String): Map<String, String> {
    val obj = optJSONObject(key) ?: return emptyMap()
    val out = LinkedHashMap<String, String>(obj.length())
    val keys = obj.keys()
    while (keys.hasNext()) {
        val k = keys.next()
        if (!obj.isNull(k)) {
            out[k] = obj.getString(k)
        }
    }
    return out
}

internal fun <T> JSONObject.objectList(key: String, parse: (JSONObject) -> T): List<T> {
    val array = optJSONArray(key) ?: return emptyList()
    return List(array.length()) { parse(array.getJSONObject(it)) }
}

private fun listToJson(list: List<String>): JSONArray =
    JSONArray().apply { list.forEach { put(it) } }

private fun mapToJson(map: Map<String, String>): JSONObject =
    JSONObject().apply { map.forEach { (k, v) -> put(k, v) } }

enum class ScalingMode(val wire: String, val nativeId: Int) {
    FIT("fit", 0),
    INTEGER("integer", 1),
    STRETCH("stretch", 2),
    FILL("fill", 3);

    companion object {
        fun fromWire(value: String?): ScalingMode =
            entries.firstOrNull { it.wire.equals(value?.trim(), ignoreCase = true) } ?: FIT
    }
}

enum class UpscalerMode(val wire: String, val nativeId: Int, val label: String) {
    OFF("off", 0, "Off"),
    FSR1("fsr1", 1, "FSR 1.0"),
    ANIME4K_FAST("anime4k_fast", 2, "Anime4K Fast");

    companion object {
        fun fromWire(raw: String?): UpscalerMode = entries.firstOrNull { it.wire == raw } ?: OFF
    }
}

enum class TouchMode(val wire: String) {
    DIRECT("direct"),
    TRACKPAD("trackpad");

    companion object {
        fun fromWire(value: String?): TouchMode =
            entries.firstOrNull { it.wire.equals(value?.trim(), ignoreCase = true) } ?: DIRECT
    }
}

enum class FastForwardMode(val wire: String) {
    HOLD("hold"),
    TOGGLE("toggle");

    companion object {
        fun fromWire(value: String?): FastForwardMode =
            entries.firstOrNull { it.wire.equals(value?.trim(), ignoreCase = true) } ?: HOLD
    }
}

data class Resolution(
    val width: Int,
    val height: Int,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("width", width)
        .put("height", height)

    companion object {
        fun fromJson(obj: JSONObject): Resolution = Resolution(
            width = obj.getInt("width"),
            height = obj.getInt("height"),
        )
    }
}

data class ExecutableCandidate(
    val relPath: String,
    val arch: String? = null,
    val score: Int = 0,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("rel_path", relPath)
        .put("arch", arch ?: JSONObject.NULL)
        .put("score", score)

    companion object {
        fun fromJson(obj: JSONObject): ExecutableCandidate = ExecutableCandidate(
            relPath = obj.getString("rel_path"),
            arch = obj.optNullableString("arch"),
            score = obj.optInt("score", 0),
        )
    }
}

data class BundledConfigs(
    val hasDdrawIni: Boolean = false,
    val hasDxvkConf: Boolean = false,
    val ddrawIniContent: String? = null,
) {
    fun toJson(): JSONObject = JSONObject().apply {
        put("has_ddraw_ini", hasDdrawIni)
        put("has_dxvk_conf", hasDxvkConf)
        if (ddrawIniContent != null) {
            put("ddraw_ini_content", ddrawIniContent)
        }
    }

    companion object {
        fun fromJson(obj: JSONObject): BundledConfigs = BundledConfigs(
            hasDdrawIni = obj.optBoolean("has_ddraw_ini", false),
            hasDxvkConf = obj.optBoolean("has_dxvk_conf", false),
            ddrawIniContent = obj.optNullableString("ddraw_ini_content"),
        )
    }
}

data class GameFacts(
    val schemaVersion: Int = PROFILE_SCHEMA_VERSION,
    val primaryExecutable: String,
    val executables: List<ExecutableCandidate> = emptyList(),
    val arch: String,
    val engine: String,
    val detectedLocale: String,
    val recommendedGraphics: String,
    val proxyDlls: List<String> = emptyList(),
    val bundledFonts: List<String> = emptyList(),
    val bundledConfigs: BundledConfigs = BundledConfigs(),
    val discImages: List<String> = emptyList(),
    val missingRuntimeDlls: List<String> = emptyList(),
    val engineVersion: String? = null,
    val archiveFormats: List<String> = emptyList(),
) {
    fun summary(): String = "$arch · $engine · $detectedLocale · $recommendedGraphics"

    fun toJson(): JSONObject = JSONObject().apply {
        put("schema_version", schemaVersion)
        put("primary_executable", primaryExecutable)
        put("executables", JSONArray().apply { executables.forEach { put(it.toJson()) } })
        put("arch", arch)
        put("engine", engine)
        if (engineVersion != null) put("engine_version", engineVersion)
        if (archiveFormats.isNotEmpty()) put("archive_formats", listToJson(archiveFormats))
        put("detected_locale", detectedLocale)
        put("recommended_graphics", recommendedGraphics)
        put("proxy_dlls", listToJson(proxyDlls))
        put("bundled_fonts", listToJson(bundledFonts))
        put("bundled_configs", bundledConfigs.toJson())
        put("disc_images", listToJson(discImages))
        if (missingRuntimeDlls.isNotEmpty()) put("missing_runtime_dlls", listToJson(missingRuntimeDlls))
    }

    companion object {
        fun fromJson(obj: JSONObject): GameFacts {
            val execArr = obj.optJSONArray("executables")
            val executables = if (execArr == null) {
                emptyList()
            } else {
                List(execArr.length()) { ExecutableCandidate.fromJson(execArr.getJSONObject(it)) }
            }
            val bundledConfigs = obj.optJSONObject("bundled_configs")
                ?.let(BundledConfigs::fromJson)
                ?: BundledConfigs()
            return GameFacts(
                schemaVersion = obj.optInt("schema_version", PROFILE_SCHEMA_VERSION),
                primaryExecutable = obj.getString("primary_executable"),
                executables = executables,
                arch = obj.getString("arch"),
                engine = obj.getString("engine"),
                engineVersion = obj.optNullableString("engine_version"),
                archiveFormats = obj.optStringList("archive_formats"),
                detectedLocale = obj.getString("detected_locale"),
                recommendedGraphics = obj.getString("recommended_graphics"),
                proxyDlls = obj.optStringList("proxy_dlls"),
                bundledFonts = obj.optStringList("bundled_fonts"),
                bundledConfigs = bundledConfigs,
                discImages = obj.optStringList("disc_images"),
                missingRuntimeDlls = obj.optStringList("missing_runtime_dlls"),
            )
        }

        fun fromJson(json: String): GameFacts = fromJson(JSONObject(json))
    }
}

data class GameSettings(
    val schemaVersion: Int = PROFILE_SCHEMA_VERSION,
    val executable: String? = null,
    val workingDir: String? = null,
    val textLocale: String? = null,
    val extraArgs: List<String> = emptyList(),
    val dllOverrides: Map<String, String> = emptyMap(),
    val envOverrides: Map<String, String> = emptyMap(),
    val prefixId: String? = null,
    val discImages: List<String> = emptyList(),
    val virtualDesktop: Resolution? = null,
    val gameResolution: Resolution? = null,
    val windowMode: String = "auto",
    val scaling: ScalingMode = ScalingMode.FIT,
    val upscaler: String = "off",
    val frameRateCap: Int? = null,
    val graphicsOverride: String = "auto",
    val fontMap: Map<String, String> = emptyMap(),
    val fontSmoothing: String = "game",
    val audioDriver: String = "auto",
    val touchMode: String = "direct",
    val orientation: String = "auto",
    val fastForwardMode: String = "hold",
    val turnip: String = "auto",
    val turnipDebug: String? = null,
    val fexTso: String = "auto",
    val fexX87ReducedPrecision: String = "auto",
    val dxvkConfOverrides: Map<String, String> = emptyMap(),
    val wineDebug: String? = null,
    val windowsVersion: String? = null,
    val dxmtConfOverrides: Map<String, String> = emptyMap(),
) {
    val upscalerMode: UpscalerMode get() = UpscalerMode.fromWire(upscaler)

    fun toJson(): JSONObject = JSONObject().apply {
        put("schema_version", schemaVersion)
        put("executable", executable ?: JSONObject.NULL)
        put("working_dir", workingDir ?: JSONObject.NULL)
        put("windows_version", windowsVersion ?: JSONObject.NULL)
        put("text_locale", textLocale ?: JSONObject.NULL)
        put("extra_args", listToJson(extraArgs))
        put("dll_overrides", mapToJson(dllOverrides))
        put("env_overrides", mapToJson(envOverrides))
        put("prefix_id", prefixId ?: JSONObject.NULL)
        put("disc_images", listToJson(discImages))
        put("virtual_desktop", virtualDesktop?.toJson() ?: JSONObject.NULL)
        put("game_resolution", gameResolution?.toJson() ?: JSONObject.NULL)
        put("window_mode", windowMode)
        put("scaling", scaling.wire)
        put("upscaler", upscaler)
        put("frame_rate_cap", frameRateCap ?: JSONObject.NULL)
        put("graphics_override", graphicsOverride)
        put("font_map", mapToJson(fontMap))
        put("font_smoothing", fontSmoothing)
        put("audio_driver", audioDriver)
        put("touch_mode", touchMode)
        put("orientation", orientation)
        put("fast_forward_mode", fastForwardMode)
        put("turnip", turnip)
        put("turnip_debug", turnipDebug ?: JSONObject.NULL)
        put("fex_tso", fexTso)
        put("fex_x87_reduced_precision", fexX87ReducedPrecision)
        put("dxvk_conf_overrides", mapToJson(dxvkConfOverrides))
        put("dxmt_conf_overrides", mapToJson(dxmtConfOverrides))
        put("wine_debug", wineDebug ?: JSONObject.NULL)
    }

    companion object {
        fun fromJson(obj: JSONObject): GameSettings = GameSettings(
            schemaVersion = obj.optInt("schema_version", PROFILE_SCHEMA_VERSION),
            executable = obj.optNullableString("executable"),
            workingDir = obj.optNullableString("working_dir"),
            windowsVersion = obj.optNullableString("windows_version"),
            textLocale = obj.optNullableString("text_locale"),
            extraArgs = obj.optStringList("extra_args"),
            dllOverrides = obj.optStringMap("dll_overrides"),
            envOverrides = obj.optStringMap("env_overrides"),
            prefixId = obj.optNullableString("prefix_id"),
            discImages = obj.optStringList("disc_images"),
            virtualDesktop = obj.optJSONObject("virtual_desktop")?.let(Resolution::fromJson),
            gameResolution = obj.optJSONObject("game_resolution")?.let(Resolution::fromJson),
            windowMode = obj.optStringOrDefault("window_mode", "auto"),
            scaling = ScalingMode.fromWire(obj.optNullableString("scaling")),
            upscaler = obj.optStringOrDefault("upscaler", "off"),
            frameRateCap = obj.optNullableInt("frame_rate_cap"),
            graphicsOverride = obj.optStringOrDefault("graphics_override", "auto"),
            fontMap = obj.optStringMap("font_map"),
            fontSmoothing = obj.optStringOrDefault("font_smoothing", "game"),
            audioDriver = obj.optStringOrDefault("audio_driver", "auto"),
            touchMode = obj.optStringOrDefault("touch_mode", "direct"),
            orientation = obj.optStringOrDefault("orientation", "auto"),
            fastForwardMode = obj.optStringOrDefault("fast_forward_mode", "hold"),
            turnip = obj.optStringOrDefault("turnip", "auto"),
            turnipDebug = obj.optNullableString("turnip_debug"),
            fexTso = obj.optStringOrDefault("fex_tso", "auto"),
            fexX87ReducedPrecision = obj.optStringOrDefault("fex_x87_reduced_precision", "auto"),
            dxvkConfOverrides = obj.optStringMap("dxvk_conf_overrides"),
            dxmtConfOverrides = obj.optStringMap("dxmt_conf_overrides"),
            wineDebug = obj.optNullableString("wine_debug"),
        )

        fun fromJson(json: String): GameSettings = fromJson(JSONObject(json))
    }
}

data class MigratedProfile(
    val facts: GameFacts,
    val settings: GameSettings,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("facts", facts.toJson())
        .put("settings", settings.toJson())

    companion object {
        fun fromJson(obj: JSONObject): MigratedProfile = MigratedProfile(
            facts = GameFacts.fromJson(obj.getJSONObject("facts")),
            settings = obj.optJSONObject("settings")?.let(GameSettings::fromJson) ?: GameSettings(),
        )

        fun fromJson(json: String): MigratedProfile = fromJson(JSONObject(json))
    }
}

data class DisplayCaps(
    val widthPx: Int = 0,
    val heightPx: Int = 0,
    val refreshMhz: Int = 60_000,
    val densityDpi: Int = 0,
) {
    companion object {
        fun fromJson(obj: JSONObject): DisplayCaps = DisplayCaps(
            widthPx = obj.optInt("width_px", 0),
            heightPx = obj.optInt("height_px", 0),
            refreshMhz = obj.optInt("refresh_mhz", 60_000),
            densityDpi = obj.optInt("density_dpi", 0),
        )

        fun fromJson(json: String): DisplayCaps = fromJson(JSONObject(json))
    }

    fun toJson(): JSONObject = JSONObject()
        .put("width_px", widthPx)
        .put("height_px", heightPx)
        .put("refresh_mhz", refreshMhz)
        .put("density_dpi", densityDpi)
}

data class AvailableComponents(
    val wineAndroid: Boolean = false,
    val wineAAudio: Boolean = false,
    val cncDdraw: Boolean = false,
    val dxvkX86: Boolean = false,
    val dxvkX86Native: Boolean = false,
    val dxvkX64: Boolean = false,
    val turnip: Boolean = false,
    val wineVulkan: Boolean = false,
    val vkLoader: Boolean = false,
    val openglNative: Boolean = false,
    val mesaZink: Boolean = false,
    val fexWow64: Boolean = false,
    val fexArm64ec: Boolean = false,
    val dxvkX86NativeD3d8: Boolean? = null,
    val dxvkX86NativeD3d9: Boolean? = null,
    val dxmtX86: Boolean = false,
    val dxmtX86Native: Boolean = false,
    val dxmtX86NativeD3d8: Boolean? = null,
    val dxmtX86NativeD3d9: Boolean? = null,
    val dxmtX64: Boolean = false,
    val dxmtArm64ec: Boolean = false,
    val dxmtWinemetal: Boolean = false,
    val dxvkArm64ec: Boolean = false,
) {
    companion object {
        fun fromJson(obj: JSONObject): AvailableComponents = AvailableComponents(
            wineAndroid = obj.optBoolean("wine_android", false),
            wineAAudio = obj.optBoolean("wine_aaudio", false),
            cncDdraw = obj.optBoolean("cnc_ddraw", false),
            dxvkX86 = obj.optBoolean("dxvk_x86", false),
            dxvkX86Native = obj.optBoolean("dxvk_x86_native", false),
            dxvkX64 = obj.optBoolean("dxvk_x64", false),
            dxvkArm64ec = obj.optBoolean("dxvk_arm64ec", false),
            turnip = obj.optBoolean("turnip", false),
            wineVulkan = obj.optBoolean("wine_vulkan", false),
            vkLoader = obj.optBoolean("vk_loader", false),
            openglNative = obj.optBoolean("opengl_native", false),
            mesaZink = obj.optBoolean("mesa_zink", false),
            fexWow64 = obj.optBoolean("fex_wow64", false),
            fexArm64ec = obj.optBoolean("fex_arm64ec", false),
            dxvkX86NativeD3d8 = obj.optNullableBoolean("dxvk_x86_native_d3d8"),
            dxvkX86NativeD3d9 = obj.optNullableBoolean("dxvk_x86_native_d3d9"),
            dxmtX86 = obj.optBoolean("dxmt_x86", false),
            dxmtX86Native = obj.optBoolean("dxmt_x86_native", false),
            dxmtX86NativeD3d8 = obj.optNullableBoolean("dxmt_x86_native_d3d8"),
            dxmtX86NativeD3d9 = obj.optNullableBoolean("dxmt_x86_native_d3d9"),
            dxmtX64 = obj.optBoolean("dxmt_x64", false),
            dxmtArm64ec = obj.optBoolean("dxmt_arm64ec", false),
            dxmtWinemetal = obj.optBoolean("dxmt_winemetal", false),
        )

        fun fromJson(json: String): AvailableComponents = fromJson(JSONObject(json))
    }

    fun toJson(): JSONObject = JSONObject()
        .put("wine_android", wineAndroid)
        .put("wine_aaudio", wineAAudio)
        .put("cnc_ddraw", cncDdraw)
        .put("dxvk_x86", dxvkX86)
        .put("dxvk_x86_native", dxvkX86Native)
        .put("dxvk_x64", dxvkX64)
        .put("dxvk_arm64ec", dxvkArm64ec)
        .put("turnip", turnip)
        .put("wine_vulkan", wineVulkan)
        .put("vk_loader", vkLoader)
        .put("opengl_native", openglNative)
        .put("mesa_zink", mesaZink)
        .put("fex_wow64", fexWow64)
        .put("fex_arm64ec", fexArm64ec)
        .put("dxvk_x86_native_d3d8", dxvkX86NativeD3d8)
        .put("dxvk_x86_native_d3d9", dxvkX86NativeD3d9)
        .put("dxmt_x86", dxmtX86)
        .put("dxmt_x86_native", dxmtX86Native)
        .put("dxmt_x86_native_d3d8", dxmtX86NativeD3d8)
        .put("dxmt_x86_native_d3d9", dxmtX86NativeD3d9)
        .put("dxmt_x64", dxmtX64)
        .put("dxmt_arm64ec", dxmtArm64ec)
        .put("dxmt_winemetal", dxmtWinemetal)
}

data class VulkanCaps(
    val deviceName: String = "",
    val apiVersion: Long = 0L,
    val driverVersion: Long = 0L,
    val shaderInt64: Boolean = false,
    val externalMemoryAhb: Boolean = false,
) {
    companion object {
        fun fromJson(obj: JSONObject): VulkanCaps = VulkanCaps(
            deviceName = obj.optStringOrDefault("device_name", ""),
            apiVersion = obj.optLong("api_version", 0L) and 0xffffffffL,
            driverVersion = obj.optLong("driver_version", 0L) and 0xffffffffL,
            shaderInt64 = obj.optBoolean("shader_int64", false),
            externalMemoryAhb = obj.optBoolean("external_memory_ahb", false),
        )

        fun fromJson(json: String): VulkanCaps = fromJson(JSONObject(json))
    }

    fun toJson(): JSONObject = JSONObject()
        .put("device_name", deviceName)
        .put("api_version", apiVersion and 0xffffffffL)
        .put("driver_version", driverVersion and 0xffffffffL)
        .put("shader_int64", shaderInt64)
        .put("external_memory_ahb", externalMemoryAhb)
}

data class SystemFontInfo(
    val path: String,
    val fileName: String,
    val families: List<String> = emptyList(),
    val isLatinFallback: Boolean = false,
) {
    companion object {
        fun fromJson(obj: JSONObject): SystemFontInfo = SystemFontInfo(
            path = obj.getString("path"),
            fileName = obj.getString("file_name"),
            families = obj.optStringList("families"),
            isLatinFallback = obj.optBoolean("is_latin_fallback", false),
        )

        fun fromJson(json: String): SystemFontInfo = fromJson(JSONObject(json))
    }

    fun toJson(): JSONObject = JSONObject()
        .put("path", path)
        .put("file_name", fileName)
        .put("families", listToJson(families))
        .put("is_latin_fallback", isLatinFallback)
}

data class DeviceCaps(
    val schemaVersion: Int = LAUNCH_SCHEMA_VERSION,
    val platform: String = "android",
    val hostArch: String = "aarch64",
    val socModel: String = "",
    val gpu: String = "",
    val apiLevel: Int = 0,
    val pageSize: Long = 4096L,
    val kgslAccessible: Boolean = false,
    val display: DisplayCaps = DisplayCaps(),
    val availableComponents: AvailableComponents = AvailableComponents(),
    val systemVulkan: VulkanCaps? = null,
    val turnipVulkan: VulkanCaps? = null,
    val systemFonts: List<SystemFontInfo> = emptyList(),
) {
    companion object {
        fun fromJson(obj: JSONObject): DeviceCaps = DeviceCaps(
            schemaVersion = obj.optInt("schema_version", LAUNCH_SCHEMA_VERSION),
            platform = obj.optStringOrDefault("platform", "android"),
            hostArch = obj.optStringOrDefault("host_arch", "aarch64"),
            socModel = obj.optStringOrDefault("soc_model", ""),
            gpu = obj.optStringOrDefault("gpu", ""),
            apiLevel = obj.optInt("api_level", 0),
            pageSize = obj.optLong("page_size", 4096L),
            kgslAccessible = obj.optBoolean("kgsl_accessible", false),
            display = obj.optJSONObject("display")?.let(DisplayCaps::fromJson) ?: DisplayCaps(),
            availableComponents = obj.optJSONObject("available_components")?.let(AvailableComponents::fromJson) ?: AvailableComponents(),
            systemVulkan = obj.optJSONObject("system_vulkan")?.let(VulkanCaps::fromJson),
            turnipVulkan = obj.optJSONObject("turnip_vulkan")?.let(VulkanCaps::fromJson),
            systemFonts = obj.objectList("system_fonts", SystemFontInfo::fromJson),
        )

        fun fromJson(json: String): DeviceCaps = fromJson(JSONObject(json))
    }

    fun toJson(): JSONObject = JSONObject().apply {
        put("schema_version", schemaVersion)
        put("platform", platform)
        put("host_arch", hostArch)
        put("soc_model", socModel)
        put("gpu", gpu)
        put("api_level", apiLevel)
        put("page_size", pageSize)
        put("kgsl_accessible", kgslAccessible)
        put("display", display.toJson())
        put("available_components", availableComponents.toJson())
        put("system_vulkan", systemVulkan?.toJson() ?: JSONObject.NULL)
        put("turnip_vulkan", turnipVulkan?.toJson() ?: JSONObject.NULL)
        put("system_fonts", JSONArray().apply { systemFonts.forEach { put(it.toJson()) } })
    }
}

data class StageFile(
    val assetId: String,
    val targetInPrefix: String,
    val mode: String = MODE_COPY,
    val optional: Boolean = false,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("asset_id", assetId)
        .put("target_in_prefix", targetInPrefix)
        .put("mode", mode)
        .put("optional", optional)

    companion object {
        const val MODE_COPY: String = "copy"
        const val MODE_SYMLINK_OR_COPY: String = "symlink_or_copy"

        fun fromJson(obj: JSONObject): StageFile = StageFile(
            assetId = obj.getString("asset_id"),
            targetInPrefix = obj.getString("target_in_prefix"),
            mode = obj.optStringOrDefault("mode", MODE_COPY),
            optional = obj.optBoolean("optional", false),
        )
    }
}

data class WriteFile(
    val targetInPrefix: String,
    val contents: String,
    val overwrite: Boolean = true,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("target_in_prefix", targetInPrefix)
        .put("contents", contents)
        .put("overwrite", overwrite)

    companion object {
        fun fromJson(obj: JSONObject): WriteFile = WriteFile(
            targetInPrefix = obj.getString("target_in_prefix"),
            contents = obj.getString("contents"),
            overwrite = obj.optBoolean("overwrite", true),
        )
    }
}

sealed class RegistryValue {
    data class Str(val value: String) : RegistryValue()
    data class Dword(val value: Long) : RegistryValue()
    data class MultiSz(val values: List<String>) : RegistryValue()
    data object Delete : RegistryValue()

    fun toJson(): JSONObject = when (this) {
        is Str -> JSONObject().put("type", "string").put("value", value)
        is Dword -> JSONObject().put("type", "dword").put("value", value and 0xffffffffL)
        is MultiSz -> JSONObject().put("type", "multi_sz").put("value", listToJson(values))
        Delete -> JSONObject().put("type", "delete")
    }

    companion object {
        fun fromJson(obj: JSONObject): RegistryValue = when (val type = obj.getString("type")) {
            "string" -> Str(obj.getString("value"))
            "dword" -> Dword(obj.getLong("value") and 0xffffffffL)
            "multi_sz" -> {
                val arr = obj.getJSONArray("value")
                MultiSz(List(arr.length()) { arr.getString(it) })
            }
            "delete" -> Delete
            else -> throw IllegalArgumentException("Unsupported RegistryValue type: $type")
        }
    }
}

data class RegistryEntry(
    val path: String,
    val name: String,
    val value: RegistryValue,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("path", path)
        .put("name", name)
        .put("value", value.toJson())

    companion object {
        fun fromJson(obj: JSONObject): RegistryEntry = RegistryEntry(
            path = obj.getString("path"),
            name = obj.getString("name"),
            value = RegistryValue.fromJson(obj.getJSONObject("value")),
        )
    }
}

data class DisplayPlan(
    val virtualWidth: Int,
    val virtualHeight: Int,
    val maxRefreshMhz: Int,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("virtual_width", virtualWidth)
        .put("virtual_height", virtualHeight)
        .put("max_refresh_mhz", maxRefreshMhz)

    companion object {
        fun fromJson(obj: JSONObject): DisplayPlan = DisplayPlan(
            virtualWidth = obj.getInt("virtual_width"),
            virtualHeight = obj.getInt("virtual_height"),
            maxRefreshMhz = obj.getInt("max_refresh_mhz"),
        )
    }
}

data class PresentationPlan(
    val scaling: ScalingMode = ScalingMode.FIT,
    val upscaler: String = "off",
    val orientation: String = "auto",
    val touchMode: TouchMode = TouchMode.DIRECT,
    val fastForwardMode: FastForwardMode = FastForwardMode.HOLD,
) {
    val upscalerMode: UpscalerMode get() = UpscalerMode.fromWire(upscaler)

    fun toJson(): JSONObject = JSONObject()
        .put("scaling", scaling.wire)
        .put("upscaler", upscaler)
        .put("orientation", orientation)
        .put("touch_mode", touchMode.wire)
        .put("fast_forward_mode", fastForwardMode.wire)

    companion object {
        fun fromJson(obj: JSONObject): PresentationPlan = PresentationPlan(
            scaling = ScalingMode.fromWire(obj.optNullableString("scaling")),
            upscaler = obj.optStringOrDefault("upscaler", "off"),
            orientation = obj.optStringOrDefault("orientation", "auto"),
            touchMode = TouchMode.fromWire(obj.optNullableString("touch_mode")),
            fastForwardMode = FastForwardMode.fromWire(obj.optNullableString("fast_forward_mode")),
        )
    }
}

data class LiveControlsPlan(
    val targetFpsFile: String? = null,
    val initialTargetFps: Int? = null,
    val supportsLiveFps: Boolean = false,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("target_fps_file", targetFpsFile ?: JSONObject.NULL)
        .put("initial_target_fps", initialTargetFps ?: JSONObject.NULL)
        .put("supports_live_fps", supportsLiveFps)

    companion object {
        /** Presets offered by the Android game drawer and mobile launcher. Zero means uncapped. */
        val fpsPresets = listOf(0, 30, 45, 60, 90, 120)

        fun nextFpsPreset(current: Int): Int = fpsPresets.firstOrNull { it > current } ?: fpsPresets.first()

        fun fromJson(obj: JSONObject): LiveControlsPlan = LiveControlsPlan(
            targetFpsFile = obj.optNullableString("target_fps_file"),
            initialTargetFps = obj.optNullableInt("initial_target_fps"),
            supportsLiveFps = obj.optBoolean("supports_live_fps", false),
        )
    }
}

data class LaunchPlan(
    val schemaVersion: Int = LAUNCH_SCHEMA_VERSION,
    val prefixId: String,
    val arch: String,
    val graphics: String,
    val executable: String,
    val workingDir: String,
    val args: List<String> = emptyList(),
    val env: Map<String, String> = emptyMap(),
    val prefixEnvPaths: Map<String, String> = emptyMap(),
    val stageFiles: List<StageFile> = emptyList(),
    val writeFiles: List<WriteFile> = emptyList(),
    val registry: List<RegistryEntry> = emptyList(),
    val preCommands: List<List<String>> = emptyList(),
    val display: DisplayPlan,
    val presentation: PresentationPlan = PresentationPlan(),
    val surfaceBackend: SurfaceBackend = SurfaceBackend.CPU,
    val useTurnip: Boolean = false,
    val liveControls: LiveControlsPlan = LiveControlsPlan(),
    val fontStampKey: String = "",
    val warnings: List<String> = emptyList(),
    // Android report metadata. Rust LaunchPlan only carries the human-readable warning.
    val missingRuntimeDlls: List<String> = emptyList(),
    val discImage: String? = null,
) {
    fun toJson(): JSONObject = JSONObject().apply {
        put("schema_version", schemaVersion)
        put("prefix_id", prefixId)
        put("arch", arch)
        put("graphics", graphics)
        put("executable", executable)
        put("working_dir", workingDir)
        put("disc_image", discImage ?: JSONObject.NULL)
        put("args", listToJson(args))
        put("env", mapToJson(env))
        put("prefix_env_paths", mapToJson(prefixEnvPaths))
        put("stage_files", JSONArray().apply { stageFiles.forEach { put(it.toJson()) } })
        put("write_files", JSONArray().apply { writeFiles.forEach { put(it.toJson()) } })
        put("registry", JSONArray().apply { registry.forEach { put(it.toJson()) } })
        put("pre_commands", JSONArray().apply { preCommands.forEach { put(listToJson(it)) } })
        put("display", display.toJson())
        put("presentation", presentation.toJson())
        put("surface_backend", if (surfaceBackend == SurfaceBackend.VULKAN) "vulkan" else "cpu")
        put("use_turnip", useTurnip)
        put("live_controls", liveControls.toJson())
        put("font_stamp_key", fontStampKey)
        put("warnings", listToJson(warnings))
        if (missingRuntimeDlls.isNotEmpty()) put("missing_runtime_dlls", listToJson(missingRuntimeDlls))
    }

    companion object {
        fun fromJson(obj: JSONObject): LaunchPlan {
            val stageArr = obj.optJSONArray("stage_files")
            val stageFiles = if (stageArr == null) {
                emptyList()
            } else {
                List(stageArr.length()) { StageFile.fromJson(stageArr.getJSONObject(it)) }
            }
            val writeArr = obj.optJSONArray("write_files")
            val writeFiles = if (writeArr == null) {
                emptyList()
            } else {
                List(writeArr.length()) { WriteFile.fromJson(writeArr.getJSONObject(it)) }
            }
            val regArr = obj.optJSONArray("registry")
            val registry = if (regArr == null) {
                emptyList()
            } else {
                List(regArr.length()) { RegistryEntry.fromJson(regArr.getJSONObject(it)) }
            }
            val preCmdArr = obj.optJSONArray("pre_commands")
            val preCommands = if (preCmdArr == null) {
                emptyList()
            } else {
                List(preCmdArr.length()) { i ->
                    val cmd = preCmdArr.getJSONArray(i)
                    List(cmd.length()) { j -> cmd.getString(j) }
                }
            }
            val backendWire = obj.optStringOrDefault("surface_backend", "cpu")
            val surfaceBackend = when (backendWire) {
                "vulkan" -> SurfaceBackend.VULKAN
                "cpu" -> SurfaceBackend.CPU
                else -> throw IllegalArgumentException("Unsupported surface_backend: $backendWire")
            }
            return LaunchPlan(
                schemaVersion = obj.optInt("schema_version", LAUNCH_SCHEMA_VERSION),
                prefixId = obj.getString("prefix_id"),
                arch = obj.getString("arch"),
                graphics = obj.getString("graphics"),
                executable = obj.getString("executable"),
                workingDir = obj.getString("working_dir"),
                discImage = obj.optNullableString("disc_image"),
                args = obj.optStringList("args"),
                env = obj.optStringMap("env"),
                prefixEnvPaths = obj.optStringMap("prefix_env_paths"),
                stageFiles = stageFiles,
                writeFiles = writeFiles,
                registry = registry,
                preCommands = preCommands,
                display = DisplayPlan.fromJson(obj.getJSONObject("display")),
                presentation = obj.optJSONObject("presentation")
                    ?.let(PresentationPlan::fromJson)
                    ?: PresentationPlan(),
                surfaceBackend = surfaceBackend,
                useTurnip = obj.optBoolean("use_turnip", false),
                liveControls = obj.optJSONObject("live_controls")
                    ?.let(LiveControlsPlan::fromJson)
                    ?: LiveControlsPlan(),
                fontStampKey = obj.optStringOrDefault("font_stamp_key", ""),
                warnings = obj.optStringList("warnings"),
                missingRuntimeDlls = obj.optStringList("missing_runtime_dlls"),
            )
        }

        fun fromJson(json: String): LaunchPlan = fromJson(JSONObject(json))
    }
}

data class SettingOption(
    val value: String,
    val label: String,
) {
    fun toJson(): JSONObject = JSONObject().put("value", value).put("label", label)

    companion object {
        fun fromJson(obj: JSONObject): SettingOption = SettingOption(
            value = obj.getString("value"),
            label = obj.getString("label"),
        )
    }
}

data class SettingFieldSchema(
    val key: String,
    val group: String,
    val label: String,
    val fieldType: String,
    val options: List<SettingOption> = emptyList(),
    val defaultValue: Any? = null,
    val requiresRestart: Boolean = true,
    val description: String = "",
) {
    fun toJson(): JSONObject = JSONObject()
        .put("key", key)
        .put("group", group)
        .put("label", label)
        .put("field_type", fieldType)
        .put("options", JSONArray(options.map { it.toJson() }))
        .put("default_value", JSONObject.wrap(defaultValue) ?: JSONObject.NULL)
        .put("requires_restart", requiresRestart)
        .put("description", description)

    companion object {
        fun fromJson(obj: JSONObject): SettingFieldSchema {
            val optArr = obj.optJSONArray("options")
            val options = if (optArr == null) {
                emptyList()
            } else {
                List(optArr.length()) { SettingOption.fromJson(optArr.getJSONObject(it)) }
            }
            val defaultVal = if (!obj.has("default_value") || obj.isNull("default_value")) {
                null
            } else {
                obj.get("default_value")
            }
            return SettingFieldSchema(
                key = obj.getString("key"),
                group = obj.getString("group"),
                label = obj.getString("label"),
                fieldType = obj.getString("field_type"),
                options = options,
                defaultValue = defaultVal,
                requiresRestart = obj.optBoolean("requires_restart", true),
                description = obj.optStringOrDefault("description", ""),
            )
        }
    }
}

data class SettingsSchema(
    val schemaVersion: Int,
    val fields: List<SettingFieldSchema>,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("schema_version", schemaVersion)
        .put("fields", JSONArray(fields.map { it.toJson() }))

    companion object {
        fun fromJson(obj: JSONObject): SettingsSchema {
            val arr = obj.optJSONArray("fields")
            val fields = if (arr == null) {
                emptyList()
            } else {
                List(arr.length()) { SettingFieldSchema.fromJson(arr.getJSONObject(it)) }
            }
            return SettingsSchema(
                schemaVersion = obj.optInt("schema_version", PROFILE_SCHEMA_VERSION),
                fields = fields,
            )
        }

        fun fromJson(json: String): SettingsSchema = fromJson(JSONObject(json))
    }
}

/**
 * Runtime-adjustable settings applied to an active game session without restarting Wine.
 *
 * @property frameRateCap Target FPS limit (`0` for unlimited, `15..120` for a cap, `null` unchanged).
 * @property scaling Host viewport scaling mode (`null` unchanged).
 * @property touchMode Touchscreen pointer mapping mode (`null` unchanged).
 * @property fastForwardMode Visual novel fast-forward trigger mode (`null` unchanged).
 * @property upscaler Presentation upscaler (`null` unchanged).
 * @property damageOverlay Show dirty tiles for debugging (`null` unchanged).
 * @property frameDedup Skip duplicate frames (`null` unchanged).
 */
data class LiveSettingsPatch(
    val frameRateCap: Int? = null,
    val scaling: ScalingMode? = null,
    val touchMode: TouchMode? = null,
    val fastForwardMode: FastForwardMode? = null,
    val upscaler: UpscalerMode? = null,
    val damageOverlay: Boolean? = null,
    val frameDedup: Boolean? = null,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("frame_rate_cap", frameRateCap ?: JSONObject.NULL)
        .put("scaling", scaling?.wire ?: JSONObject.NULL)
        .put("touch_mode", touchMode?.wire ?: JSONObject.NULL)
        .put("fast_forward_mode", fastForwardMode?.wire ?: JSONObject.NULL)
        .put("upscaler", upscaler?.wire ?: JSONObject.NULL)
        .put("damage_overlay", damageOverlay ?: JSONObject.NULL)
        .put("frame_dedup", frameDedup ?: JSONObject.NULL)

    companion object {
        fun fromJson(obj: JSONObject): LiveSettingsPatch = LiveSettingsPatch(
            frameRateCap = obj.optNullableInt("frame_rate_cap"),
            scaling = obj.optNullableString("scaling")?.let(ScalingMode::fromWire),
            touchMode = obj.optNullableString("touch_mode")?.let(TouchMode::fromWire),
            fastForwardMode = obj.optNullableString("fast_forward_mode")?.let(FastForwardMode::fromWire),
            upscaler = obj.optNullableString("upscaler")?.let(UpscalerMode::fromWire),
            damageOverlay = obj.optNullableBoolean("damage_overlay"),
            frameDedup = obj.optNullableBoolean("frame_dedup"),
        )

        fun fromJson(json: String): LiveSettingsPatch = fromJson(JSONObject(json))
    }
}

data class SessionDiagnostics(
    val missingRuntimeDlls: List<String> = emptyList(),
    val presenterDiagnostic: JSONObject? = null,
) {
    // Keep the original constructor and copy signatures for existing Kotlin clients.
    private var payload = JSONObject()
    val events: JSONArray get() = payload.optJSONArray("events") ?: JSONArray()
    val audioSamples: Long? get() = payload.optLong("audio_samples", -1).takeIf { it >= 0 }
    val audioUnderruns: Long? get() = payload.optLong("audio_underruns", -1).takeIf { it >= 0 }
    val primaryId: Long? get() = if (payload.isNull("primary_id")) null else payload.optLong("primary_id")
    val primary: JSONObject? get() = primaryId?.let { id ->
        (0 until events.length()).mapNotNull { events.optJSONObject(it) }.firstOrNull { it.optLong("id") == id }
    }

    fun toJson(): JSONObject = JSONObject(payload.toString())
        .put("missing_runtime_dlls", listToJson(missingRuntimeDlls))
        .put("presenter_diagnostic", presenterDiagnostic ?: JSONObject.NULL)

    companion object {
        fun fromJson(obj: JSONObject) = SessionDiagnostics(
            obj.optStringList("missing_runtime_dlls"),
            obj.optJSONObject("presenter_diagnostic"),
        ).also { it.payload = obj }
    }
}

sealed class GameState {
    open val diagnostics: SessionDiagnostics? get() = null
    object Idle : GameState()
    data class Preparing(val message: String) : GameState()
    data class Running(
        val title: String,
        val plan: LaunchPlan,
        val winePid: Int,
        val socketPath: String,
    ) : GameState()
    data class Exited(
        val title: String,
        val exitCode: Int?,
        val abnormal: Boolean,
        val summary: String,
        val logDir: File?,
        override val diagnostics: SessionDiagnostics? = null,
    ) : GameState()
    data class Failed(
        val title: String,
        val error: String,
        val logDir: File?,
        override val diagnostics: SessionDiagnostics? = null,
    ) : GameState()

    fun toJson(): JSONObject = when (this) {
        Idle -> JSONObject().put("type", "idle")
        is Preparing -> JSONObject().put("type", "preparing").put("message", message)
        is Running -> JSONObject().put("type", "running").put("title", title)
            .put("plan", plan.toJson()).put("wine_pid", winePid).put("socket_path", socketPath)
        is Exited -> JSONObject().put("type", "exited").put("title", title)
            .put("exit_code", exitCode ?: JSONObject.NULL).put("abnormal", abnormal)
            .put("summary", summary).put("log_dir", logDir?.path ?: JSONObject.NULL)
        is Failed -> JSONObject().put("type", "failed").put("title", title)
            .put("error", error).put("log_dir", logDir?.path ?: JSONObject.NULL)
    }.apply { diagnostics?.let { put("diagnostics", it.toJson()) } }
}
