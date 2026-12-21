package io.umeshu.runtime

import android.content.Context
import android.system.ErrnoException
import android.system.Os
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.nio.file.FileVisitResult
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.nio.file.SimpleFileVisitor
import java.nio.file.attribute.BasicFileAttributes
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
        if (plan.surfaceBackend == SurfaceBackend.VULKAN) {
            check(runtime.wineVulkanUnix != null) {
                "Stage the ARM64 native Wine Vulkan Unix library as libwine_winevulkan.so"
            }
        }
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
                val turnip = checkNotNull(runtime.turnip) {
                    "Turnip was selected but libvulkan_freedreno.so is missing"
                }
                val vkLoader = checkNotNull(runtime.vkLoader) {
                    "Turnip was selected but libumeshu_vk_loader.so is missing"
                }
                put("UMESHU_VULKAN_LIBRARY", vkLoader.path)
                put("UMESHU_VULKAN_DRIVER", turnip.path)
            }

            if (plan.env["DXVK_WSI_DRIVER"] == "Umeshu") {
                put("UMESHU_DXVK_NATIVE_DXGI_SO", File(runtime.nativeDir, "libdxvk_dxgi.so").path)
                put("UMESHU_DXVK_NATIVE_D3D11_SO", File(runtime.nativeDir, "libdxvk_d3d11.so").path)
                put("UMESHU_DXVK_NATIVE_D3D10CORE_SO", File(runtime.nativeDir, "libdxvk_d3d10core.so").path)
                put("UMESHU_DXVK_NATIVE_D3D9_SO", File(runtime.nativeDir, "libdxvk_d3d9.so").path)
                put("UMESHU_DXVK_NATIVE_D3D8_SO", File(runtime.nativeDir, "libdxvk_d3d8.so").path)
            }

            if (plan.env["UMESHU_GL_NATIVE"] == "1") {
                runtime.umeshuGlLib?.let { put("UMESHU_GL_LIBRARY", it.path) }
            }

            for ((key, relPath) in plan.prefixEnvPaths) {
                val unixPath = resolveTargetInPrefix(prefix, relPath).path
                val value = if (key == "DXVK_CONFIG_FILE" || key == "DXVK_STATE_CACHE_PATH") {
                    "Z:" + unixPath.replace('/', '\\')
                } else {
                    unixPath
                }
                put(key, value)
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
        val servicesStamp = File(prefix, ".umeshu-services-pruned-v2")
        val runtimeSyncStamp = File(prefix, ".umeshu-runtime-sync-v1")
        val wineInf = File(runtime.wineDir, "share/wine/wine.inf")
        val expectedRuntimeSync = if (wineInf.isFile) "${wineInf.lastModified() / 1000L}\n" else "v1\n"
        val expectedFontStamp = "${plan.fontStampKey}\n"
        val systemReg = File(prefix, "system.reg")
        val syswow64Kernel32 = File(prefix, "drive_c/windows/syswow64/kernel32.dll")
        val initialize = !stamp.isFile ||
            !systemReg.isFile ||
            (plan.arch == "x86" && !syswow64Kernel32.isFile)

        if (initialize) {
            Files.deleteIfExists(stamp.toPath())
            Files.deleteIfExists(fontStamp.toPath())
            Files.deleteIfExists(servicesStamp.toPath())
            Files.deleteIfExists(runtimeSyncStamp.toPath())
            Files.deleteIfExists(File(prefix, ".update-timestamp").toPath())
            hooks.beforePrefixInit(prefix, plan)
            checkCancelled()

            val templateDir = resolveOrBuildTemplate(runtime, gameDir, plan, logDir, onProgress)
            if (templateDir != null) {
                onProgress("Creating Wine prefix")
                cloneFromTemplate(templateDir, prefix, runtime)
                stageEntries(prefix, gameDir, runtime, fexStages, forceCopy = true)
                hooks.afterPrefixInit(prefix, plan)
                checkCancelled()
                stageEntries(prefix, gameDir, runtime, otherStages, forceCopy = false)
                onProgress("Configuring fonts and drivers")
                WineRegistryPatcher.pruneDesktopServices(prefix)
                if (plan.registry.isNotEmpty()) {
                    WineRegistryPatcher.applyEntries(prefix, plan.registry)
                }
                check(systemReg.isFile) { "Template clone did not create $systemReg" }
                disableWineAutoUpdate(prefix)
                stamp.writeText("2\n")
                servicesStamp.writeText("2\n")
                fontStamp.writeText(expectedFontStamp)
                writeTextAtomically(runtimeSyncStamp, expectedRuntimeSync)
            } else {
                val env = buildWineEnv(prefix, plan)
                onProgress("Initializing Wine prefix")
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
                } finally {
                    killWineServer(prefix, env)
                }
                check(systemReg.isFile) { "Wine did not create $systemReg. See $logDir/wineboot.log" }
                onProgress("Configuring fonts and drivers")
                WineRegistryPatcher.pruneDesktopServices(prefix)
                if (plan.registry.isNotEmpty()) {
                    WineRegistryPatcher.applyEntries(prefix, plan.registry)
                }
                linkBuiltinModules(prefix, runtime, logDir, onProgress)
                disableWineAutoUpdate(prefix)
                stamp.writeText("2\n")
                servicesStamp.writeText("2\n")
                fontStamp.writeText(expectedFontStamp)
                writeTextAtomically(runtimeSyncStamp, expectedRuntimeSync)
            }
        } else {
            onProgress("Checking Wine prefix")
            disableWineAutoUpdate(prefix)
            val currentRuntimeSync = if (runtimeSyncStamp.isFile) runCatching { runtimeSyncStamp.readText() }.getOrNull() else null
            val runtimeChanged = currentRuntimeSync != expectedRuntimeSync
            if (runtimeChanged) {
                onProgress("Updating Wine module links")
                syncRuntimeLinks(prefix, runtime)
                writeTextAtomically(runtimeSyncStamp, expectedRuntimeSync)
            }
            stageEntries(prefix, gameDir, runtime, fexStages, forceCopy = runtimeChanged)
            stageEntries(prefix, gameDir, runtime, otherStages, forceCopy = runtimeChanged)
            if (!servicesStamp.isFile) {
                WineRegistryPatcher.pruneDesktopServices(prefix)
                servicesStamp.writeText("2\n")
            }
            val currentFontStamp = if (fontStamp.isFile) runCatching { fontStamp.readText() }.getOrNull() else null
            if (plan.registry.isNotEmpty() && currentFontStamp != expectedFontStamp) {
                onProgress("Updating registry configuration")
                WineRegistryPatcher.applyEntries(prefix, plan.registry)
                fontStamp.writeText(expectedFontStamp)
            }
        }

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

    /**
     * Resolves a ready-to-clone Wine prefix template:
     * 1. Prebuilt template bundled with the Wine runtime (`wine/prefix-template`), or
     * 2. On-device cached template (`runtimeDir/prefix-template-cache`), built once via
     *    `wineboot --init` and reused for every subsequent game.
     */
    private fun resolveOrBuildTemplate(
        runtime: StagedRuntime,
        gameDir: File,
        plan: LaunchPlan,
        logDir: File,
        onProgress: (String) -> Unit,
    ): File? {
        val bundled = File(runtime.wineDir, "prefix-template")
        if (isValidTemplateDir(bundled)) {
            return bundled
        }

        val wineInf = File(runtime.wineDir, "share/wine/wine.inf")
        val expectedKey = if (wineInf.isFile) "${wineInf.lastModified() / 1000L}\n" else "v1\n"
        val cached = File(config.runtimeDir, "prefix-template-cache")
        val cachedStamp = File(cached, ".umeshu-template-v1")
        if (isValidTemplateDir(cached) && runCatching { cachedStamp.readText() }.getOrNull() == expectedKey) {
            return cached
        }

        // No bundled template available: initialize the shared on-device template once.
        val staging = File(config.runtimeDir, "prefix-template-staging")
        return runCatching {
            deleteTree(staging)
            Files.createDirectories(staging.toPath())
            val env = buildWineEnv(staging, plan)
            val fexStages = plan.stageFiles.filter { it.assetId.startsWith("fex/") }
            onProgress("Initializing shared Wine template")
            try {
                runCommand(
                    listOf(env.getValue("WINESERVER"), "-p60"),
                    env,
                    staging,
                    File(logDir, "wineserver-template.log"),
                    10,
                )
                stageEntries(staging, gameDir, runtime, fexStages, forceCopy = true)
                Files.createDirectories(File(staging, "drive_c/windows/syswow64").toPath())
                runCommand(
                    listOf(env.getValue("WINELOADER"), "wineboot", "--init"),
                    env,
                    staging,
                    File(logDir, "wineboot-template.log"),
                    90,
                )
            } finally {
                killWineServer(staging, env)
            }
            check(isValidTemplateDir(staging)) { "Template wineboot did not produce system.reg" }
            WineRegistryPatcher.pruneDesktopServices(staging)
            deleteTree(File(staging, ".wineserver"))
            deleteTree(File(staging, "dosdevices"))
            stripTemplateBinaries(File(staging, "drive_c/windows/system32"))
            stripTemplateBinaries(File(staging, "drive_c/windows/syswow64"))
            writeTextAtomically(File(staging, ".umeshu-template-v1"), expectedKey)
            deleteTree(cached)
            Os.rename(staging.path, cached.path)
            cached
        }.getOrElse {
            runCatching { deleteTree(staging) }
            null
        }
    }

    private fun isValidTemplateDir(dir: File): Boolean =
        dir.isDirectory &&
            File(dir, "system.reg").isFile &&
            File(dir, "user.reg").isFile &&
            File(dir, "userdef.reg").isFile

    private fun stripTemplateBinaries(dir: File) {
        if (!dir.isDirectory) return
        val exts = setOf("dll", "exe", "drv", "ocx", "cpl", "sys", "acm", "ax", "ds", "scr", "tsp", "tlb", "nls")
        dir.listFiles().orEmpty().forEach { child ->
            if (child.isFile && child.extension.lowercase(Locale.US) in exts) {
                runCatching { Files.deleteIfExists(child.toPath()) }
            }
        }
    }

    private fun cloneFromTemplate(templateDir: File, prefix: File, runtime: StagedRuntime) {
        Files.createDirectories(prefix.toPath())

        // 1. Copy template drive_c directory tree and non-DLL config files (ini, etc, inf, ...).
        val tplDriveC = File(templateDir, "drive_c")
        val dstDriveC = File(prefix, "drive_c")
        if (tplDriveC.isDirectory) {
            copyDirectoryTree(tplDriveC, dstDriveC)
        }
        for (rel in listOf(
            "windows/system32/drivers/etc",
            "windows/system32/winmetadata",
            "windows/syswow64/winmetadata",
            "windows/globalization/sorting",
            "windows/Fonts",
            "windows/temp",
            "windows/inf",
            "Program Files",
            "Program Files/Common Files",
            "Program Files (x86)",
            "Program Files (x86)/Common Files",
            "Program Files (Arm)",
            "Program Files (Arm)/Common Files",
            "ProgramData",
            "users/Public/Documents",
            "users/Public/Desktop",
            "users/Public/AppData/Local",
            "users/Public/AppData/Roaming",
        )) {
            Files.createDirectories(File(dstDriveC, rel).toPath())
        }

        // 2. Create standard dosdevices symlinks (c: -> ../drive_c, z: -> /).
        val dosdevices = File(prefix, "dosdevices")
        Files.createDirectories(dosdevices.toPath())
        ensureSymlink("../drive_c", File(dosdevices, "c:"))
        ensureSymlink("/", File(dosdevices, "z:"))

        // 3. Populate system32, syswow64, drivers, explorer.exe, NLS, and WinMD from shared runtime.
        syncRuntimeLinks(prefix, runtime)

        // 4. Copy base registry hives from template.
        for (hive in listOf("system.reg", "user.reg", "userdef.reg")) {
            val src = File(templateDir, hive)
            if (src.isFile) {
                copyAtomically(src, File(prefix, hive))
            }
        }

        // 5. Permanently disable Wine's automatic wine.inf prefix upgrade so Umeshu owns prefix state.
        disableWineAutoUpdate(prefix)
    }

    /**
     * Writes `disable` to `.update-timestamp`, which Wine's `wineboot.c:update_timestamp()`
     * treats as an explicit opt-out from automatic `rundll32 DefaultInstall` prefix upgrades.
     */
    private fun disableWineAutoUpdate(prefix: File) {
        val stamp = File(prefix, ".update-timestamp")
        val current = if (stamp.isFile) runCatching { stamp.readText() }.getOrNull() else null
        if (current != "disable\n") {
            writeTextAtomically(stamp, "disable\n")
        }
    }

    /**
     * Symlinks (or copies) Wine PE modules, drivers, NLS tables, and WinMD metadata from the
     * active runtime into `prefix/drive_c/windows`. Used both when cloning a new prefix and
     * when refreshing an existing prefix after an Umeshu runtime upgrade.
     */
    private fun syncRuntimeLinks(prefix: File, runtime: StagedRuntime) {
        val dstDriveC = File(prefix, "drive_c")
        val wineLib = File(runtime.wineDir, "lib/wine")
        val aarch64Win = File(wineLib, "aarch64-windows")
        val i386Win = File(wineLib, "i386-windows")
        val system32 = File(dstDriveC, "windows/system32")
        val syswow64 = File(dstDriveC, "windows/syswow64")
        val driversDir = File(system32, "drivers")

        linkRuntimeDirectory(aarch64Win, system32)
        linkRuntimeDirectory(i386Win, syswow64)

        val explorer = File(aarch64Win, "explorer.exe")
        if (explorer.isFile) {
            symlinkOrCopy(explorer, File(dstDriveC, "windows/explorer.exe"))
        }
        aarch64Win.listFiles().orEmpty()
            .filter { it.isFile && it.name.lowercase(Locale.US).endsWith(".sys") }
            .forEach { sysFile -> symlinkOrCopy(sysFile, File(driversDir, sysFile.name)) }

        val nlsDir = File(runtime.wineDir, "share/wine/nls")
        if (nlsDir.isDirectory) {
            nlsDir.listFiles().orEmpty()
                .filter { it.isFile && it.name.lowercase(Locale.US).endsWith(".nls") }
                .forEach { nls ->
                    symlinkOrCopy(nls, File(system32, nls.name))
                    symlinkOrCopy(nls, File(syswow64, nls.name))
                }
            val sortDefault = File(nlsDir, "sortdefault.nls")
            if (sortDefault.isFile) {
                symlinkOrCopy(sortDefault, File(dstDriveC, "windows/globalization/sorting/sortdefault.nls"))
            }
        }

        val winmdDir = File(runtime.wineDir, "share/wine/winmd")
        if (winmdDir.isDirectory) {
            val sys32Winmd = File(system32, "winmetadata")
            val wow64Winmd = File(syswow64, "winmetadata")
            winmdDir.listFiles().orEmpty()
                .filter { it.isFile && it.name.lowercase(Locale.US).endsWith(".winmd") }
                .forEach { winmd ->
                    symlinkOrCopy(winmd, File(sys32Winmd, winmd.name))
                    symlinkOrCopy(winmd, File(wow64Winmd, winmd.name))
                }
        }
    }

    private fun copyDirectoryTree(srcRoot: File, dstRoot: File) {
        val srcPath = srcRoot.toPath()
        val dstPath = dstRoot.toPath()
        Files.walkFileTree(srcPath, object : SimpleFileVisitor<Path>() {
            override fun preVisitDirectory(dir: Path, attrs: BasicFileAttributes): FileVisitResult {
                val rel = srcPath.relativize(dir)
                Files.createDirectories(dstPath.resolve(rel))
                return FileVisitResult.CONTINUE
            }

            override fun visitFile(file: Path, attrs: BasicFileAttributes): FileVisitResult {
                if (attrs.isRegularFile) {
                    val rel = srcPath.relativize(file)
                    copyAtomically(file.toFile(), dstPath.resolve(rel).toFile())
                }
                return FileVisitResult.CONTINUE
            }
        })
    }

    private fun linkRuntimeDirectory(srcDir: File, dstDir: File) {
        if (!srcDir.isDirectory) return
        Files.createDirectories(dstDir.toPath())
        srcDir.listFiles().orEmpty()
            .filter { it.isFile }
            .forEach { file -> symlinkOrCopy(file, File(dstDir, file.name)) }
    }

    private fun ensureSymlink(linkTarget: String, linkFile: File) {
        val path = linkFile.toPath()
        if (Files.isSymbolicLink(path) && runCatching { Os.readlink(linkFile.path) == linkTarget }.getOrDefault(false)) {
            return
        }
        Files.deleteIfExists(path)
        Os.symlink(linkTarget, linkFile.path)
    }

    private fun symlinkOrCopy(source: File, target: File) {
        val targetPath = target.toPath()
        if (Files.isSymbolicLink(targetPath) && runCatching { Os.readlink(target.path) == source.path }.getOrDefault(false)) {
            return
        }
        if (Files.exists(targetPath, NOFOLLOW_LINKS)) {
            Files.deleteIfExists(targetPath)
        }
        Files.createDirectories(requireNotNull(target.parentFile).toPath())
        try {
            Os.symlink(source.path, target.path)
        } catch (_: ErrnoException) {
            copyAtomically(source, target)
        }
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
        assetId.startsWith("dxvk/x32-native/") -> runtime.ensureDxvk("x32-native")[assetId.removePrefix("dxvk/x32-native/")]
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
