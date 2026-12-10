package io.umeshu.runtime

import android.content.Context
import android.system.ErrnoException
import android.system.Os
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.util.Locale
import java.util.concurrent.TimeUnit

internal class PrefixManager(
    private val context: Context,
    private val config: UmeshuRuntimeConfig = UmeshuRuntimeConfig.default(context),
    private val checkCancelled: () -> Unit = {},
) {
    constructor(context: Context, checkCancelled: () -> Unit) :
        this(context, UmeshuRuntimeConfig.default(context), checkCancelled)

    private val staged get() = StagedRuntime(context, config)

    fun prefixDir(id: String): File = DefaultPrefixStore(config).prefixDir(id)

    fun buildWineEnv(
        prefix: File,
        plan: LaunchPlan,
        socketPath: String? = null,
    ): Map<String, String> {
        val runtime = staged
        val modules = File(runtime.wineDir, "lib/wine")
        val dllPath = listOfNotNull(
            runtime.fexDir,
            runtime.find("libwow64fex.dll")?.parentFile,
            runtime.find("libarm64ecfex.dll")?.parentFile,
            modules,
            File(prefix, "umeshu-overrides").takeIf { it.isDirectory },
        )

        return buildMap {
            put("WINEPREFIX", prefix.path)
            put("WINESERVER", checkNotNull(runtime.wineserver) { "Stage the Wine server before launch" }.path)
            put("WINELOADER", checkNotNull(runtime.wine) { "Stage the Wine loader before launch" }.path)
            put("WINEUNIXLIBDIR", runtime.nativeDir.path)
            put("WINE_DLL_DIR", modules.path)
            runtime.ensureMidiSoundfont()?.let { put("UMESHU_MIDI_SOUNDFONT", it.path) }
            put("WINE_DATA_DIR", File(runtime.wineDir, "share/wine").path)
            put("LD_LIBRARY_PATH", "${runtime.nativeDir}:${File(runtime.wineDir, "lib")}")
            put("WINEDLLPATH", dllPath.distinct().joinToString(":"))
            put("TMPDIR", config.cacheDir.path)
            put("HOME", config.homeDir.path)

            if (plan.useTurnip) {
                val turnip = runtime.turnip
                val vkLoader = runtime.vkLoader
                if (turnip != null && vkLoader != null) {
                    put("UMESHU_VULKAN_LIBRARY", vkLoader.path)
                    put("UMESHU_VULKAN_DRIVER", turnip.path)
                }
            }

            for ((key, relPath) in plan.prefixEnvPaths) {
                put(key, resolveTargetInPrefix(prefix, relPath).path)
            }

            putAll(plan.env)
            if (config.extraDllSearchDirs.isNotEmpty()) {
                val paths = getValue("WINEDLLPATH").split(File.pathSeparator) + config.extraDllSearchDirs.map { it.path }
                put("WINEDLLPATH", paths.filter(String::isNotEmpty).distinct().joinToString(File.pathSeparator))
            }

            if (socketPath != null) {
                put("UMESHU_HOST_SOCKET", socketPath)
            }
        }
    }

    fun ensureReady(
        prefix: File,
        gameDir: File,
        plan: LaunchPlan,
        logDir: File,
        hooks: UmeshuHooks = UmeshuHooks.NONE,
        onProgress: (String) -> Unit = {},
    ): Result<Unit> = runCatching {
        checkCancelled()
        onProgress("Preparing runtime bundle")
        RuntimeComponentManager(context, config).ensureBundledRuntimeInstalled().getOrThrow()
        val runtime = staged
        Files.createDirectories(config.cacheDir.toPath())
        Files.createDirectories(prefix.toPath())
        Files.createDirectories(logDir.toPath())

        val fexStages = plan.stageFiles.filter { it.assetId.startsWith("fex/") }
        val otherStages = plan.stageFiles.filterNot { it.assetId.startsWith("fex/") }

        // Fail fast if any required FEX translator is missing before touching wineserver.
        for (stage in fexStages) {
            if (!stage.optional) {
                val asset = resolveAsset(stage.assetId, runtime, gameDir)
                check(asset != null && asset.isFile) {
                    "Stage ${stage.assetId.removePrefix("fex/")} in ${runtime.fexDir}"
                }
            }
        }

        val stamp = File(prefix, ".umeshu-prefix-v2")
        val fontStamp = File(prefix, ".umeshu-fonts-v3")
        val expectedFontStamp = "${plan.fontStampKey}\n"
        val systemReg = File(prefix, "system.reg")
        val syswow64Kernel32 = File(prefix, "drive_c/windows/syswow64/kernel32.dll")
        val initialize = !stamp.isFile ||
            !systemReg.isFile ||
            (plan.arch == "x86" && !syswow64Kernel32.isFile)

        if (initialize) {
            Files.deleteIfExists(stamp.toPath())
            Files.deleteIfExists(fontStamp.toPath())
            Files.deleteIfExists(File(prefix, ".update-timestamp").toPath())
            hooks.beforePrefixInit(prefix, plan)
            checkCancelled()
            val env = buildWineEnv(prefix, plan)
            onProgress("Initializing Wine prefix")
            var registryApplied = true
            try {
                runCommand(
                    listOf(env.getValue("WINESERVER"), "-p60"),
                    env,
                    prefix,
                    File(logDir, "wineserver-init.log"),
                    10,
                )
                // Stage FEX translators before wineboot so Wow64Install (syswow64\rundll32.exe)
                // can load xtajit.dll and populate drive_c/windows/syswow64.
                stageEntries(prefix, gameDir, runtime, fexStages, forceCopy = true)
                Files.createDirectories(File(prefix, "drive_c/windows/syswow64").toPath())
                runCommand(
                    listOf(env.getValue("WINELOADER"), "wineboot", "--init"),
                    env,
                    prefix,
                    File(logDir, "wineboot.log"),
                    90,
                )
                // Wine 11 installs its own xtajit64.dll during wineboot; re-stage FEX translators.
                stageEntries(prefix, gameDir, runtime, fexStages, forceCopy = true)
                hooks.afterPrefixInit(prefix, plan)
                checkCancelled()
                stageEntries(prefix, gameDir, runtime, otherStages, forceCopy = false)
                if (plan.registry.isNotEmpty()) {
                    onProgress("Configuring fonts and drivers")
                    registryApplied = applyRegistry(prefix, plan.registry, env, logDir)
                }
            } finally {
                killWineServer(prefix, env)
            }
            check(systemReg.isFile) { "Wine did not create $systemReg. See $logDir/wineboot.log" }
            stamp.writeText("2\n")
            if (registryApplied) {
                fontStamp.writeText(expectedFontStamp)
            }
        } else {
            onProgress("Checking Wine prefix")
            stageEntries(prefix, gameDir, runtime, fexStages, forceCopy = false)
            stageEntries(prefix, gameDir, runtime, otherStages, forceCopy = false)
            val currentFontStamp = if (fontStamp.isFile) runCatching { fontStamp.readText() }.getOrNull() else null
            if (plan.registry.isNotEmpty() && currentFontStamp != expectedFontStamp) {
                onProgress("Updating registry configuration")
                val env = buildWineEnv(prefix, plan)
                try {
                    runCommand(
                        listOf(env.getValue("WINESERVER"), "-p60"),
                        env,
                        prefix,
                        File(logDir, "wineserver-fonts.log"),
                        10,
                    )
                    if (applyRegistry(prefix, plan.registry, env, logDir)) {
                        fontStamp.writeText(expectedFontStamp)
                    }
                } finally {
                    killWineServer(prefix, env)
                }
            }
        }

        linkBuiltinModules(prefix, runtime, logDir, onProgress)
        cleanupStaleGameFonts(prefix, plan.stageFiles)
        preparePrefixEnvDirs(prefix, plan)
        writePlannedFiles(prefix, plan.writeFiles)

        if (plan.preCommands.isNotEmpty()) {
            onProgress("Running prefix commands")
            val env = buildWineEnv(prefix, plan)
            try {
                runCommand(
                    listOf(env.getValue("WINESERVER"), "-p60"),
                    env,
                    prefix,
                    File(logDir, "wineserver-precmd.log"),
                    10,
                )
                for ((index, cmd) in plan.preCommands.withIndex()) {
                    checkCancelled()
                    if (cmd.isEmpty()) continue
                    runCommand(
                        listOf(env.getValue("WINELOADER")) + cmd,
                        env,
                        prefix,
                        File(logDir, "precmd-$index.log"),
                        60,
                    )
                }
            } finally {
                killWineServer(prefix, env)
            }
        }
    }

    fun updateLiveTargetFps(prefix: File, plan: LaunchPlan, fps: Int): Result<Unit> = runCatching {
        val relPath = plan.liveControls.targetFpsFile
        if (!plan.liveControls.supportsLiveFps || relPath.isNullOrBlank()) {
            throw UnsupportedOperationException("Live frame rate cap is not supported for ${plan.graphics}")
        }
        val normalized = if (fps <= 0) 0 else fps.coerceIn(15, 120)
        val target = resolveTargetInPrefix(prefix, relPath)
        writeTextAtomically(target, "$normalized\n")
    }

    private fun stageEntries(
        prefix: File,
        gameDir: File,
        runtime: StagedRuntime,
        entries: List<StageFile>,
        forceCopy: Boolean,
    ) {
        for (stage in entries) {
            checkCancelled()
            val action = { stageSingle(prefix, gameDir, runtime, stage, forceCopy) }
            if (stage.optional) {
                runCatching(action)
            } else {
                action()
            }
        }
    }

    private fun stageSingle(
        prefix: File,
        gameDir: File,
        runtime: StagedRuntime,
        stage: StageFile,
        forceCopy: Boolean,
    ) {
        val source = resolveAsset(stage.assetId, runtime, gameDir)
        if (source == null || !source.isFile) {
            if (stage.optional) return
            error("Required runtime asset '${stage.assetId}' is not available")
        }
        val target = resolveTargetInPrefix(prefix, stage.targetInPrefix)
        val dir = requireNotNull(target.parentFile)
        Files.createDirectories(dir.toPath())

        if (stage.mode == StageFile.MODE_SYMLINK_OR_COPY) {
            val alreadyMatches = if (Files.isSymbolicLink(target.toPath())) {
                runCatching { Os.readlink(target.path) == source.path }.getOrDefault(false)
            } else {
                !forceCopy && target.isFile && target.length() == source.length()
            }
            if (!alreadyMatches) {
                Files.deleteIfExists(target.toPath())
                try {
                    Os.symlink(source.path, target.path)
                } catch (_: ErrnoException) {
                    copyAtomically(source, target)
                }
            }
        } else {
            val needsCopy = forceCopy ||
                Files.isSymbolicLink(target.toPath()) ||
                !target.isFile ||
                target.length() != source.length()
            if (needsCopy) {
                copyAtomically(source, target)
            }
        }
    }

    /**
     * Replaces the prefix's copies of builtin Wine modules with links to the shared runtime
     * files. Runs again whenever Wine updates the prefix, which rewrites `.update-timestamp`.
     * The native side refuses unless the staged wineserver copies such links before writes.
     * Failures leave the copies in place and never block a launch.
     */
    private fun linkBuiltinModules(prefix: File, runtime: StagedRuntime, logDir: File, onProgress: (String) -> Unit) {
        val updateStamp = File(prefix, ".update-timestamp")
        val linkStamp = File(prefix, ".umeshu-module-links-v1")
        val key = runCatching { updateStamp.readText() }.getOrNull()?.takeIf { it.isNotBlank() } ?: return
        if (runCatching { linkStamp.readText() }.getOrNull() == key) return
        val server = runtime.wineserver ?: return
        checkCancelled()
        onProgress("Sharing Wine modules")
        val log = File(logDir, "module-links.log")
        val result = runCatching {
            JSONObject(UmeshuHostBridge.nativeLinkPrefixModules(prefix.path, File(runtime.wineDir, "lib/wine").path, server.path))
        }
        result.onSuccess { json ->
            runCatching { log.writeText(json.toString() + "\n") }
            if (json.optInt("status", -1) == 0) {
                runCatching { writeTextAtomically(linkStamp, key) }
            }
        }.onFailure { error ->
            runCatching { log.writeText(error.toString() + "\n") }
        }
    }

    private fun resolveAsset(assetId: String, runtime: StagedRuntime, gameDir: File): File? = when {
        assetId.startsWith("fex/") -> runtime.find(assetId.removePrefix("fex/"))
        assetId == "cnc-ddraw/ddraw.dll" -> runtime.ensureCncDdraw()
        assetId.startsWith("dxvk/x32/") -> runtime.ensureDxvk("x86")[assetId.removePrefix("dxvk/x32/")]
        assetId.startsWith("dxvk/x64/") -> runtime.ensureDxvk("x64")[assetId.removePrefix("dxvk/x64/")]
        assetId.startsWith("system_font:") -> {
            File(assetId.removePrefix("system_font:")).takeIf { it.isFile && it.canRead() }
        }
        assetId.startsWith("game_font:") -> {
            val relPath = assetId.removePrefix("game_font:")
            runCatching { resolveInsideDir(gameDir, relPath) }.getOrNull()
                ?.takeIf { it.isFile && it.canRead() }
        }
        assetId.startsWith("file:") -> {
            File(assetId.removePrefix("file:")).takeIf { it.isFile && it.canRead() }
        }
        else -> null
    }

    private fun cleanupStaleGameFonts(prefix: File, stageFiles: List<StageFile>) {
        val fontsDir = findExistingWindowsFontsDir(prefix) ?: return
        val activeNames = stageFiles
            .filter { it.assetId.startsWith("game_font:") || File(it.targetInPrefix).name.startsWith("umeshu_game_") }
            .mapTo(hashSetOf()) { File(it.targetInPrefix).name }
        fontsDir.listFiles()?.forEach { existing ->
            if (existing.name.startsWith("umeshu_game_") && existing.name !in activeNames) {
                runCatching { Files.deleteIfExists(existing.toPath()) }
            }
        }
    }

    private fun preparePrefixEnvDirs(prefix: File, plan: LaunchPlan) {
        val plannedFiles = buildSet {
            plan.writeFiles.forEach { add(it.targetInPrefix) }
            plan.stageFiles.forEach { add(it.targetInPrefix) }
            plan.liveControls.targetFpsFile?.let { add(it) }
        }
        for ((_, relPath) in plan.prefixEnvPaths) {
            val resolved = resolveTargetInPrefix(prefix, relPath)
            if (relPath !in plannedFiles && !resolved.isFile) {
                Files.createDirectories(resolved.toPath())
            } else {
                resolved.parentFile?.let { Files.createDirectories(it.toPath()) }
            }
        }
    }

    private fun writePlannedFiles(prefix: File, writeFiles: List<WriteFile>) {
        for (entry in writeFiles) {
            checkCancelled()
            val target = resolveTargetInPrefix(prefix, entry.targetInPrefix)
            if (!entry.overwrite && target.isFile) continue
            writeTextAtomically(target, entry.contents)
        }
    }

    private fun applyRegistry(
        prefix: File,
        entries: List<RegistryEntry>,
        env: Map<String, String>,
        logDir: File,
    ): Boolean {
        val grouped = LinkedHashMap<String, MutableList<RegistryEntry>>()
        for (entry in entries) {
            grouped.getOrPut(entry.path) { mutableListOf() }.add(entry)
        }

        val text = buildString {
            appendLine("Windows Registry Editor Version 5.00")
            for ((path, groupEntries) in grouped) {
                appendLine()
                appendLine("[$path]")
                for (entry in groupEntries) {
                    val nameToken = if (entry.name == "@") "@" else "\"${escapeReg(entry.name)}\""
                    when (val value = entry.value) {
                        is RegistryValue.Str -> {
                            appendLine("$nameToken=\"${escapeReg(value.value)}\"")
                        }
                        is RegistryValue.Dword -> {
                            val dword = value.value and 0xffffffffL
                            appendLine("$nameToken=dword:${String.format(Locale.US, "%08x", dword)}")
                        }
                        is RegistryValue.MultiSz -> {
                            appendLine("$nameToken=hex(7):${multiSzHex(value.values)}")
                        }
                    }
                }
            }
        }

        val reg = File(prefix, "umeshu-setup.reg")
        reg.writeText(0xfeff.toChar() + text.replace("\n", "\r\n"), Charsets.UTF_16LE)
        val log = File(logDir, "regedit.log")
        val regPath = "Z:" + reg.absolutePath.replace('/', '\\')
        val hasRegedit = File(staged.wineDir, "lib/wine/aarch64-windows/regedit.exe").isFile
        val cmd = if (hasRegedit) {
            listOf(env.getValue("WINELOADER"), "regedit", "/S", regPath)
        } else {
            listOf(env.getValue("WINELOADER"), "reg", "import", regPath)
        }
        return try {
            runCommand(
                cmd,
                env,
                prefix,
                log,
                30,
            )
            true
        } catch (e: IOException) {
            log.appendText("\n$e\n")
            false
        }
    }

    private fun escapeReg(value: String): String =
        value.replace("\\", "\\\\").replace("\"", "\\\"")

    private fun multiSzHex(entries: List<String>): String {
        val payload = if (entries.isEmpty()) {
            "\u0000"
        } else {
            entries.joinToString("\u0000") + "\u0000\u0000"
        }
        return payload.toByteArray(Charsets.UTF_16LE)
            .joinToString(",") { "%02x".format(Locale.US, it) }
    }

    private fun findExistingWindowsFontsDir(prefix: File): File? {
        val windows = File(prefix, "drive_c/windows")
        return windows.listFiles()?.firstOrNull { it.isDirectory && it.name.equals("Fonts", ignoreCase = true) }
    }

    private fun windowsFontsDir(prefix: File): File {
        val existing = findExistingWindowsFontsDir(prefix)
        val fonts = existing ?: File(prefix, "drive_c/windows/Fonts")
        Files.createDirectories(fonts.toPath())
        return fonts
    }

    private fun resolveInsideDir(root: File, relPath: String): File {
        require(relPath.isNotBlank() && !relPath.startsWith("/") && !relPath.contains('\\') && !relPath.contains('\u0000')) {
            "Invalid relative path: $relPath"
        }
        val basePath = root.toPath().normalize()
        val resolved = basePath.resolve(relPath).normalize()
        require(resolved.startsWith(basePath) && resolved != basePath) {
            "Path escapes root directory: $relPath"
        }
        return resolved.toFile()
    }

    private fun resolveTargetInPrefix(prefix: File, relPath: String): File {
        val checked = resolveInsideDir(prefix, relPath)
        val fontsPrefix = "drive_c/windows/fonts/"
        if (relPath.lowercase(Locale.US).startsWith(fontsPrefix)) {
            val remainder = relPath.substring(fontsPrefix.length)
            return resolveInsideDir(windowsFontsDir(prefix), remainder)
        }
        return checked
    }

    private fun copyAtomically(source: File, target: File) {
        val dir = requireNotNull(target.parentFile)
        Files.createDirectories(dir.toPath())
        val temp = File.createTempFile(".stage-", null, dir)
        try {
            source.inputStream().use { input ->
                temp.outputStream().use { output -> input.copyTo(output) }
            }
            Os.rename(temp.path, target.path)
        } finally {
            temp.delete()
        }
    }

    private fun writeTextAtomically(target: File, contents: String) {
        val dir = requireNotNull(target.parentFile)
        Files.createDirectories(dir.toPath())
        val temp = File.createTempFile(".write-", null, dir)
        try {
            temp.writeText(contents, Charsets.UTF_8)
            Os.rename(temp.path, target.path)
        } finally {
            temp.delete()
        }
    }

    fun killWineServer(prefix: File, env: Map<String, String>) {
        runCatching {
            runCommand(
                listOf(env.getValue("WINESERVER"), "-k"),
                env,
                prefix,
                File("/dev/null"),
                5,
                cancellable = false,
            )
        }
    }

    fun runCommand(
        args: List<String>,
        env: Map<String, String>,
        dir: File,
        log: File,
        seconds: Long,
        cancellable: Boolean = true,
    ) {
        val builder = ProcessBuilder(args)
            .directory(dir)
            .redirectInput(File("/dev/null"))
            .redirectErrorStream(true)
            .redirectOutput(log)
        builder.environment().putAll(env)
        val process = builder.start()
        try {
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(seconds)
            while (!process.waitFor(250, TimeUnit.MILLISECONDS)) {
                if (cancellable) checkCancelled()
                if (System.nanoTime() >= deadline) {
                    throw IOException("${args.joinToString(" ")} timed out after ${seconds}s. See $log")
                }
            }
            if (process.exitValue() != 0) {
                throw IOException("${args.joinToString(" ")} exited with ${process.exitValue()}. See $log")
            }
        } finally {
            if (process.isAlive) {
                process.destroyForcibly().waitFor(2, TimeUnit.SECONDS)
            }
        }
    }
}
