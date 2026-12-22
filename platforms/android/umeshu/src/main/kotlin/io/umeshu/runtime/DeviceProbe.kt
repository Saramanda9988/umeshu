package io.umeshu.runtime

import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Build
import android.system.Os
import android.system.OsConstants
import android.view.Display
import android.view.WindowManager
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.RandomAccessFile
import java.nio.file.Files

internal class StagedRuntime(
    private val context: Context,
    config: UmeshuRuntimeConfig = UmeshuRuntimeConfig.default(context),
) {
    val nativeDir = config.nativeLibraryDir
    val wineDir = config.wineDir
    val fexDir = config.fexDir
    val turnipDir = config.turnipDir
    val runtimeDir = config.runtimeDir
    val fontsDir = config.fontsDir
    private val roots = listOf(fexDir, nativeDir, wineDir, turnipDir)
    val allFiles: List<File> get() = files
    val wineAndroidPresent get() = driverPresent("wineandroid")
    val wineAAudioPresent get() = driverPresent("wineaaudio")
    val wineDsoundPresent get() = driverPresent("dsound")
    val wineDmoPresent get() = driverPresent("winedmo")
    val wineGstreamerPresent get() = driverPresent("winegstreamer")
    val ffmpegStaged get() = listOf("libavutil.so", "libavcodec.so", "libavformat.so").all { File(nativeDir, it).isFile }
    val umeshuAudioLib get() = File(nativeDir, "libumeshu_audio.so").takeIf { it.isFile }
    val umeshuMediaLib get() = File(nativeDir, "libumeshu_media.so").takeIf { it.isFile }
    val umeshuSyncLib get() = File(nativeDir, "libumeshu_sync.so").takeIf { it.isFile }
    val umeshuGlLib get() = File(nativeDir, "libumeshu_gl.so").takeIf { it.isFile }
    val mesaEglLib get() = listOf(nativeDir, turnipDir)
        .firstNotNullOfOrNull { File(it, "libEGL_mesa.so").takeIf(File::isFile) }
    val mesaGlDesktopLib get() = listOf(nativeDir, turnipDir)
        .firstNotNullOfOrNull { File(it, "libGL.so").takeIf(File::isFile) }
    val mesaGalliumDriLib get() = listOf(nativeDir, turnipDir).firstNotNullOfOrNull { dir ->
        listOf("libgallium_dri.so", "zink_dri.so").map { File(dir, it) }.firstOrNull(File::isFile)
    }
    val mesaZinkStaged get() = mesaEglLib != null && mesaGalliumDriLib != null

    private fun driverPresent(name: String): Boolean = File(nativeDir, "libwine_$name.so").isFile ||
        wineDir.walkTopDown().onEnter { !Files.isSymbolicLink(it.toPath()) }.any { it.name == "$name.so" && it.isFile }

    private fun extractAsset(asset: String, target: File): File? {
        val input = try { context.assets.open(asset) } catch (_: java.io.FileNotFoundException) { return null }
        return input.use {
            val dir = requireNotNull(target.parentFile)
            check(dir.isDirectory || dir.mkdirs() || dir.isDirectory) { "Cannot create $dir" }
            val temp = File.createTempFile(".asset-", null, dir)
            try {
                temp.outputStream().use { output -> input.copyTo(output) }
                Os.rename(temp.path, target.path)
                target
            } finally { temp.delete() }
        }
    }

    fun ensureGdiProbe(arch: String): File? {
        require(arch == "x86" || arch == "x64") { "Unsupported probe architecture $arch" }
        val name = "gdi_probe_$arch.exe"
        val target = File(runtimeDir, "probes/$name")
        return extractAsset("probes/$name", target) ?: target.takeIf { it.isFile }
            ?: File(runtimeDir.parentFile, "runtime-probes/$name").takeIf { it.isFile }
    }

    fun findCncDdraw(): File? {
        val target = File(runtimeDir, "ddraw.dll")
        if (target.isFile) return target
        val builtins = File(wineDir, "lib/wine")
        val excluded = listOf(builtins, File(runtimeDir, "probes"), File(runtimeDir, "dxvk"), File(runtimeDir, "midi"))
        return sequenceOf(runtimeDir, wineDir).flatMap { dir ->
            dir.walkTopDown().onEnter { it !in excluded && !Files.isSymbolicLink(it.toPath()) }
        }.firstOrNull { it.name.equals("ddraw.dll", ignoreCase = true) && it.isFile }
    }

    fun ensureCncDdraw(): File? = findCncDdraw() ?: extractAsset("runtime/ddraw.dll", File(runtimeDir, "ddraw.dll"))

    fun ensureMidiSoundfont(): File? {
        val midiDir = File(runtimeDir, "midi")
        val primary = File(midiDir, "TimGM6mb.sf2")
        return listOf(
            primary,
            File(midiDir, "2.312/FluidR3Mono_GM.sf3"),
            File(midiDir, "FluidR3Mono_GM.sf3"),
        ).firstOrNull { it.isFile }
            ?: extractAsset("runtime/midi/TimGM6mb.sf2", primary)
    }

    fun ensureDxvk(arch: String): Map<String, File> {
        val (dir, names) = when (arch) {
            "x86", "x32" -> "x32" to DXVK_DLLS
            "x86-native", "x32-native" -> "x32-native" to DXVK_NATIVE_PROXY_DLLS
            "x64" -> "x64" to DXVK_DLLS
            else -> throw IllegalArgumentException("Unsupported DXVK architecture $arch")
        }
        val targetDir = File(runtimeDir, "dxvk/$dir")
        val dlls = linkedMapOf<String, File>()
        for (name in names) {
            val target = File(targetDir, name)
            val file = if (target.isFile) target else extractAsset("runtime/dxvk/$dir/$name", target)
            if (file != null && file.isFile) dlls[name] = file
        }
        return dlls
    }

    companion object {
        val DXVK_CORE_DLLS = listOf("d3d9.dll", "d3d11.dll", "dxgi.dll")
        val DXVK_NATIVE_REQUIRED_DLLS = listOf("dxgi.dll", "d3d11.dll")
        val DXVK_NATIVE_OPTIONAL_DLLS = listOf(
            "d3d10core.dll",
            "d3d10.dll",
            "d3d10_1.dll",
            "d3d9.dll",
            "d3d8.dll",
        )
        val DXVK_NATIVE_PROXY_DLLS = DXVK_NATIVE_REQUIRED_DLLS + DXVK_NATIVE_OPTIONAL_DLLS
        val DXVK_DLLS = DXVK_CORE_DLLS
    }

    val files by lazy {
        roots.flatMap { root ->
            root.walkTopDown().onEnter { !Files.isSymbolicLink(it.toPath()) }.filter { it.isFile }.toList()
        }
    }
    fun find(vararg names: String): File? = names.firstNotNullOfOrNull { name ->
        File(fexDir, name).takeIf { it.name == name && it.isFile } ?: files.find { it.name == name }
    }
    private fun launcher(vararg names: String): File? = listOf(nativeDir, File(wineDir, "bin")).firstNotNullOfOrNull { dir ->
        names.map { File(dir, it) }.firstOrNull { it.isFile }
    }
    val wine = launcher("wine", "libwine_unix.so", "libwine.so")
    val wineserver = launcher("wineserver", "libwineserver.so")
    val wineVulkanUnix = File(nativeDir, "libwine_winevulkan.so").takeIf { it.isFile }
    val dxvkNativeUnix = File(nativeDir, "libwine_dxvk_native.so").takeIf { it.isFile }
    val dxvkNativeCorePresent get() =
        File(nativeDir, "libdxvk_dxgi.so").isFile && File(nativeDir, "libdxvk_d3d11.so").isFile
    val dxvkNativeD3d10Present get() = File(nativeDir, "libdxvk_d3d10core.so").isFile
    val dxvkNativeD3d9Present get() = File(nativeDir, "libdxvk_d3d9.so").isFile
    val dxvkNativeD3d8Present get() = File(nativeDir, "libdxvk_d3d8.so").isFile
    val dxvkNativeBridgePe = File(wineDir, "lib/wine/i386-windows/dxvk_native.dll").takeIf { it.isFile }
    val dxvkX86NativeReady get() =
        dxvkNativeUnix != null &&
            dxvkNativeCorePresent &&
            dxvkNativeBridgePe != null &&
            runCatching { ensureDxvk("x32-native").keys.containsAll(DXVK_NATIVE_REQUIRED_DLLS) }.getOrDefault(false)
    val turnip = listOf(turnipDir, nativeDir).firstNotNullOfOrNull { dir ->
        listOf("libvulkan_freedreno.so", "libvulkan_turnip.so").map { File(dir, it) }.firstOrNull { it.isFile }
    }
    val vkLoader = File(nativeDir, "libumeshu_vk_loader.so").takeIf { it.isFile }
}

