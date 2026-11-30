package io.umeshu.runtime

import android.content.Context
import android.system.ErrnoException
import android.system.Os
import java.io.File
import java.io.RandomAccessFile
import java.nio.file.Files
import java.util.concurrent.TimeUnit

class PrefixManager(private val context: Context, private val checkCancelled: () -> Unit = {}) {
    private val staged get() = StagedRuntime(context)

    fun prefixDir(id: String): File {
        val name = id.replace(Regex("[^a-zA-Z0-9._-]"), "").takeUnless { it.isEmpty() || it == "." || it == ".." }
        return File(File(context.filesDir, "prefixes"), name ?: "default")
    }

    fun buildWineEnv(
        prefix: File,
        profile: GameProfile,
        socketPath: String? = null,
        extraDebug: String? = null,
        targetFps: Int = 60,
    ): Map<String, String> {
        val runtime = staged
        val modules = File(runtime.wineDir, "lib/wine")
        val overrides = linkedMapOf<String, String>()
        fun merge(spec: String) {
            for (entry in spec.split(';')) {
                if ('=' !in entry) continue
                for (name in entry.substringBefore('=').split(',')) {
                    if (name.isNotBlank()) overrides[name.trim().lowercase()] = entry.substringAfter('=').trim()
                }
            }
        }
        merge(profile.winedlloverrides)
        val disabled = listOf("mscoree", "mshtml", "winemenubuilder.exe")
        disabled.forEach(overrides::remove)
        if (profile.graphics == "cnc_ddraw" && runtime.ensureCncDdraw() != null) overrides["ddraw"] = "n,b"
        if (profile.graphics == "dxvk_vulkan") {
            val dxvkDlls = runtime.ensureDxvk(profile.arch)
            if (dxvkDlls.keys.containsAll(StagedRuntime.DXVK_CORE_DLLS)) {
                overrides["d3d9"] = "n,b"
                overrides["d3d11"] = "n,b"
                overrides["dxgi"] = "n,b"
                if ("d3d10core.dll" in dxvkDlls) overrides["d3d10core"] = "n,b"
            }
        }
        val wineOverrides = overrides.entries.map { (name, mode) -> "$name=$mode" } + "${disabled.joinToString(",")}=d"
        val dllPath = listOfNotNull(runtime.fexDir, runtime.find(translator(profile.arch))?.parentFile,
            modules, File(prefix, "umeshu-overrides").takeIf { it.isDirectory }).distinct()
        return buildMap {
            put("WINEPREFIX", prefix.path)
            put("WINESERVER", checkNotNull(runtime.wineserver) { "Stage the Wine server before launch" }.path)
            put("WINELOADER", checkNotNull(runtime.wine) { "Stage the Wine loader before launch" }.path)
            put("WINEUNIXLIBDIR", runtime.nativeDir.path)
            put("WINE_DLL_DIR", modules.path)
            put("WINE_DATA_DIR", File(runtime.wineDir, "share/wine").path)
            put("LD_LIBRARY_PATH", "${runtime.nativeDir}:${File(runtime.wineDir, "lib")}")
            put("WINEDLLPATH", dllPath.joinToString(":"))
            put("WINEDLLOVERRIDES", wineOverrides.joinToString(";"))
            put("TMPDIR", context.cacheDir.path)
            put("HOME", context.filesDir.path)
            put("LC_ALL", profile.wineLcAll)
            put("LANG", profile.wineLcAll)
            put("FEX_TSOENABLED", if (profile.fexTsoEnabled) "1" else "0")
            if (profile.arch == "x86") {
                // Emulate x87 with 64-bit precision to avoid expensive software 80-bit float
                // emulation in 32-bit visual novel engines and Lua scripts.
                put("FEX_X87REDUCEDPRECISION", "1")
            }
            put("WINEDEBUG", extraDebug ?: "-all,err+all")
            if (profile.graphics == "dxvk_vulkan") {
                put("DXVK_LOG_PATH", "none")
                put("DXVK_LOG_LEVEL", "warn")
                put("DXVK_CONFIG_FILE", File(prefix, "dxvk.conf").path)
                put("DXVK_STATE_CACHE_PATH", File(prefix, "dxvk-cache").path)
                val turnip = runtime.turnip
                val vkLoader = runtime.vkLoader
                if (turnip != null && vkLoader != null) {
                    put("UMESHU_VULKAN_LIBRARY", vkLoader.path)
                    put("UMESHU_VULKAN_DRIVER", turnip.path)
                    put("MESA_SHADER_CACHE_DIR", File(prefix, "mesa-cache").path)
                    val clampedFps = targetFps.coerceIn(15, 120)
                    put("UMESHU_TARGET_FPS", clampedFps.toString())
                    put("UMESHU_TARGET_FPS_FILE", targetFpsFile(prefix).path)
                    // Adreno 7xx needs both sysmem and noubwc: external AHBs are linear (ubwc=0),
                    // and internal DXVK offscreen render targets hit UBWC checkerboard artifacts
                    // during scene transitions if noubwc is omitted.
                    put("TU_DEBUG", "sysmem,noubwc")
                }
            }
            if (socketPath != null) put("UMESHU_HOST_SOCKET", socketPath)
        }
    }

