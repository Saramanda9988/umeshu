package io.umeshu.runtime

import org.json.JSONArray
import org.json.JSONObject
import java.io.File

data class DllOverride(val dll: String, val mode: String)

data class GameProfile(
    val gameDir: File,
    val executable: String,
    val arch: String,
    val engine: String,
    val locale: String,
    val wineLcAll: String,
    val codepage: Int,
    val graphics: String,
    val dllOverrides: List<DllOverride>,
    val winedlloverrides: String,
    val extraArgs: List<String>,
    val fexTsoEnabled: Boolean,
    val busyWaitThrottle: Boolean,
    val preferTurnipDriver: Boolean,
) {
    val executableFile: File get() = File(gameDir, executable)

    fun toJson() = JSONObject().apply {
        put("executable", executable)
        put("arch", arch)
        put("engine", engine)
        put("locale", locale)
        put("wine_lc_all", wineLcAll)
        put("codepage", codepage)
        put("graphics", graphics)
        put("dll_overrides", JSONArray(dllOverrides.map { JSONObject().put("dll", it.dll).put("mode", it.mode) }))
        put("winedlloverrides", winedlloverrides)
        put("extra_args", JSONArray(extraArgs))
        put("fex_tso_enabled", fexTsoEnabled)
        put("busy_wait_throttle", busyWaitThrottle)
        put("prefer_turnip_driver", preferTurnipDriver)
    }

    fun summary() = "$arch · $engine · $locale · $graphics"

    companion object {
        fun fromJson(gameDir: File, json: String): GameProfile {
            val obj = JSONObject(json)
            val executable = obj.getString("executable")
            require(!obj.isNull("executable") && executable.isNotBlank() && !File(executable).isAbsolute &&
                ".." !in executable.split('/')) { "Expected a game-relative executable path" }
            val arch = obj.optString("arch", "x86")
            require(arch == "x86" || arch == "x64") { "Unsupported executable architecture $arch" }
            val overrides = obj.optJSONArray("dll_overrides") ?: JSONArray()
            val args = obj.optJSONArray("extra_args") ?: JSONArray()
            val locale = obj.optString("locale", "utf8")
            val (lcAll, codepage) = when (locale) {
                "zh_cn_gbk" -> "zh_CN.UTF-8" to 936
                "ja_jp_sjis" -> "ja_JP.UTF-8" to 932
                else -> "en_US.UTF-8" to 65001
            }
            val dlls = List(overrides.length()) { i ->
                val item = overrides.getJSONObject(i)
                DllOverride(item.getString("dll"), item.getString("mode"))
            }
            val wineOverrides = dlls.joinToString(";") { "${it.dll}=${if (it.mode == "native,builtin") "n,b" else it.mode}" }
            return GameProfile(gameDir, executable, arch, obj.optString("engine", "generic_windows"), locale,
                obj.optString("wine_lc_all", lcAll), obj.optInt("codepage", codepage),
                obj.optString("graphics", "gdi_dirty_surface"), dlls, obj.optString("winedlloverrides", wineOverrides),
                List(args.length()) { args.getString(it) }, obj.optBoolean("fex_tso_enabled", true),
                obj.optBoolean("busy_wait_throttle", false), obj.optBoolean("prefer_turnip_driver", false))
        }

        fun detect(gameDir: File): Result<GameProfile> = runCatching {
            require(gameDir.isDirectory) { "Select a game directory that exists: $gameDir" }
            val raw = UmeshuHostBridge.nativeDetectGameDir(gameDir.absolutePath)
                ?: error("No game profile found in $gameDir. Check that the directory contains a readable x86 or x64 Windows executable.")
            try {
                fromJson(gameDir, raw)
            } catch (e: Exception) {
                throw IllegalArgumentException("Cannot read the detected profile for $gameDir. Check the runtime version: ${e.message}", e)
            }
        }

        fun forProbe(exeFile: File, arch: String, extraArgs: List<String> = emptyList()): GameProfile {
            require(arch == "x86" || arch == "x64") { "Unsupported probe architecture $arch" }
            return GameProfile(requireNotNull(exeFile.absoluteFile.parentFile), exeFile.name, arch, "generic_windows",
                "utf8", "en_US.UTF-8", 65001, "gdi_dirty_surface", emptyList(), "", extraArgs, true, false, false)
        }
    }
}