object DeviceProbe {
    private val systemFontCandidates = listOf(
        "NotoSansCJK-Regular.ttc",
        "NotoSerifCJK-Regular.ttc",
        "DroidSansFallback.ttf",
        "Roboto-Regular.ttf",
    )
    private val fontExtensions = setOf("ttf", "otf", "ttc")

    private fun probeVulkanJson(path: String?): JSONObject = try {
        JSONObject(UmeshuHostBridge.nativeProbeVulkan(path))
    } catch (e: Exception) {
        JSONObject().put("error", e.toString())
    }

    private fun parseVulkanCaps(raw: JSONObject?): VulkanCaps? {
        if (raw == null || !raw.optBoolean("available", false)) return null
        val apiVersion = raw.optLong("apiVersion", 0L).let { if (it < 0L) it and 0xffffffffL else it }
        val driverVersion = raw.optLong("driverVersion", 0L).let { if (it < 0L) it and 0xffffffffL else it }
        return VulkanCaps(
            deviceName = raw.optString("deviceName", ""),
            apiVersion = apiVersion,
            driverVersion = driverVersion,
            shaderInt64 = raw.optBoolean("shaderInt64", false),
            externalMemoryAhb = raw.optBoolean("hasExternalMemoryAhb", false),
        )
    }

    @JvmOverloads
    fun collect(context: Context, config: UmeshuRuntimeConfig = UmeshuRuntimeConfig.default(context)): JSONObject {
        RuntimeComponentManager(context, config).ensureBundledRuntimeInstalled()
        val staged = StagedRuntime(context, config)
        val system = probeVulkanJson(null)
        val pageSize = runCatching { Os.sysconf(OsConstants._SC_PAGESIZE) }.getOrDefault(-1L)
        return JSONObject().apply {
            put("manufacturer", Build.MANUFACTURER)
            put("model", Build.MODEL)
            put("socManufacturer", Build.SOC_MANUFACTURER)
            put("socModel", Build.SOC_MODEL)
            put("gpu", system.optString("deviceName"))
            put("vulkan", system)
            put("turnipVulkan", staged.turnip?.let { probeVulkanJson(it.path) } ?: JSONObject.NULL)
            put("apiLevel", Build.VERSION.SDK_INT)
            put("pageSize", if (pageSize > 0) pageSize else UmeshuHostBridge.nativeGetPageSize())
            put("abis", JSONArray(Build.SUPPORTED_ABIS.toList()))
            put("nativeLibraryDir", staged.nativeDir.path)
            put("stagedFiles", JSONArray(staged.files.map { it.path }.sorted()))
            put("ndkVersion", "27.2.12479018")
            put("wineAndroidPresent", staged.wineAndroidPresent)
            put("wineAAudioPresent", staged.wineAAudioPresent)
            put("wineDsoundPresent", staged.wineDsoundPresent)
            put("wineDmoPresent", staged.wineDmoPresent)
            put("wineGstreamerPresent", staged.wineGstreamerPresent)
            put("ffmpegStaged", staged.ffmpegStaged)
            put("umeshuAudioStaged", staged.umeshuAudioLib != null && staged.wineDsoundPresent)
            put("umeshuMediaStaged", staged.umeshuMediaLib != null && staged.wineGstreamerPresent)
            put("umeshuSyncStaged", staged.umeshuSyncLib != null)
            put("umeshuGlStaged", staged.umeshuGlLib != null)
            put("mesaZinkStaged", staged.mesaZinkStaged)
            put("cncDdrawStaged", runCatching { staged.ensureCncDdraw() != null }.getOrDefault(false))
            val nativeProxies = runCatching { staged.ensureDxvk("x32-native").keys }.getOrDefault(emptySet())
            val nativeReady = staged.dxvkNativeUnix != null &&
                staged.dxvkNativeCorePresent &&
                staged.dxvkNativeBridgePe != null &&
                nativeProxies.containsAll(StagedRuntime.DXVK_NATIVE_REQUIRED_DLLS)
            put("dxvkX86Staged", runCatching { staged.ensureDxvk("x86").keys.containsAll(StagedRuntime.DXVK_CORE_DLLS) }.getOrDefault(false))
            put("dxvkX86NativeStaged", nativeReady)
            put(
                "dxvkX86NativeD3d10Staged",
                nativeReady && staged.dxvkNativeD3d10Present &&
                    nativeProxies.containsAll(listOf("d3d10core.dll", "d3d10.dll", "d3d10_1.dll")),
            )
            put("dxvkX86NativeD3d9Staged", nativeReady && staged.dxvkNativeD3d9Present && "d3d9.dll" in nativeProxies)
            put("dxvkX86NativeD3d8Staged", nativeReady && staged.dxvkNativeD3d8Present && "d3d8.dll" in nativeProxies)
            put("dxvkX64Staged", runCatching { staged.ensureDxvk("x64").keys.containsAll(StagedRuntime.DXVK_CORE_DLLS) }.getOrDefault(false))
            put("turnipStaged", staged.turnip != null)
            put("vkLoaderStaged", staged.vkLoader != null)
            put("wineVulkanUnixStaged", staged.wineVulkanUnix != null)
            put("nativeVulkanStackReady", staged.wineVulkanUnix != null && staged.vkLoader != null && staged.turnip != null)
        }
    }