    private fun translator(arch: String) = when (arch) {
        "x86" -> "libwow64fex.dll"
        "x64" -> "libarm64ecfex.dll"
        else -> error("Unsupported executable architecture $arch")
    }

    fun targetFpsFile(prefix: File): File = File(prefix, "umeshu-target-fps")

    fun writeTargetFps(prefix: File, targetFps: Int) {
        val clamped = targetFps.coerceIn(15, 120)
        runCatching {
            Files.createDirectories(prefix.toPath())
            val target = targetFpsFile(prefix)
            val temp = File.createTempFile(".fps-", null, prefix)
            try {
                temp.writeText("$clamped\n")
                Os.rename(temp.path, target.path)
            } finally {
                temp.delete()
            }
        }
    }

    fun updateTargetFps(prefix: File, profile: GameProfile?, targetFps: Int) {
        val clamped = targetFps.coerceIn(15, 120)
        writeTargetFps(prefix, clamped)
        if (profile != null && profile.graphics == "cnc_ddraw") {
            runCatching { configureCncDdraw(prefix, profile, clamped) }
        }
    }

    fun ensureReady(
        prefix: File,
        profile: GameProfile,
        logDir: File,
        targetFps: Int = 60,
        onProgress: (String) -> Unit = {},
    ): Result<Unit> = runCatching {
        val runtime = staged
        val required = translator(profile.arch)
        check(runtime.find(required) != null) { "Stage $required in ${runtime.fexDir}" }
        val env = buildWineEnv(prefix, profile, targetFps = targetFps)
        Files.createDirectories(prefix.toPath())
        Files.createDirectories(logDir.toPath())
        val stamp = File(prefix, ".umeshu-prefix-v2")
        val fontStamp = File(prefix, ".umeshu-fonts-v2")
        val expectedFontStamp = "2:${profile.locale}\n"
        val registry = File(prefix, "system.reg")
        val syswow64Kernel32 = File(prefix, "drive_c/windows/syswow64/kernel32.dll")
        val initialize = !stamp.isFile || !registry.isFile || (profile.arch == "x86" && !syswow64Kernel32.isFile)
        val system32 = File(prefix, "drive_c/windows/system32")
        fun installTranslators() {
            Files.createDirectories(system32.toPath())
            for ((source, name) in listOf("libwow64fex.dll" to "xtajit.dll", "libarm64ecfex.dll" to "xtajit64.dll")) {
                val dll = runtime.find(source) ?: continue
                val target = File(system32, name)
                if (initialize || !target.isFile || target.length() != dll.length()) copyDll(dll, target)
            }
        }
        if (initialize) {
            Files.deleteIfExists(stamp.toPath())
            Files.deleteIfExists(fontStamp.toPath())
            Files.deleteIfExists(File(prefix, ".update-timestamp").toPath())
            onProgress("Initializing Wine prefix")
            var fontsConfigured = false
            try {
                runCommand(listOf(env.getValue("WINESERVER"), "-p60"), env, prefix, File(logDir, "wineserver-init.log"), 10)
                // Stage FEX translators before wineboot so Wow64Install (syswow64\rundll32.exe)
                // can load xtajit.dll and populate drive_c/windows/syswow64.
                installTranslators()
                Files.createDirectories(File(prefix, "drive_c/windows/syswow64").toPath())
                runCommand(listOf(env.getValue("WINELOADER"), "wineboot", "--init"), env, prefix, File(logDir, "wineboot.log"), 90)
                // Wine 11 installs its own xtajit64.dll during wineboot.
                installTranslators()
                onProgress("Configuring fonts and drivers")
                fontsConfigured = configureFonts(prefix, profile, env, logDir)
            } finally { killWineServer(prefix, env) }
            check(registry.isFile) { "Wine did not create $registry. See $logDir/wineboot.log" }
            stamp.writeText("2\n")
            if (fontsConfigured) fontStamp.writeText(expectedFontStamp)
        } else {
            onProgress("Checking Wine translators")
            installTranslators()
            if (!fontStamp.isFile || runCatching { fontStamp.readText() }.getOrNull() != expectedFontStamp) {
                onProgress("Updating font configuration")
                try {
                    runCommand(listOf(env.getValue("WINESERVER"), "-p60"), env, prefix, File(logDir, "wineserver-fonts.log"), 10)
                    if (configureFonts(prefix, profile, env, logDir)) fontStamp.writeText(expectedFontStamp)
                } finally { killWineServer(prefix, env) }
            }
        }
        installGameFonts(prefix, profile.gameDir)
        configureCncDdraw(prefix, profile, targetFps)
        configureDxvk(prefix, profile, targetFps)
    }

