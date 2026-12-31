package io.umeshu.runtime

import android.content.Context
import android.system.Os
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.util.concurrent.TimeUnit

internal class DiscImageBridge(
    val mount: (prefix: String, source: String) -> String,
    val unmount: (prefix: String) -> String?,
)

internal class PrefixManager(
    private val context: Context,
    private val config: UmeshuRuntimeConfig = UmeshuRuntimeConfig.default(context),
    private val checkCancelled: () -> Unit = {},
    private val discs: DiscImageBridge? = DiscImageBridge(
        mount = { prefix, source -> UmeshuHostBridge.nativeMountDiscImage(prefix, source) },
        unmount = { prefix -> UmeshuHostBridge.nativeUnmountPrefixDiscs(prefix) },
    ),
) {
    constructor(context: Context, checkCancelled: () -> Unit) :
        this(context, UmeshuRuntimeConfig.default(context), checkCancelled)

    var diagnosticSocket: String? = null
    private var mountedDisc = false

    private fun prepareDisc(prefix: File, gameDir: File, plan: LaunchPlan, onProgress: (String) -> Unit) {
        val image = plan.discImage
        val bridge = discs ?: run {
            if (image != null) onProgress("Disc image support is unavailable in this Android host")
            return
        }
        if (image == null) {
            bridge.unmount(prefix.path)?.let { throw IOException(it) }
            return
        }
        val source = if (File(image).isAbsolute) File(image).canonicalFile else {
            val root = gameDir.canonicalFile
            val file = resolveInsideDir(root, image).canonicalFile
            require(file.toPath().startsWith(root.toPath())) { "Disc image escapes game directory" }
            file
        }
        require(source.isFile) { "Missing ISO image $source" }
        onProgress("Mounting disc image")
        val result = JSONObject(bridge.mount(prefix.path, source.path))
        if (!result.has("ok")) throw IOException(result.optString("error", "Cannot mount disc image"))
        mountedDisc = true
    }

    fun releaseDisc(prefix: File) {
        if (!mountedDisc) return
        checkNotNull(discs).unmount(prefix.path)?.let { throw IOException(it) }
        mountedDisc = false
    }

    private val staged get() = StagedRuntime(context, config)

    fun prefixDir(id: String): File = DefaultPrefixStore(config).prefixDir(id)

    fun buildWineEnv(
        prefix: File,
        plan: LaunchPlan,
        socketPath: String? = null,
    ): Map<String, String> {
        for (key in listOf("WINEPREFIX", "WINELOADER", "WINESERVER")) {
            require(key !in plan.env && key !in plan.prefixEnvPaths) { "executor owns $key" }
        }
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

            val nativeDxvk = plan.env["DXVK_WSI_DRIVER"] == "Umeshu"
            if (nativeDxvk) {
                put("UMESHU_DXVK_NATIVE_DXGI_SO", File(runtime.nativeDir, "libdxvk_dxgi.so").path)
                put("UMESHU_DXVK_NATIVE_D3D11_SO", File(runtime.nativeDir, "libdxvk_d3d11.so").path)
                put("UMESHU_DXVK_NATIVE_D3D10CORE_SO", File(runtime.nativeDir, "libdxvk_d3d10core.so").path)
                put("UMESHU_DXVK_NATIVE_D3D9_SO", File(runtime.nativeDir, "libdxvk_d3d9.so").path)
                put("UMESHU_DXVK_NATIVE_D3D8_SO", File(runtime.nativeDir, "libdxvk_d3d8.so").path)
            }

            if (plan.env["UMESHU_GL_NATIVE"] == "1") {
                runtime.umeshuGlLib?.let { put("UMESHU_GL_LIBRARY", it.path) }
                runtime.mesaEglLib?.let { put("UMESHU_EGL_LIBRARY", it.path) }
                runtime.mesaGlDesktopLib?.let { put("UMESHU_GL_DESKTOP_LIBRARY", it.path) }
                runtime.mesaGalliumDriLib?.parentFile?.let { put("LIBGL_DRIVERS_PATH", it.path) }
            }

            for ((key, relPath) in plan.prefixEnvPaths) {
                val unixPath = resolveTargetInPrefix(prefix, relPath).path
                val dxvkPath = key == "DXVK_CONFIG_FILE" ||
                    key == "DXVK_STATE_CACHE_PATH" || key == "DXVK_SHADER_CACHE_PATH"
                val value = if (dxvkPath && !nativeDxvk) {
                    "Z:" + unixPath.replace('/', '\\')
                } else {
                    unixPath
                }
                put(key, value)
            }

            putAll(plan.env)
            remove("UMESHU_DIAGNOSTIC_SOCKET")
            diagnosticSocket?.let { put("UMESHU_DIAGNOSTIC_SOCKET", it) }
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
            !syswow64Kernel32.isFile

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
                pruneDesktopServices(prefix)
                if (plan.registry.isNotEmpty()) {
                    applyRegistryEntries(prefix, plan.registry)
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
                pruneDesktopServices(prefix)
                if (plan.registry.isNotEmpty()) {
                    applyRegistryEntries(prefix, plan.registry)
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
                pruneDesktopServices(prefix)
                servicesStamp.writeText("2\n")
            }
            val currentFontStamp = if (fontStamp.isFile) runCatching { fontStamp.readText() }.getOrNull() else null
            if (plan.registry.isNotEmpty() && currentFontStamp != expectedFontStamp) {
                onProgress("Updating registry configuration")
                applyRegistryEntries(prefix, plan.registry)
                fontStamp.writeText(expectedFontStamp)
            }
        }

        checkCancelled()
        // Shared prefix preparation creates the DXVK cache before any pre-commands.
        preparePlannedFiles(prefix, plan)
        prepareDisc(prefix, gameDir, plan, onProgress)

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
        val err = UmeshuHostBridge.nativePrefixUpdateLiveFps(prefix.path, plan.toJson().toString(), fps)
        if (err != null) {
            if (err.startsWith("UNSUPPORTED:")) {
                throw UnsupportedOperationException(err.removePrefix("UNSUPPORTED:"))
            }
            throw IOException(err)
        }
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
            pruneDesktopServices(staging)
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

    private fun pruneDesktopServices(prefix: File) {
        UmeshuHostBridge.nativePruneDesktopServices(prefix.path)?.let { throw IOException(it) }
    }

    private fun applyRegistryEntries(prefix: File, entries: List<RegistryEntry>) {
        if (entries.isEmpty()) return
        val json = JSONArray(entries.map { it.toJson() }).toString()
        UmeshuHostBridge.nativePatchRegistry(prefix.path, json)?.let { throw IOException(it) }
    }

    private fun stripTemplateBinaries(dir: File) {
        UmeshuHostBridge.nativePrefixStripTemplateBinaries(dir.path)?.let { throw IOException(it) }
    }

    private fun cloneFromTemplate(templateDir: File, prefix: File, runtime: StagedRuntime) {
        UmeshuHostBridge.nativePrefixCloneTemplate(templateDir.path, prefix.path, runtime.wineDir.path)
            ?.let { throw IOException(it) }
    }

    private fun disableWineAutoUpdate(prefix: File) {
        UmeshuHostBridge.nativePrefixDisableAutoUpdate(prefix.path)?.let { throw IOException(it) }
    }

    private fun syncRuntimeLinks(prefix: File, runtime: StagedRuntime) {
        UmeshuHostBridge.nativePrefixSyncRuntimeLinks(prefix.path, runtime.wineDir.path)
            ?.let { throw IOException(it) }
    }

    private fun preparePlannedFiles(prefix: File, plan: LaunchPlan) {
        UmeshuHostBridge.nativePrefixPreparePlannedFiles(prefix.path, plan.toJson().toString())
            ?.let { throw IOException(it) }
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
            // Missing optional DXVK DLLs are handled in stageSingle. Surface extraction and copy errors.
            if (stage.optional && !stage.assetId.startsWith("dxvk/")) {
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
        val mode = if (stage.mode == StageFile.MODE_SYMLINK_OR_COPY) 1 else 0
        UmeshuHostBridge.nativePrefixStageFile(
            prefix.path,
            source.path,
            stage.targetInPrefix,
            mode,
            forceCopy,
        )?.let { throw IOException(it) }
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
        assetId.startsWith("dxvk/x32/") -> runtime.ensureDxvkDll("x32", assetId.removePrefix("dxvk/x32/"))
        assetId.startsWith("dxvk/x32-native/") -> runtime.ensureDxvkDll("x32-native", assetId.removePrefix("dxvk/x32-native/"))
        assetId.startsWith("dxvk/x64/") -> runtime.ensureDxvkDll("x64", assetId.removePrefix("dxvk/x64/"))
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
        if (relPath.startsWith(fontsPrefix, ignoreCase = true)) {
            val fontsDir = File(prefix, "drive_c/windows").listFiles()
                ?.firstOrNull { it.isDirectory && it.name.equals("Fonts", ignoreCase = true) }
                ?: File(prefix, "drive_c/windows/Fonts")
            return resolveInsideDir(fontsDir, relPath.substring(fontsPrefix.length))
        }
        return checked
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
        // Offline registry changes require wineserver to finish flushing its hives.
        runCommand(
            listOf(env.getValue("WINESERVER"), "-w"), env, prefix,
            File("/dev/null"), 10, cancellable = false,
        )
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
                    throw CommandFailure("${args.joinToString(" ")} timed out after ${seconds}s. See $log", null)
                }
            }
            if (process.exitValue() != 0) {
                throw CommandFailure("${args.joinToString(" ")} exited with ${process.exitValue()}. See $log", process.exitValue())
            }
        } finally {
            if (process.isAlive) {
                process.destroyForcibly().waitFor(2, TimeUnit.SECONDS)
            }
        }
    }
}