    @JvmOverloads
    fun collectDeviceCaps(context: Context, config: UmeshuRuntimeConfig = UmeshuRuntimeConfig.default(context)): DeviceCaps {
        RuntimeComponentManager(context, config).ensureBundledRuntimeInstalled()
        val staged = StagedRuntime(context, config)
        val systemJson = probeVulkanJson(null)
        val turnipJson = staged.turnip?.let { probeVulkanJson(it.path) }
        val primaryAbi = Build.SUPPORTED_ABIS.firstOrNull().orEmpty()
        val hostArch = if (primaryAbi.equals("x86_64", ignoreCase = true)) "x86_64" else "aarch64"
        val sysPage = runCatching { Os.sysconf(OsConstants._SC_PAGESIZE) }.getOrDefault(-1L)
        val pageSize = if (sysPage > 0L) sysPage else UmeshuHostBridge.nativeGetPageSize().coerceAtLeast(4096L)
        val kgslAccessible = File("/dev/kgsl-3d0").let { it.canRead() && it.canWrite() }

        val bounds = runCatching {
            context.getSystemService(WindowManager::class.java)?.maximumWindowMetrics?.bounds
        }.getOrNull()
        val metrics = context.resources.displayMetrics
        val widthPx = if (bounds != null && bounds.width() > 0) bounds.width() else metrics.widthPixels
        val heightPx = if (bounds != null && bounds.height() > 0) bounds.height() else metrics.heightPixels
        val rawRefreshHz = runCatching { context.display?.refreshRate }.getOrNull()
            ?: runCatching {
                context.getSystemService(DisplayManager::class.java)
                    ?.getDisplay(Display.DEFAULT_DISPLAY)
                    ?.refreshRate
            }.getOrNull()
            ?: 60f
        val validRefreshHz = if (rawRefreshHz.isFinite() && rawRefreshHz > 0f) rawRefreshHz else 60f
        val refreshMhz = (validRefreshHz * 1000f).toInt().coerceAtLeast(30_000)

        val components = AvailableComponents(
            wineAndroid = staged.wineAndroidPresent,
            wineAAudio = staged.wineAAudioPresent,
            cncDdraw = runCatching { staged.ensureCncDdraw() != null }.getOrDefault(false),
            dxvkX86 = runCatching { staged.ensureDxvk("x86").keys.containsAll(StagedRuntime.DXVK_CORE_DLLS) }.getOrDefault(false),
            dxvkX86Native = staged.dxvkX86NativeReady,
            dxvkX64 = runCatching { staged.ensureDxvk("x64").keys.containsAll(StagedRuntime.DXVK_CORE_DLLS) }.getOrDefault(false),
            turnip = staged.turnip != null,
            wineVulkan = staged.wineVulkanUnix != null,
            vkLoader = staged.vkLoader != null,
            openglNative = staged.umeshuGlLib != null,
            mesaZink = staged.mesaZinkStaged,
            fexWow64 = staged.find("libwow64fex.dll") != null,
            fexArm64ec = staged.find("libarm64ecfex.dll") != null,
        )

        return DeviceCaps(
            schemaVersion = LAUNCH_SCHEMA_VERSION,
            platform = "android",
            hostArch = hostArch,
            socModel = Build.SOC_MODEL.orEmpty(),
            gpu = systemJson.optString("deviceName", ""),
            apiLevel = Build.VERSION.SDK_INT,
            pageSize = pageSize,
            kgslAccessible = kgslAccessible,
            display = DisplayCaps(
                widthPx = widthPx,
                heightPx = heightPx,
                refreshMhz = refreshMhz,
                densityDpi = metrics.densityDpi,
            ),
            availableComponents = components,
            systemVulkan = parseVulkanCaps(systemJson),
            turnipVulkan = parseVulkanCaps(turnipJson),
            systemFonts = collectSystemFonts(staged),
        )
    }