    private fun copyDll(source: File, target: File) {
        val dir = requireNotNull(target.parentFile)
        Files.createDirectories(dir.toPath())
        val temp = File.createTempFile(".dll-", null, dir)
        try {
            source.inputStream().use { input -> temp.outputStream().use { input.copyTo(it) } }
            Os.rename(temp.path, target.path)
        } finally { temp.delete() }
    }

    private fun patchIniKey(content: String, key: String, value: String): String {
        val keyRegex = Regex("(?im)^(\\s*${Regex.escape(key)}\\s*=).*$")
        if (keyRegex.containsMatchIn(content)) {
            return content.replaceFirst(keyRegex, "$1$value")
        }
        return if (Regex("(?im)^\\s*\\[ddraw\\]\\s*$").containsMatchIn(content)) {
            content.replaceFirst(Regex("(?im)^(\\s*\\[ddraw\\]\\s*)$"), "$1\n$key=$value")
        } else {
            "$content\n[ddraw]\n$key=$value\n"
        }
    }

    private fun configureCncDdraw(prefix: File, profile: GameProfile, targetFps: Int) {
        if (profile.graphics != "cnc_ddraw") return
        val clampedFps = targetFps.coerceIn(15, 120)
        val dll = staged.ensureCncDdraw() ?: return
        val overridesDir = File(prefix, "umeshu-overrides")
        copyDll(dll, File(overridesDir, "ddraw.dll"))
        val syswow64Dir = File(prefix, "drive_c/windows/syswow64")
        if (profile.arch == "x86") copyDll(dll, File(syswow64Dir, "ddraw.dll"))
        // singlecpu=false is critical on big.LITTLE Android SoCs: cnc-ddraw's default singlecpu=true
        // pins the entire game process to CPU 0 (a slow LITTLE efficiency core).
        val defaultIni = "[ddraw]\nrenderer=gdi\nwindowed=true\nfullscreen=false\nborder=false\nmaintas=true\nvsync=false\nmaxfps=$clampedFps\nsinglecpu=false\n"
        val gameIni = File(profile.gameDir, "ddraw.ini")
        val rawIni = if (gameIni.isFile) {
            runCatching { gameIni.readText() }.getOrDefault(defaultIni)
        } else {
            runCatching { gameIni.writeText(defaultIni) }
            defaultIni
        }
        var iniContent = if (Regex("(?im)^\\s*singlecpu\\s*=").containsMatchIn(rawIni)) {
            rawIni
        } else {
            patchIniKey(rawIni, "singlecpu", "false")
        }
        iniContent = patchIniKey(iniContent, "maxfps", clampedFps.toString())
        if (iniContent != rawIni && gameIni.isFile) {
            runCatching { gameIni.writeText(iniContent) }
        }
        // cnc-ddraw loads ddraw.ini relative to ddraw.dll's directory (syswow64 or umeshu-overrides).
        File(overridesDir, "ddraw.ini").writeText(iniContent)
        if (profile.arch == "x86") File(syswow64Dir, "ddraw.ini").writeText(iniContent)
    }

