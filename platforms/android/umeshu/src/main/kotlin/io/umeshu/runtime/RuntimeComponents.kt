package io.umeshu.runtime

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.file.AtomicMoveNotSupportedException
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardCopyOption.COPY_ATTRIBUTES
import java.nio.file.StandardCopyOption.REPLACE_EXISTING
import java.security.DigestInputStream
import java.security.MessageDigest
import java.util.zip.ZipFile
import java.util.zip.ZipInputStream
import io.umeshu.runtime.RuntimeComponentKind.*

enum class RuntimeComponentKind(val id: String, val requiredForBasicLaunch: Boolean) {
    WINE_UNIX("wine-unix", true),
    WINE_PE("wine-pe", true),
    FEX_WOW64("fex-wow64", false),
    FEX_ARM64EC("fex-arm64ec", false),
    DXVK_X86("dxvk-x86", false),
    DXVK_X86_NATIVE("dxvk-x86-native", false),
    DXVK_X64("dxvk-x64", false),
    CNC_DDRAW("cnc-ddraw", false),
    TURNIP("turnip", false),
    MIDI_SOUNDFONT("midi-soundfont", false),
    VK_LOADER("vk-loader", false),
    DXVK_ARM64EC("dxvk-arm64ec", false);

    companion object {
        fun fromId(id: String): RuntimeComponentKind? = entries.find { it.id == id }
    }
}

data class RuntimeComponentStatus(
    val kind: RuntimeComponentKind,
    val installed: Boolean,
    val version: String?,
    val path: String?,
    val detail: String?,
) {
    fun toJson(): JSONObject = JSONObject().put("kind", kind.id).put("installed", installed)
        .put("version", version ?: JSONObject.NULL).put("path", path ?: JSONObject.NULL)
        .put("detail", detail ?: JSONObject.NULL)

    companion object {
        fun fromJson(obj: JSONObject): RuntimeComponentStatus = RuntimeComponentStatus(
            kind = requireNotNull(RuntimeComponentKind.fromId(obj.getString("kind"))) { "Unknown component kind" },
            installed = obj.getBoolean("installed"),
            version = obj.optNullableString("version"),
            path = obj.optNullableString("path"),
            detail = obj.optNullableString("detail"),
        )

        fun fromJson(json: String): RuntimeComponentStatus = fromJson(JSONObject(json))
    }
}

data class RuntimeManifestEntry(
    val componentId: String,
    val version: String,
    val sha256: String,
    val minApi: Int = 33,
    val format: String = "file",
    val url: String? = null,
    val fileName: String? = null,
) {
    fun toJson(): JSONObject = JSONObject().put("component_id", componentId).put("version", version)
        .put("sha256", sha256).put("min_api", minApi).put("format", format)
        .put("url", url ?: JSONObject.NULL).put("file_name", fileName ?: JSONObject.NULL)

    companion object {
        fun fromJson(obj: JSONObject): RuntimeManifestEntry = RuntimeManifestEntry(
            componentId = obj.getString("component_id"),
            version = obj.getString("version"),
            sha256 = obj.getString("sha256"),
            minApi = obj.optInt("min_api", 33),
            format = obj.optString("format", "file"),
            url = obj.optNullableString("url"),
            fileName = obj.optNullableString("file_name"),
        )

        fun fromJson(json: String): RuntimeManifestEntry = fromJson(JSONObject(json))
    }
}

data class RuntimeManifest(val schemaVersion: Int = 1, val entries: List<RuntimeManifestEntry>) {
    fun toJson(): JSONObject = JSONObject().put("schema_version", schemaVersion)
        .put("entries", JSONArray(entries.map { it.toJson() }))

    companion object {
        fun fromJson(obj: JSONObject): RuntimeManifest = RuntimeManifest(
            obj.optInt("schema_version", 1),
            obj.objectList("entries", RuntimeManifestEntry::fromJson),
        )

        fun fromJson(json: String): RuntimeManifest = fromJson(JSONObject(json))
    }
}