    private fun collectSystemFonts(staged: StagedRuntime): List<SystemFontInfo> {
        val seen = linkedSetOf<String>()
        val result = mutableListOf<SystemFontInfo>()
        fun addFont(file: File) {
            if (!file.isFile || !file.canRead()) return
            if (!seen.add(file.path)) return
            result.add(
                SystemFontInfo(
                    path = file.path,
                    fileName = file.name,
                    families = fontFamilies(file),
                    isLatinFallback = file.name.equals("Roboto-Regular.ttf", ignoreCase = true),
                )
            )
        }
        val systemFontsDir = File("/system/fonts")
        for (name in systemFontCandidates) {
            addFont(File(systemFontsDir, name))
        }
        if (staged.fontsDir.isDirectory) {
            staged.fontsDir.walkTopDown()
                .filter { it.isFile && it.extension.lowercase() in fontExtensions }
                .sortedBy { it.path }
                .forEach(::addFont)
        }
        return result
    }

    // Read Unicode family names of all faces in an OpenType font or TTC collection.
    private fun fontFamilies(file: File): List<String> = runCatching {
        val result = linkedSetOf<String>()
        RandomAccessFile(file, "r").use { font ->
            val faces = if (font.readInt() == 0x74746366) { // ttcf
                font.seek(8)
                val count = font.readInt().coerceIn(0, 64)
                List(count) { font.readInt().toLong() and 0xffffffffL }
            } else {
                listOf(0L)
            }
            for (face in faces) {
                font.seek(face + 4)
                val tables = font.readUnsignedShort()
                for (i in 0 until tables) {
                    font.seek(face + 12 + 16L * i)
                    if (font.readInt() != 0x6e616d65) continue // name
                    font.readInt()
                    val table = font.readInt().toLong() and 0xffffffffL
                    font.seek(table + 2)
                    val count = font.readUnsignedShort()
                    val strings = table + font.readUnsignedShort()
                    var fallback: String? = null
                    var english: String? = null
                    for (j in 0 until count) {
                        font.seek(table + 6 + 12L * j)
                        val platform = font.readUnsignedShort()
                        font.skipBytes(2) // encodingID
                        val lang = font.readUnsignedShort()
                        val name = font.readUnsignedShort()
                        val length = font.readUnsignedShort()
                        val offset = font.readUnsignedShort()
                        if (name == 1 && platform in listOf(0, 3) && length in 2..512) {
                            font.seek(strings + offset)
                            val bytes = ByteArray(length).also(font::readFully)
                            val value = String(bytes, Charsets.UTF_16BE)
                                .takeIf { it.isNotBlank() && it.none(Char::isISOControl) }
                            if (value != null) {
                                if (platform == 3 && lang == 0x0409) {
                                    english = value
                                    break
                                }
                                if (fallback == null) fallback = value
                            }
                        }
                    }
                    (english ?: fallback)?.let(result::add)
                    break
                }
            }
        }
        result.toList()
    }.getOrDefault(emptyList())
}