    private fun configureDxvk(prefix: File, profile: GameProfile, targetFps: Int) {
        if (profile.graphics != "dxvk_vulkan") return
        val runtime = staged
        val overridesDir = File(prefix, "umeshu-overrides")
        val syswow64Dir = File(prefix, "drive_c/windows/syswow64")
        val system32Dir = File(prefix, "drive_c/windows/system32")
        fun stageSet(dlls: Map<String, File>, windowsDir: File, copyToOverrides: Boolean) {
            for ((name, source) in dlls) {
                val winTarget = File(windowsDir, name)
                if (!winTarget.isFile || winTarget.length() != source.length()) copyDll(source, winTarget)
                if (copyToOverrides) {
                    val overrideTarget = File(overridesDir, name)
                    if (!overrideTarget.isFile || overrideTarget.length() != source.length()) copyDll(source, overrideTarget)
                }
            }
        }
        stageSet(runtime.ensureDxvk("x86"), syswow64Dir, profile.arch == "x86")
        stageSet(runtime.ensureDxvk("x64"), system32Dir, profile.arch == "x64")
        Files.createDirectories(File(prefix, "dxvk-cache").toPath())
        Files.createDirectories(File(prefix, "mesa-cache").toPath())
        writeTargetFps(prefix, targetFps)
        val dxvkConf = File(prefix, "dxvk.conf")
        val legacyV1 = "d3d9.maxFrameRate = 60\ndxgi.maxFrameRate = 60\n"
        // Disable DXVK's x86 FpsLimiter (whose Sleep::sleep busy-waits 4ms + duration/6 per frame
        // inside FEX JIT); frame pacing is handled natively in libumeshu_vk_loader.so via
        // clock_nanosleep with 0% spin-wait.
        val managedV2 = "# umeshu-managed-v2\nd3d9.maxFrameRate = 0\ndxgi.maxFrameRate = 0\ndxvk.latencySleep = False\n"
        val existing = if (dxvkConf.isFile) runCatching { dxvkConf.readText() }.getOrNull() else null
        if (existing == null || existing == legacyV1) {
            dxvkConf.writeText(managedV2)
        }
    }

    private fun windowsFontsDir(prefix: File): File {
        val windows = File(prefix, "drive_c/windows")
        val fonts = windows.listFiles()?.firstOrNull { it.isDirectory && it.name.equals("Fonts", ignoreCase = true) }
            ?: File(windows, "Fonts")
        Files.createDirectories(fonts.toPath())
        return fonts
    }

    private fun installGameFonts(prefix: File, gameDir: File) {
        if (!gameDir.isDirectory) return
        val fonts = windowsFontsDir(prefix)
        val extensions = setOf("ttf", "otf", "ttc")
        val discovered = gameDir.walkTopDown().maxDepth(2)
            .filter { it.isFile && !Files.isSymbolicLink(it.toPath()) && it.extension.lowercase() in extensions }
            .sortedWith(compareBy<File> { it.relativeTo(gameDir).path.count { ch -> ch == File.separatorChar } }.thenBy { it.path })
            .toList()
        val seenNames = hashSetOf<String>()
        val installed = hashSetOf<String>()
        var index = 0
        for (source in discovered) {
            if (!seenNames.add(source.name.lowercase())) continue
            val stem = source.nameWithoutExtension
                .replace(Regex("[^a-zA-Z0-9._-]+"), "_")
                .trim('_')
                .take(40)
                .ifBlank { "font" }
            val targetName = "umeshu_game_${index++}_${stem}.${source.extension.lowercase()}"
            val target = File(fonts, targetName)
            installed.add(targetName)
            runCatching {
                val linked = if (Files.isSymbolicLink(target.toPath())) {
                    runCatching { Os.readlink(target.path) == source.path }.getOrDefault(false)
                } else {
                    target.isFile && target.length() == source.length()
                }
                if (!linked) {
                    Files.deleteIfExists(target.toPath())
                    try { Os.symlink(source.path, target.path) } catch (_: ErrnoException) { source.copyTo(target, overwrite = true) }
                }
            }
        }
        fonts.listFiles()?.forEach { existing ->
            if (existing.name.startsWith("umeshu_game_") && existing.name !in installed) {
                runCatching { Files.deleteIfExists(existing.toPath()) }
            }
        }
    }

