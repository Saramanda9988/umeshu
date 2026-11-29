package io.umeshu.runtime

import android.content.Context
import android.os.Build
import android.system.Os
import android.system.OsConstants
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

internal class StagedRuntime(private val context: Context) {
    val nativeDir = File(context.applicationInfo.nativeLibraryDir)
    val wineDir = File(context.filesDir, "wine")
    val fexDir = File(context.filesDir, "fex")
    val turnipDir = File(context.filesDir, "turnip")
    val runtimeDir = File(context.filesDir, "runtime")
    val fontsDir = File(context.filesDir, "fonts")
    private val roots = listOf(nativeDir, wineDir, fexDir, turnipDir)
    val allFiles: List<File> get() = files
    val wineAndroidPresent get() = driverPresent("wineandroid")
    val wineAAudioPresent get() = driverPresent("wineaaudio")

    private fun driverPresent(name: String): Boolean = File(nativeDir, "libwine_$name.so").isFile ||
        wineDir.walkTopDown().any { it.name == "$name.so" && it.isFile }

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
        return extractAsset("probes/$name", target) ?: listOf(target, File(context.filesDir, "runtime-probes/$name"))
            .firstOrNull { it.isFile }
    }

    fun ensureCncDdraw(): File? {
        val target = File(runtimeDir, "ddraw.dll")
        if (target.isFile) return target
        val builtins = File(wineDir, "lib/wine")
        return sequenceOf(runtimeDir, wineDir).flatMap { dir -> dir.walkTopDown().onEnter { it != builtins } }
            .firstOrNull { it.name.equals("ddraw.dll", ignoreCase = true) && it.isFile }
            ?: extractAsset("runtime/ddraw.dll", target)
    }

    fun ensureDxvk(arch: String): Map<String, File> {
        val dir = when (arch) {
            "x86", "x32" -> "x32"
            "x64" -> "x64"
            else -> throw IllegalArgumentException("Unsupported DXVK architecture $arch")
        }
        val targetDir = File(runtimeDir, "dxvk/$dir")
        val dlls = linkedMapOf<String, File>()
        for (name in DXVK_DLLS) {
            val target = File(targetDir, name)
            val file = if (target.isFile) target else extractAsset("runtime/dxvk/$dir/$name", target)
            if (file != null && file.isFile) dlls[name] = file
        }
        return dlls
    }

    companion object {
        val DXVK_CORE_DLLS = listOf("d3d9.dll", "d3d11.dll", "dxgi.dll")
        val DXVK_DLLS = DXVK_CORE_DLLS + "d3d10core.dll"
    }

    val files by lazy { roots.flatMap { root -> root.walkTopDown().filter { it.isFile }.toList() } }
    fun find(vararg names: String): File? = names.firstNotNullOfOrNull { name -> files.find { it.name == name } }
    private fun launcher(vararg names: String): File? = listOf(nativeDir, File(wineDir, "bin")).firstNotNullOfOrNull { dir ->
        names.map { File(dir, it) }.firstOrNull { it.isFile }
    }
    val wine = launcher("wine", "libwine_unix.so", "libwine.so")
    val wineserver = launcher("wineserver", "libwineserver.so")
    val turnip = listOf(nativeDir, File(context.filesDir, "turnip")).firstNotNullOfOrNull { dir ->
        listOf("libvulkan_freedreno.so", "libvulkan_turnip.so").map { File(dir, it) }.firstOrNull { it.isFile }
    }
    val vkLoader = File(nativeDir, "libumeshu_vk_loader.so").takeIf { it.isFile }
}

object DeviceProbe {
    fun collect(context: Context): JSONObject {
        val staged = StagedRuntime(context)
        fun vulkan(path: String?) = try {
            JSONObject(UmeshuHostBridge.nativeProbeVulkan(path))
        } catch (e: Exception) {
            JSONObject().put("error", e.toString())
        }
        val system = vulkan(null)
        val pageSize = runCatching { Os.sysconf(OsConstants._SC_PAGESIZE) }.getOrDefault(-1L)
        return JSONObject().apply {
            put("manufacturer", Build.MANUFACTURER)
            put("model", Build.MODEL)
            put("socManufacturer", Build.SOC_MANUFACTURER)
            put("socModel", Build.SOC_MODEL)
            put("gpu", system.optString("deviceName"))
            put("vulkan", system)
            put("turnipVulkan", staged.turnip?.let { vulkan(it.path) } ?: JSONObject.NULL)
            put("apiLevel", Build.VERSION.SDK_INT)
            put("pageSize", if (pageSize > 0) pageSize else UmeshuHostBridge.nativeGetPageSize())
            put("abis", JSONArray(Build.SUPPORTED_ABIS.toList()))
            put("nativeLibraryDir", staged.nativeDir.path)
            put("stagedFiles", JSONArray(staged.files.map { it.path }.sorted()))
            put("ndkVersion", "27.2.12479018")
            put("wineAndroidPresent", staged.wineAndroidPresent)
            put("wineAAudioPresent", staged.wineAAudioPresent)
            put("cncDdrawStaged", runCatching { staged.ensureCncDdraw() != null }.getOrDefault(false))
            put("dxvkX86Staged", runCatching { staged.ensureDxvk("x86").keys.containsAll(StagedRuntime.DXVK_CORE_DLLS) }.getOrDefault(false))
            put("dxvkX64Staged", runCatching { staged.ensureDxvk("x64").keys.containsAll(StagedRuntime.DXVK_CORE_DLLS) }.getOrDefault(false))
            put("turnipStaged", staged.turnip != null)
            put("vkLoaderStaged", staged.vkLoader != null)
        }
    }
}