data class BackendReadiness(
    val readyForX86: Boolean,
    val readyForX64: Boolean,
    val readyForDxvkX86: Boolean,
    val readyForDxvkX64: Boolean,
    val readyForCncDdraw: Boolean,
    val readyForTurnip: Boolean,
    val missingForX86: List<String>,
    val missingForX64: List<String>,
    val components: List<RuntimeComponentStatus>,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("ready_for_x86", readyForX86).put("ready_for_x64", readyForX64)
        .put("ready_for_dxvk_x86", readyForDxvkX86).put("ready_for_dxvk_x64", readyForDxvkX64)
        .put("ready_for_cnc_ddraw", readyForCncDdraw).put("ready_for_turnip", readyForTurnip)
        .put("missing_for_x86", JSONArray(missingForX86)).put("missing_for_x64", JSONArray(missingForX64))
        .put("components", JSONArray(components.map { it.toJson() }))
}

data class BackendInfo(
    val backendId: String = "umeshu",
    val displayName: String = "Umeshu",
    val version: String = "0.1.0",
    val protocolVersion: Int = 1,
    val supportedHostAbis: List<String> = listOf("arm64-v8a"),
    val supportedGuestArchs: List<String> = listOf("x86", "x64"),
    val readiness: BackendReadiness,
) {
    fun toJson(): JSONObject = JSONObject().put("backend_id", backendId).put("display_name", displayName)
        .put("version", version).put("protocol_version", protocolVersion)
        .put("supported_host_abis", JSONArray(supportedHostAbis)).put("supported_guest_archs", JSONArray(supportedGuestArchs))
        .put("readiness", readiness.toJson())
}