    private fun configureFonts(prefix: File, profile: GameProfile, env: Map<String, String>, logDir: File): Boolean {
        val system = File("/system/fonts")
        val latin = File(system, "Roboto-Regular.ttf").takeIf { it.canRead() }
        val packaged = staged.fontsDir.walkTopDown().filter { it.isFile && it.extension.lowercase() in setOf("ttf", "otf", "ttc") }
        val cjk = listOf("NotoSansCJK-Regular.ttc", "NotoSerifCJK-Regular.ttc", "DroidSansFallback.ttf")
            .map { File(system, it) }.firstOrNull { it.canRead() } ?: packaged.sortedBy { it.path }.firstOrNull() ?: latin
        val fonts = windowsFontsDir(prefix)
        fun link(source: File, name: String): String {
            val target = File(fonts, "$name.${source.extension.lowercase()}")
            Files.deleteIfExists(target.toPath())
            try { Os.symlink(source.path, target.path) } catch (_: ErrnoException) { source.copyTo(target) }
            return target.name
        }
        fun escapeReg(value: String) = value.replace("\\", "\\\\").replace("\"", "\\\"")
        fun multiSzHex(entries: List<String>): String =
            (entries.joinToString("\u0000") + "\u0000\u0000").toByteArray(Charsets.UTF_16LE)
                .joinToString(",") { "%02x".format(it) }
        val reg = File(prefix, "umeshu-setup.reg")
        val text = buildString {
            appendLine("Windows Registry Editor Version 5.00")
            if (cjk != null) {
                val file = link(cjk, "umeshu_cjk")
                if (latin != null && latin != cjk) link(latin, "umeshu_latin")
                val discovered = fontFamilies(cjk)
                fun pickFamily(vararg preferred: String): String =
                    preferred.firstOrNull { candidate -> discovered.any { it.equals(candidate, ignoreCase = true) } }
                        ?: discovered.firstOrNull()
                        ?: when (cjk.name) {
                            "NotoSansCJK-Regular.ttc" -> preferred.firstOrNull() ?: "Noto Sans CJK SC"
                            "NotoSerifCJK-Regular.ttc" -> preferred.firstOrNull() ?: "Noto Serif CJK SC"
                            "DroidSansFallback.ttf" -> "Droid Sans Fallback"
                            "Roboto-Regular.ttf" -> "Roboto"
                            else -> cjk.nameWithoutExtension
                        }
                val isSerif = cjk.name.contains("Serif", ignoreCase = true)
                val jpFamily = if (isSerif) pickFamily("Noto Serif CJK JP", "Noto Serif CJK SC")
                else pickFamily("Noto Sans CJK JP", "Noto Sans CJK SC")
                val scFamily = if (isSerif) pickFamily("Noto Serif CJK SC", "Noto Serif CJK JP")
                else pickFamily("Noto Sans CJK SC", "Noto Sans CJK JP")
                val tcFamily = if (isSerif) pickFamily("Noto Serif CJK TC", "Noto Serif CJK SC")
                else pickFamily("Noto Sans CJK TC", "Noto Sans CJK SC")
                val uiFamily = if (profile.locale == "ja_jp_sjis") jpFamily else scFamily

                val jpAliases = listOf(
                    "MS Gothic", "MS PGothic", "MS UI Gothic", "MS Mincho", "MS PMincho",
                    "Meiryo", "Meiryo UI", "Yu Gothic", "Yu Gothic UI", "Yu Mincho",
                    "ＭＳ ゴシック", "ＭＳ Ｐゴシック", "ＭＳ 明朝", "ＭＳ Ｐ明朝",
                    "メイリオ", "游ゴシック", "游明朝",
                )
                val scAliases = listOf(
                    "SimSun", "NSimSun", "SimHei", "Microsoft YaHei", "Microsoft YaHei UI",
                    "FangSong", "KaiTi", "SimSun-ExtB",
                    "宋体", "新宋体", "黑体", "微软雅黑", "仿宋", "楷体",
                )
                val tcAliases = listOf(
                    "MingLiU", "PMingLiU", "Microsoft JhengHei",
                    "細明體", "新細明體", "微軟正黑體",
                )
                val uiAliases = listOf("MS Shell Dlg", "MS Shell Dlg 2", "Tahoma", "Arial", "Segoe UI", "System", "Fixedsys")
                val substitutions = linkedMapOf<String, String>()
                uiAliases.forEach { substitutions[it] = uiFamily }
                jpAliases.forEach { substitutions[it] = jpFamily }
                scAliases.forEach { substitutions[it] = scFamily }
                tcAliases.forEach { substitutions[it] = tcFamily }

                val key = "HKEY_LOCAL_MACHINE\\Software\\Microsoft\\Windows NT\\CurrentVersion"
                appendLine("\n[$key\\FontSubstitutes]")
                substitutions.forEach { (alias, target) ->
                    appendLine("\"${escapeReg(alias)}\"=\"${escapeReg(target)}\"")
                }
                // FontLink values are REG_MULTI_SZ containing a filename and TTC face name.
                val linkEntries = (if (profile.locale == "ja_jp_sjis") listOf(jpFamily, scFamily) else listOf(scFamily, jpFamily))
                    .distinct().map { "$file,$it" }
                val defaultLinkHex = multiSzHex(linkEntries)
                val jpLinkHex = multiSzHex(listOf(jpFamily, scFamily).distinct().map { "$file,$it" })
                val scLinkHex = multiSzHex(listOf(scFamily, jpFamily).distinct().map { "$file,$it" })
                val tcLinkHex = multiSzHex(listOf(tcFamily, scFamily, jpFamily).distinct().map { "$file,$it" })
                appendLine("\n[$key\\FontLink\\SystemLink]")
                (uiAliases + listOf("Roboto", "DejaVu Sans", "Liberation Sans")).forEach { alias ->
                    appendLine("\"${escapeReg(alias)}\"=hex(7):$defaultLinkHex")
                }
                jpAliases.forEach { alias -> appendLine("\"${escapeReg(alias)}\"=hex(7):$jpLinkHex") }
                scAliases.forEach { alias -> appendLine("\"${escapeReg(alias)}\"=hex(7):$scLinkHex") }
                tcAliases.forEach { alias -> appendLine("\"${escapeReg(alias)}\"=hex(7):$tcLinkHex") }
            }
            appendLine("\n[HKEY_CURRENT_USER\\Software\\Wine\\Drivers]")
            appendLine("\"Audio\"=\"aaudio\"")
            appendLine("\"Graphics\"=\"android\"")
        }
        reg.writeText(0xfeff.toChar() + text.replace("\n", "\r\n"), Charsets.UTF_16LE)
        val log = File(logDir, "regedit.log")
        return try {
            runCommand(listOf(env.getValue("WINELOADER"), "regedit", "/S", "Z:" + reg.absolutePath.replace('/', '\\')), env, prefix, log, 30)
            true
        } catch (e: java.io.IOException) {
            log.appendText("\n$e\n")
            false
        }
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

    fun killWineServer(prefix: File, env: Map<String, String>) {
        runCatching { runCommand(listOf(env.getValue("WINESERVER"), "-k"), env, prefix, File("/dev/null"), 5, cancellable = false) }
    }

    internal fun runCommand(args: List<String>, env: Map<String, String>, dir: File, log: File, seconds: Long, cancellable: Boolean = true) {
        val builder = ProcessBuilder(args).directory(dir).redirectInput(File("/dev/null")).redirectErrorStream(true).redirectOutput(log)
        builder.environment().putAll(env)
        val process = builder.start()
        try {
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(seconds)
            while (!process.waitFor(250, TimeUnit.MILLISECONDS)) {
                if (cancellable) checkCancelled()
                if (System.nanoTime() >= deadline) throw java.io.IOException("${args.joinToString(" ")} timed out after ${seconds}s. See $log")
            }
            if (process.exitValue() != 0) throw java.io.IOException("${args.joinToString(" ")} exited with ${process.exitValue()}. See $log")
        } finally {
            if (process.isAlive) process.destroyForcibly().waitFor(2, TimeUnit.SECONDS)
        }
    }
}
