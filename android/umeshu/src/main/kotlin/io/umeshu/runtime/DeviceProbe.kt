package io.umeshu.runtime

import android.content.Context
import android.os.Build
import android.system.Os
import android.system.OsConstants
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

internal class StagedRuntime(context: Context) {
    val nativeDir = File(context.applicationInfo.nativeLibraryDir)
    val wineDir = File(context.filesDir, "wine")
    private val roots = listOf(nativeDir, wineDir, File(context.filesDir, "fex"), File(context.filesDir, "turnip"))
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
        }
    }
}