class RuntimeComponentManager(
    private val context: Context,
    private val config: UmeshuRuntimeConfig = UmeshuRuntimeConfig.default(context),
) {
    private fun root(kind: RuntimeComponentKind): File = when (kind) {
        WINE_UNIX, VK_LOADER -> config.nativeLibraryDir
        WINE_PE -> config.wineDir
        FEX_WOW64, FEX_ARM64EC -> config.fexDir
        DXVK_X86 -> File(config.runtimeDir, "dxvk/x32")
        DXVK_X86_NATIVE -> File(config.runtimeDir, "dxvk/x32-native")
        DXVK_X64 -> File(config.runtimeDir, "dxvk/x64")
        DXVK_ARM64EC -> File(config.runtimeDir, "dxvk/arm64ec")
        CNC_DDRAW -> config.runtimeDir
        TURNIP -> config.turnipDir
        MIDI_SOUNDFONT -> File(config.runtimeDir, "midi")
    }

    private fun primaryName(kind: RuntimeComponentKind): String = when (kind) {
        FEX_WOW64 -> "libwow64fex.dll"
        FEX_ARM64EC -> "libarm64ecfex.dll"
        CNC_DDRAW -> "ddraw.dll"
        TURNIP -> "libvulkan_freedreno.so"
        MIDI_SOUNDFONT -> "TimGM6mb.sf2"
        else -> throw IllegalArgumentException("${kind.id} requires a directory or archive")
    }

    private fun stampName(kind: RuntimeComponentKind) = ".umeshu-component-${kind.id}.json"

    private fun metadata(kind: RuntimeComponentKind, dir: File): JSONObject? {
        for (name in listOf(stampName(kind), ".umeshu-component.json")) {
            val file = File(dir, name)
            if (!Files.isRegularFile(file.toPath(), NOFOLLOW_LINKS)) continue
            val obj = runCatching { JSONObject(file.readText()) }.getOrNull() ?: continue
            val id = obj.optNullableString("kind") ?: obj.optNullableString("component_id")
            if (id == null || id == kind.id) return obj
        }
        return null
    }

    private fun missingWineModule(dir: File, arch: String): String? {
        for (name in listOf("ntdll.dll", "kernel32.dll", "evr.dll", "dxva2.dll", "winegstreamer.dll")) {
            val path = "lib/wine/$arch/$name"
            val module = File(dir, path)
            if (!Files.isRegularFile(module.toPath(), NOFOLLOW_LINKS) || module.length() == 0L) return path
        }
        return null
    }

    private fun missingBundledModule(dir: File, components: JSONObject): String? =
        missingWineModule(dir, "aarch64-windows")
            ?: if (components.has(FEX_WOW64.id)) missingWineModule(dir, "i386-windows") else null

    private fun payload(kind: RuntimeComponentKind, dir: File): File? = when (kind) {
        WINE_PE -> dir.takeIf { missingWineModule(it, "aarch64-windows") == null }
        DXVK_X86, DXVK_X64 -> dir.takeIf { StagedRuntime.DXVK_CORE_DLLS.all { name -> File(dir, name).isFile } }
        DXVK_ARM64EC -> dir.takeIf { StagedRuntime.validDxvkArm64ec(it) }
        DXVK_X86_NATIVE -> dir.takeIf { StagedRuntime.DXVK_NATIVE_REQUIRED_DLLS.all { name -> File(dir, name).isFile } }
        MIDI_SOUNDFONT -> listOf(primaryName(kind), "2.312/FluidR3Mono_GM.sf3", "FluidR3Mono_GM.sf3")
            .map { File(dir, it) }.find { it.isFile }
            ?: dir.walkTopDown().onEnter { !Files.isSymbolicLink(it.toPath()) }
                .firstOrNull { it.isFile && (it.extension.equals("sf2", true) || it.extension.equals("sf3", true)) }
        TURNIP -> listOf(primaryName(kind), "libvulkan_turnip.so").map { File(dir, it) }.find { it.isFile }
        FEX_WOW64, FEX_ARM64EC, CNC_DDRAW -> dir.walkTopDown().onEnter {
            !Files.isSymbolicLink(it.toPath()) && (kind != CNC_DDRAW || it == dir || it.name !in reservedRuntimeDirs)
        }.firstOrNull { it.isFile && it.name.equals(primaryName(kind), ignoreCase = kind == CNC_DDRAW) }
        else -> null
    }

    private fun readBundledManifest(): JSONObject? = try {
        context.assets.open(BUNDLED_MANIFEST_ASSET).bufferedReader(Charsets.UTF_8).use { JSONObject(it.readText()) }
    } catch (_: java.io.FileNotFoundException) {
        null
    }

    private fun isBundledRuntimeCurrent(manifest: JSONObject): Boolean {
        val expectedSha = manifest.optString("sha256").takeIf { it.isNotBlank() } ?: return false
        val stampFile = File(config.runtimeDir, BUNDLE_STAMP_FILE)
        if (!Files.isRegularFile(stampFile.toPath(), NOFOLLOW_LINKS)) return false
        val stamp = runCatching { JSONObject(stampFile.readText()) }.getOrNull() ?: return false
        if (!stamp.optString("sha256").equals(expectedSha, ignoreCase = true)) return false
        val comps = manifest.optJSONObject("components") ?: return payload(WINE_PE, config.wineDir) != null
        if (comps.has(WINE_PE.id) && missingBundledModule(config.wineDir, comps) != null) return false
        if (comps.has("prefix-template") && !File(config.wineDir, "prefix-template/system.reg").isFile) return false
        if (comps.has(FEX_WOW64.id) && payload(FEX_WOW64, config.fexDir) == null) return false
        if (comps.has(FEX_ARM64EC.id) && payload(FEX_ARM64EC, config.fexDir) == null) return false
        return true
    }

    private fun moveFile(src: File, dest: File) {
        try {
            Files.move(src.toPath(), dest.toPath(), ATOMIC_MOVE, REPLACE_EXISTING)
        } catch (_: AtomicMoveNotSupportedException) {
            Files.move(src.toPath(), dest.toPath(), REPLACE_EXISTING)
        }
    }

    private fun moveStageTree(srcDir: File, destDir: File) {
        if (!srcDir.isDirectory) return
        Files.createDirectories(destDir.toPath())
        for (item in srcDir.walkTopDown().drop(1)) {
            val rel = item.relativeTo(srcDir).path
            val target = child(destDir, rel)
            if (item.isDirectory) {
                Files.createDirectories(target.toPath())
            } else if (item.isFile) {
                Files.createDirectories(target.parentFile!!.toPath())
                moveFile(item, target)
            }
        }
    }

    private fun writeBundledStamp(kind: RuntimeComponentKind, destDir: File, version: String?, files: Collection<String>) {
        val main = payload(kind, destDir) ?: return
        val status = RuntimeComponentStatus(kind, true, version, main.path, "bundled")
        File(destDir, stampName(kind)).writeText(
            status.toJson().put("files", JSONArray(files.sorted())).toString()
        )
    }

    /**
     * Extracts the all-in-one runtime payload packaged in AAR/APK assets (`assets/runtime/umeshu-runtime-bundle.zip.zst`)
     * into writable runtime directories on first use or after an app/AAR upgrade.
     * Returns `true` if extraction ran, `false` if already up to date or no bundle is embedded.
     */
    fun ensureBundledRuntimeInstalled(): Result<Boolean> = runCatching {
        val manifest = readBundledManifest() ?: return@runCatching false
        if (isBundledRuntimeCurrent(manifest)) return@runCatching false
        withWriterLock {
            if (isBundledRuntimeCurrent(manifest)) return@withWriterLock false
            require(manifest.getInt("schema_version") == 2) { "Unsupported runtime bundle format" }
            val bundleVersion = manifest.optNullableString("bundle_version")
            val expectedSha = manifest.getString("sha256")
            val components = manifest.optJSONObject("components") ?: JSONObject()

            withWorkspace(config.runtimeDir) { work ->
                val stageWine = Files.createDirectory(File(work, "wine").toPath()).toFile()
                val stageFex = Files.createDirectory(File(work, "fex").toPath()).toFile()
                val stageRuntime = Files.createDirectory(File(work, "runtime").toPath()).toFile()
                val wineFiles = mutableListOf<String>()
                val fexFiles = mutableListOf<String>()
                val runtimeFiles = mutableListOf<String>()

                val digest = MessageDigest.getInstance("SHA-256")
                context.assets.open(BUNDLED_ARCHIVE_ASSET).use { raw ->
                    val decoded = BundleInputStream(DigestInputStream(raw, digest))
                    ZipInputStream(decoded).use { zis ->
                        while (true) {
                            val entry = zis.nextEntry ?: break
                            val clean = entry.name.removePrefix("./").removeSuffix("/")
                            if (clean.isEmpty() || clean == ".") continue
                            val (bucketDir, bucketList, relPath) = when {
                                clean == "wine" || clean.startsWith("wine/") ->
                                    Triple(stageWine, wineFiles, clean.removePrefix("wine").removePrefix("/"))
                                clean == "fex" || clean.startsWith("fex/") ->
                                    Triple(stageFex, fexFiles, clean.removePrefix("fex").removePrefix("/"))
                                clean == "runtime" || clean.startsWith("runtime/") ->
                                    Triple(stageRuntime, runtimeFiles, clean.removePrefix("runtime").removePrefix("/"))
                                else -> throw IllegalArgumentException("Unexpected bundle entry: $clean")
                            }
                            if (relPath.isEmpty()) continue
                            val target = child(bucketDir, relPath)
                            if (entry.isDirectory) {
                                Files.createDirectories(target.toPath())
                            } else {
                                Files.createDirectories(target.parentFile!!.toPath())
                                target.outputStream().use { out -> zis.copyTo(out) }
                                bucketList.add(relPath)
                            }
                        }
                        decoded.finish()
                    }
                }
                val actualSha = digest.digest().joinToString("") { "%02x".format(it) }
                require(actualSha.equals(expectedSha, ignoreCase = true)) { "Runtime bundle SHA-256 mismatch" }

                if (components.has(DXVK_ARM64EC.id) || runtimeFiles.any { it.startsWith("dxvk/arm64ec/") }) {
                    require(StagedRuntime.validDxvkArm64ec(File(stageRuntime, "dxvk/arm64ec"))) {
                        "Incomplete or invalid ARM64EC DXVK bundle"
                    }
                }

                val replacesWine = components.has(WINE_PE.id) || wineFiles.any { it.endsWith("/ntdll.dll") }
                if (replacesWine) {
                    missingBundledModule(stageWine, components)?.let { throw IOException("Incomplete Wine PE bundle, missing or empty $it") }
                }
                if (wineFiles.isNotEmpty() && !replacesWine) {
                    // A DXVK-only update may include the bridge DLL under wine/lib/wine.
                    moveStageTree(stageWine, writableRoot(WINE_PE))
                } else if (replacesWine) {
                    val wineRoot = writableRoot(WINE_PE)
                    Files.createDirectories(wineRoot.toPath())
                    val oldLibWine = File(wineRoot, "lib/wine")
                    if (oldLibWine.isDirectory) {
                        oldLibWine.listFiles().orEmpty()
                            .filter { it.name.endsWith("-windows") }
                            .forEach(::deleteTree)
                    }
                    val oldShareWine = File(wineRoot, "share/wine")
                    if (oldShareWine.exists()) deleteTree(oldShareWine)
                    val oldTemplate = File(wineRoot, "prefix-template")
                    if (oldTemplate.exists()) deleteTree(oldTemplate)
                    moveStageTree(stageWine, wineRoot)
                    writeBundledStamp(WINE_PE, wineRoot, components.optNullableString(WINE_PE.id) ?: bundleVersion, wineFiles)
                }

                if (fexFiles.isNotEmpty()) {
                    val fexRoot = writableRoot(FEX_WOW64)
                    moveStageTree(stageFex, fexRoot)
                    for (fexKind in listOf(FEX_WOW64, FEX_ARM64EC)) {
                        val fileName = primaryName(fexKind)
                        val matched = fexFiles.filter { it.substringAfterLast('/') == fileName }
                        if (matched.isNotEmpty()) {
                            writeBundledStamp(fexKind, fexRoot, components.optNullableString(fexKind.id) ?: bundleVersion, matched)
                        }
                    }
                }

                if (runtimeFiles.isNotEmpty()) {
                    val runtimeRoot = writableRoot(CNC_DDRAW)
                    moveStageTree(stageRuntime, runtimeRoot)
                    val ddrawFiles = runtimeFiles.filter { it.substringBefore('/') !in reservedRuntimeDirs }
                    if (ddrawFiles.isNotEmpty()) {
                        writeBundledStamp(CNC_DDRAW, runtimeRoot, components.optNullableString(CNC_DDRAW.id) ?: bundleVersion, ddrawFiles)
                    }
                    for (kind in listOf(DXVK_X86, DXVK_X86_NATIVE, DXVK_X64, DXVK_ARM64EC)) {
                        val dir = root(kind)
                        val prefix = "dxvk/${dir.name}/"
                        val names = runtimeFiles.filter { it.startsWith(prefix) }.map { it.removePrefix(prefix) }
                        if (names.isNotEmpty()) {
                            writeBundledStamp(kind, dir, components.optNullableString(kind.id) ?: bundleVersion, names)
                        }
                    }
                    val midiFiles = runtimeFiles.filter { it.startsWith("midi/") }.map { it.removePrefix("midi/") }
                    if (midiFiles.isNotEmpty()) {
                        writeBundledStamp(MIDI_SOUNDFONT, root(MIDI_SOUNDFONT), components.optNullableString(MIDI_SOUNDFONT.id) ?: bundleVersion, midiFiles)
                    }
                }

                Files.createDirectories(config.runtimeDir.toPath())
                val stampTmp = File(work, BUNDLE_STAMP_FILE)
                stampTmp.writeText(
                    JSONObject()
                        .put("schema_version", 1)
                        .put("bundle_version", bundleVersion ?: JSONObject.NULL)
                        .put("sha256", expectedSha)
                        .put("components", components)
                        .toString()
                )
                moveFile(stampTmp, File(config.runtimeDir, BUNDLE_STAMP_FILE))
            }
            true
        }
    }

    fun inspect(): BackendReadiness {
        ensureBundledRuntimeInstalled()
        return synchronized(componentLock) {
        val staged = StagedRuntime(context, config)
        val statuses = RuntimeComponentKind.entries.associateWith { kind ->
            val dir = root(kind)
            val file = when (kind) {
                WINE_UNIX -> staged.wine?.takeIf { staged.wineserver != null }
                VK_LOADER -> staged.vkLoader
                CNC_DDRAW -> staged.findCncDdraw()
                TURNIP -> staged.turnip
                FEX_WOW64, FEX_ARM64EC -> staged.find(primaryName(kind))
                DXVK_X86_NATIVE -> payload(kind, dir)?.takeIf { staged.dxvkNativeUnix != null && staged.dxvkNativeCorePresent && staged.dxvkNativeBridgePe != null }
                else -> payload(kind, dir)
            }
            val meta = file?.let {
                val location = if (it.isDirectory) it else it.parentFile
                location?.let { parent -> metadata(kind, parent) }
                    ?: if (it.toPath().startsWith(dir.toPath())) metadata(kind, dir) else null
            }
            RuntimeComponentStatus(kind, file != null, meta?.optNullableString("version"), file?.path,
                meta?.optNullableString("detail"))
        }
        fun installed(kind: RuntimeComponentKind) = statuses.getValue(kind).installed
        fun missing(translator: RuntimeComponentKind) = RuntimeComponentKind.entries.filter {
            (it.requiredForBasicLaunch || it == translator) && (!installed(it) ||
                (it == WINE_PE && translator == FEX_WOW64 && missingWineModule(config.wineDir, "i386-windows") != null))
        }.map { it.id }
        val x86 = missing(FEX_WOW64)
        val x64 = missing(FEX_ARM64EC)
        BackendReadiness(
            readyForX86 = x86.isEmpty(),
            readyForX64 = x64.isEmpty(),
            readyForDxvkX86 = x86.isEmpty() && (installed(DXVK_X86) || installed(DXVK_X86_NATIVE)),
            readyForDxvkX64 = x64.isEmpty() && (installed(DXVK_ARM64EC) || installed(DXVK_X64)),
            readyForCncDdraw = x86.isEmpty() && installed(CNC_DDRAW),
            readyForTurnip = installed(TURNIP) && installed(VK_LOADER) && staged.wineVulkanUnix != null,
            missingForX86 = x86,
            missingForX64 = x64,
            components = statuses.values.toList(),
        )
        }
    }

    fun sha256(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().buffered().use { input ->
            val buffer = ByteArray(DEFAULT_BUFFER_SIZE)
            while (true) {
                val count = input.read(buffer)
                if (count < 0) break
                digest.update(buffer, 0, count)
            }
        }
        return digest.digest().joinToString("") { "%02x".format(it) }
    }

    private fun verify(file: File, expected: String?) {
        require(expected == null || sha256(file).equals(expected, ignoreCase = true)) { "SHA-256 mismatch" }
    }

    fun installFile(
        kind: RuntimeComponentKind, sourceFile: File, expectedSha256: String? = null, version: String? = null,
    ): Result<RuntimeComponentStatus> = install(kind, version) { stage ->
        val file = sourceFile.copyTo(File(stage, primaryName(kind)))
        verify(file, expectedSha256)
    }

    fun installZipArchive(
        kind: RuntimeComponentKind, zipFile: File, expectedSha256: String? = null, version: String? = null,
    ): Result<RuntimeComponentStatus> = install(kind, version) { stage ->
        val archive = zipFile.copyTo(File(stage.parentFile, "archive.zip"))
        verify(archive, expectedSha256)
        ZipFile(archive).use { zip ->
            for (entry in zip.entries().asSequence()) {
                val name = entry.name.removeSuffix("/").removePrefix("./")
                if (entry.isDirectory && (name.isEmpty() || name == ".")) continue
                val target = child(stage, name)
                if (entry.isDirectory) {
                    Files.createDirectories(target.toPath())
                } else {
                    Files.createDirectories(target.parentFile!!.toPath())
                    zip.getInputStream(entry).use { Files.copy(it, target.toPath()) }
                }
            }
        }
    }

    fun installDirectory(
        kind: RuntimeComponentKind, sourceDir: File, version: String? = null,
    ): Result<RuntimeComponentStatus> = install(kind, version) { stage ->
        require(sourceDir.isDirectory && !stage.toPath().startsWith(sourceDir.canonicalFile.toPath())) {
            "Expected a source directory outside the installation workspace"
        }
        for (file in sourceDir.walkTopDown().onFail { _, error -> throw error }) {
            require(!Files.isSymbolicLink(file.toPath())) { "Symbolic link in component: $file" }
            if (file == sourceDir) continue
            val target = child(stage, file.relativeTo(sourceDir).path)
            when {
                file.isDirectory -> Files.createDirectories(target.toPath())
                file.isFile -> Files.copy(file.toPath(), target.toPath())
                else -> error("Unsupported component entry: $file")
            }
        }
    }

    /** Reject path traversal and symlinks at every level, including existing destination directories. */
    private fun child(root: File, relative: String): File {
        require(relative.isNotEmpty() && '\\' !in relative && relative.split('/').none { it in listOf("", ".", "..") }) {
            "Invalid component path: $relative"
        }
        require(!File(relative).isAbsolute) { "Absolute component path: $relative" }
        val target = File(root.canonicalFile, relative)
        require(target == target.canonicalFile && target.toPath().startsWith(root.canonicalFile.toPath()) &&
            !Files.isSymbolicLink(target.toPath())) { "Component path escapes its directory: $relative" }
        return target
    }

    private fun writableRoot(kind: RuntimeComponentKind): File {
        require(kind != WINE_UNIX && kind != VK_LOADER) { "${kind.id} is packaged with the APK" }
        val dir = root(kind)
        val base = when (kind) {
            DXVK_X86, DXVK_X86_NATIVE, DXVK_X64, DXVK_ARM64EC, MIDI_SOUNDFONT -> config.runtimeDir
            else -> dir
        }
        require(!Files.isSymbolicLink(base.toPath()) && !Files.isSymbolicLink(dir.toPath()))
        val target = if (dir == base) dir.canonicalFile else child(base, dir.relativeTo(base).path)
        val native = config.nativeLibraryDir.canonicalFile.toPath()
        require(!target.toPath().startsWith(native) && !native.startsWith(target.toPath())) {
            "Component storage overlaps nativeLibraryDir"
        }
        return target
    }

    private fun allowed(kind: RuntimeComponentKind, name: String): Boolean {
        if (name.split('/').any { it.startsWith(".umeshu-") }) return false
        return when (kind) {
            CNC_DDRAW -> name.substringBefore('/') !in reservedRuntimeDirs
            FEX_WOW64 -> name.substringAfterLast('/') != primaryName(FEX_ARM64EC)
            FEX_ARM64EC -> name.substringAfterLast('/') != primaryName(FEX_WOW64)
            else -> true
        }
    }

    private fun owned(kind: RuntimeComponentKind, root: File): Set<String> {
        val stamp = File(root, stampName(kind))
        if (!Files.isRegularFile(stamp.toPath(), NOFOLLOW_LINKS)) return emptySet()
        return JSONObject(stamp.readText()).optStringList("files").toSet().also { names ->
            require(names.all { allowed(kind, it) }) { "Invalid component inventory" }
        }
    }

    // Both translators share fexDir. Common support files can be shared when their contents agree.
    private fun siblingFiles(kind: RuntimeComponentKind, root: File): Set<String> = when (kind) {
        FEX_WOW64 -> owned(FEX_ARM64EC, root)
        FEX_ARM64EC -> owned(FEX_WOW64, root)
        else -> emptySet()
    }

    private fun <T> withWriterLock(action: () -> T): T = synchronized(componentLock) {
        Files.createDirectories(config.cacheDir.toPath())
        val lock = child(config.cacheDir, ".umeshu-components.lock")
        RandomAccessFile(lock, "rw").use { file ->
            file.channel.lock().use { action() }
        }
    }

    private fun <T> withWorkspace(root: File, action: (File) -> T): T {
        val parent = requireNotNull(root.parentFile)
        Files.createDirectories(parent.toPath())
        val work = Files.createTempDirectory(parent.toPath(), ".umeshu-install-").toFile()
        try {
            return action(work)
        } finally {
            deleteTree(work)
        }
    }

    private fun install(
        kind: RuntimeComponentKind, version: String?, populate: (File) -> Unit,
    ): Result<RuntimeComponentStatus> = runCatching {
        withWriterLock {
            val root = writableRoot(kind)
            withWorkspace(root) { work ->
                val stage = Files.createDirectory(File(work, "payload").toPath()).toFile()
                populate(stage)
                val main = requireNotNull(payload(kind, stage)) { "Missing ${kind.id} files in component payload" }
                val entries = stage.walkTopDown().drop(1).toList()
                val files = entries.filter(File::isFile).map { it.relativeTo(stage).path }.toSet()
                val dirs = entries.filter(File::isDirectory).map { it.relativeTo(stage).path }
                require((files + dirs).all { allowed(kind, it) }) { "Archive contains files reserved for another component" }
                val previous = owned(kind, root)
                val shared = siblingFiles(kind, root)
                for (name in files.intersect(shared)) {
                    require(sha256(File(stage, name)) == sha256(child(root, name))) { "Conflicting shared component file: $name" }
                }
                val stamp = stampName(kind)
                val status = RuntimeComponentStatus(kind, true, version, File(root, main.relativeTo(stage).path).path, null)
                File(stage, stamp).writeText(status.toJson().put("files", JSONArray(files.toList())).toString())
                replaceFiles(root, stage, work, (previous + files - shared) + stamp, dirs)
                status
            }
        }
    }

    /** Each replacement is an atomic rename. Restore earlier entries if a later rename fails. */
    private fun replaceFiles(root: File, stage: File, work: File, names: Set<String>, dirs: List<String> = emptyList()) {
        val backups = File(work, "backups")
        val changed = mutableListOf<String>()
        val created = mutableListOf<File>()
        try {
            Files.createDirectories(root.toPath())
            for (name in dirs) {
                val dir = child(root, name)
                if (!dir.isDirectory) {
                    Files.createDirectory(dir.toPath())
                    created.add(dir)
                }
            }
            for (name in names) {
                val target = child(root, name)
                val next = File(stage, name)
                val backup = File(backups, name)
                if (target.exists()) {
                    Files.createDirectories(backup.parentFile!!.toPath())
                    if (next.isFile) {
                        require(target.isFile) { "Expected a file: $target" }
                        Files.copy(target.toPath(), backup.toPath(), COPY_ATTRIBUTES)
                    } else {
                        Files.move(target.toPath(), backup.toPath(), ATOMIC_MOVE)
                    }
                }
                if (next.isFile) {
                    Files.createDirectories(target.parentFile!!.toPath())
                    Files.move(next.toPath(), target.toPath(), ATOMIC_MOVE, REPLACE_EXISTING)
                }
                changed.add(name)
            }
        } catch (failure: Exception) {
            for (name in changed.asReversed()) {
                val target = child(root, name)
                val backup = File(backups, name)
                if (backup.exists()) Files.move(backup.toPath(), target.toPath(), ATOMIC_MOVE, REPLACE_EXISTING)
                else Files.deleteIfExists(target.toPath())
            }
            created.asReversed().forEach { Files.deleteIfExists(it.toPath()) }
            throw failure
        }
    }

    fun removeComponent(kind: RuntimeComponentKind): Result<Unit> = runCatching {
        withWriterLock {
            val root = writableRoot(kind)
            if (!root.isDirectory) return@withWriterLock
            withWorkspace(root) { work ->
                val names = owned(kind, root).toMutableSet()
                // Older and manually staged installations have no inventory.
                when (kind) {
                    FEX_WOW64, FEX_ARM64EC, CNC_DDRAW -> root.walkTopDown()
                        .onEnter { !Files.isSymbolicLink(it.toPath()) && (it == root || allowed(kind, it.relativeTo(root).path)) }
                        .filter { it.name.equals(primaryName(kind), ignoreCase = kind == CNC_DDRAW) }
                        .mapTo(names) { it.relativeTo(root).path }
                    DXVK_X86, DXVK_X64, DXVK_ARM64EC -> names.addAll(StagedRuntime.DXVK_DLLS)
                    // Includes all 7 x32-native proxy DLLs (dxgi, d3d11, d3d10core, d3d10, d3d10_1, d3d9, d3d8).
                    DXVK_X86_NATIVE -> names.addAll(StagedRuntime.DXVK_NATIVE_PROXY_DLLS)
                    MIDI_SOUNDFONT -> names.addAll(listOf(primaryName(kind), "COPYING.txt", "2.312/FluidR3Mono_GM.sf3", "FluidR3Mono_GM.sf3"))
                    TURNIP -> names.addAll(listOf(primaryName(kind), "libvulkan_turnip.so"))
                    WINE_PE -> {
                        // Preserve a legacy wine/bin launcher and Unix-side libraries.
                        val modules = child(root, "lib/wine")
                        val trees = modules.listFiles().orEmpty().filter { it.name.endsWith("-windows") } +
                            child(root, "share/wine")
                        for (tree in trees) {
                            val relative = tree.relativeTo(root).path
                            names.removeAll { it.startsWith("$relative/") }
                            names.add(relative)
                        }
                    }
                    WINE_UNIX, VK_LOADER -> error("Read-only component: ${kind.id}")
                }
                names.removeAll(siblingFiles(kind, root))
                names.add(stampName(kind))
                val generic = File(root, ".umeshu-component.json")
                if (Files.isRegularFile(generic.toPath(), NOFOLLOW_LINKS)) {
                    val obj = runCatching { JSONObject(generic.readText()) }.getOrNull()
                    val id = obj?.optNullableString("kind") ?: obj?.optNullableString("component_id")
                    val sharedRoot = kind in setOf(FEX_WOW64, FEX_ARM64EC, CNC_DDRAW)
                    if (id == kind.id || (obj != null && id == null && !sharedRoot)) {
                        names.add(generic.name)
                    }
                }
                replaceFiles(root, File(work, "empty"), work, names)
            }
        }
    }

    private companion object {
        val componentLock = Any()
        val reservedRuntimeDirs = setOf("midi", "dxvk", "probes")
        const val BUNDLED_ARCHIVE_ASSET = "runtime/umeshu-runtime-bundle.zip.zst"
        const val BUNDLED_MANIFEST_ASSET = "runtime/umeshu-runtime-bundle.json"
        const val BUNDLE_STAMP_FILE = ".umeshu-bundle-stamp.json"
    }
}
