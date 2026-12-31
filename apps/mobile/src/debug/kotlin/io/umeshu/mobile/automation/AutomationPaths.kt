package io.umeshu.mobile.automation

import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.nio.charset.StandardCharsets
import java.nio.file.AtomicMoveNotSupportedException
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.Path
import java.nio.file.StandardCopyOption

/**
 * Validated directory layout for a single Android automation run under `<dataDir>/files/automation/<run_id>`.
 */
data class AutomationLayout(
    val dataDir: File,
    val runId: String,
    val runDir: File,
    val configFile: File,
    val gameDir: File,
    val prefixRoot: File,
    val logRoot: File,
    val requestFile: File,
    val responseFile: File,
    val frameFile: File,
    val eventsFile: File,
    val inputsFile: File,
    val resultFile: File,
)

object AutomationPaths {
    private val RUN_ID_REGEX = Regex("^[a-zA-Z0-9_-]{1,48}$")
    private val PREFIX_ID_REGEX = Regex("^[a-zA-Z0-9._-]{1,48}$")
    private val PLAIN_FILENAME_REGEX = Regex("^[a-zA-Z0-9._-]{1,128}$")
    private val WINDOWS_DRIVE_REGEX = Regex("^[a-zA-Z]:.*")

    fun isValidRunId(runId: String?): Boolean =
        runId != null && RUN_ID_REGEX.matches(runId)

    fun validateRunId(runId: String?): String {
        require(isValidRunId(runId)) {
            "Invalid run_id: expected 1..48 characters matching [a-zA-Z0-9_-]"
        }
        return runId!!
    }

    fun validatePrefixId(prefixId: String): String {
        require(
            PREFIX_ID_REGEX.matches(prefixId) &&
                prefixId != "." &&
                prefixId != ".." &&
                !prefixId.startsWith("."),
        ) {
            "Invalid prefix_id: expected 1..48 safe identifier characters"
        }
        return prefixId
    }

    /**
     * Resolves and validates the isolated run layout under `<filesDir>/automation/<run_id>`.
     * Rejects symlinks and canonical escapes outside `<dataDir>`.
     */
    fun resolveLayout(dataDir: File, filesDir: File, rawRunId: String?): AutomationLayout {
        val runId = validateRunId(rawRunId)
        val canonicalDataDir = dataDir.canonicalFile
        val canonicalFilesDir = filesDir.canonicalFile
        require(canonicalFilesDir.toPath().startsWith(canonicalDataDir.toPath())) {
            "filesDir must reside inside app dataDir"
        }
        rejectSymlink(filesDir)

        val automationRoot = File(canonicalFilesDir, "automation")
        rejectSymlinkIfExists(automationRoot)
        val runDir = File(automationRoot, runId)
        rejectSymlinkIfExists(runDir)
        val canonicalRunDir = runDir.canonicalFile
        require(
            canonicalRunDir.toPath().startsWith(automationRoot.canonicalFile.toPath()) &&
                canonicalRunDir.name == runId,
        ) {
            "Automation run directory escapes automation root"
        }

        val configFile = File(canonicalRunDir, "config.json")
        val gameDir = File(canonicalRunDir, "game")
        val prefixRoot = File(canonicalRunDir, "prefixes")
        val logRoot = File(canonicalRunDir, "logs")
        val requestFile = File(canonicalRunDir, "request.json")
        val responseFile = File(canonicalRunDir, "response.json")
        val frameFile = File(canonicalRunDir, "frame.png")
        val eventsFile = File(canonicalRunDir, "events.ndjson")
        val inputsFile = File(canonicalRunDir, "inputs.ndjson")
        val resultFile = File(canonicalRunDir, "result.json")

        listOf(
            configFile,
            gameDir,
            prefixRoot,
            logRoot,
            requestFile,
            responseFile,
            frameFile,
            eventsFile,
            inputsFile,
            resultFile,
        ).forEach(::rejectSymlinkIfExists)

        return AutomationLayout(
            dataDir = canonicalDataDir,
            runId = runId,
            runDir = canonicalRunDir,
            configFile = configFile,
            gameDir = gameDir,
            prefixRoot = prefixRoot,
            logRoot = logRoot,
            requestFile = requestFile,
            responseFile = responseFile,
            frameFile = frameFile,
            eventsFile = eventsFile,
            inputsFile = inputsFile,
            resultFile = resultFile,
        )
    }

    /**
     * Resolves a relative path strictly inside [rootDir], rejecting absolute paths, backslashes,
     * drive prefixes, `..` traversal, NUL bytes, and symlinks at every path segment.
     */
    fun resolveInsideDir(rootDir: File, relPath: String, allowSelfDot: Boolean = false): File {
        val trimmed = relPath.trim()
        require(trimmed.isNotEmpty()) { "Relative path must not be blank" }
        require('\u0000' !in trimmed) { "Path must not contain NUL" }
        require(!trimmed.startsWith("/") && '\\' !in trimmed && !WINDOWS_DRIVE_REGEX.matches(trimmed)) {
            "Path must be a clean relative path"
        }
        if (allowSelfDot && trimmed == ".") {
            rejectSymlink(rootDir)
            return rootDir.canonicalFile
        }
        val segments = trimmed.split('/')
        require(segments.none { it.isEmpty() || it == "." || it == ".." }) {
            "Path traversal or empty segments are forbidden"
        }
        val canonicalRoot = rootDir.canonicalFile
        var cursor = canonicalRoot
        for (segment in segments) {
            cursor = File(cursor, segment)
            rejectSymlinkIfExists(cursor)
        }
        val canonicalTarget = cursor.canonicalFile
        val rootPath = canonicalRoot.toPath()
        val targetPath = canonicalTarget.toPath()
        require(targetPath.startsWith(rootPath) && targetPath != rootPath) {
            "Resolved path escapes root directory"
        }
        return canonicalTarget
    }

    /** Validates a plain single-segment filename inside [runDir] (used for optional replay files). */
    fun resolveRunFile(runDir: File, fileName: String): File {
        require(
            PLAIN_FILENAME_REGEX.matches(fileName) &&
                fileName != "." &&
                fileName != ".." &&
                !fileName.startsWith("."),
        ) {
            "Invalid automation filename"
        }
        return resolveInsideDir(runDir, fileName, allowSelfDot = false)
    }

    /**
     * Converts [target] into a POSIX relative path from [dataDir] without leading `/` or `..`.
     */
    fun toSafeDataDirRelative(dataDir: File, target: File): String {
        val basePath = dataDir.canonicalFile.toPath().normalize()
        rejectSymlinkAncestors(basePath, target.toPath())
        val targetPath = target.canonicalFile.toPath().normalize()
        require(targetPath.startsWith(basePath) && targetPath != basePath) {
            "Path must stay inside app dataDir"
        }
        val rel = basePath.relativize(targetPath).toString().replace('\\', '/')
        val segments = rel.split('/')
        require(
            rel.isNotEmpty() &&
                !rel.startsWith("/") &&
                segments.none { it.isEmpty() || it == "." || it == ".." },
        ) {
            "Unsafe relative path: $rel"
        }
        return rel
    }

    /** Replaces absolute private directory prefixes so error messages never leak internal app paths. */
    fun sanitizePrivatePaths(text: String, privateRoots: List<Pair<String, File>>): String {
        var sanitized = text
        val candidates = privateRoots
            .flatMap { (label, file) ->
                listOfNotNull(
                    file.path.takeIf { it.isNotBlank() }?.let { it to label },
                    runCatching { file.canonicalPath }.getOrNull()?.takeIf { it.isNotBlank() }?.let { it to label },
                )
            }
            .distinctBy { it.first }
            .sortedByDescending { it.first.length }
        for ((prefix, label) in candidates) {
            if (sanitized.contains(prefix)) {
                sanitized = sanitized.replace(prefix, label)
            }
        }
        return sanitized
    }

    fun rejectSymlink(file: File) {
        if (Files.isSymbolicLink(file.toPath())) {
            throw IllegalArgumentException("Symbolic link is not permitted")
        }
    }

    fun rejectSymlinkIfExists(file: File) {
        val path = file.toPath()
        if (Files.exists(path, LinkOption.NOFOLLOW_LINKS) && Files.isSymbolicLink(path)) {
            throw IllegalArgumentException("Symbolic link is not permitted")
        }
    }

    private fun rejectSymlinkAncestors(base: Path, target: Path) {
        val normalized = target.toAbsolutePath().normalize()
        if (!normalized.startsWith(base)) return
        val rel = base.relativize(normalized)
        var cursor = base
        for (i in 0 until rel.nameCount) {
            cursor = cursor.resolve(rel.getName(i))
            if (Files.exists(cursor, LinkOption.NOFOLLOW_LINKS) && Files.isSymbolicLink(cursor)) {
                throw IllegalArgumentException("Symbolic link is not permitted inside app dataDir")
            }
        }
    }

    fun writeBytesAtomically(target: File, bytes: ByteArray) {
        val parent = requireNotNull(target.parentFile) { "Target file has no parent directory" }
        Files.createDirectories(parent.toPath())
        rejectSymlinkIfExists(parent)
        rejectSymlinkIfExists(target)
        val temp = Files.createTempFile(parent.toPath(), ".umeshu-auto-", ".tmp").toFile()
        try {
            FileOutputStream(temp).use { out ->
                out.write(bytes)
                out.flush()
                runCatching { out.fd.sync() }
            }
            moveAtomically(temp, target)
        } catch (e: Exception) {
            runCatching { Files.deleteIfExists(temp.toPath()) }
            throw e
        }
    }

    fun writeTextAtomically(target: File, text: String) {
        writeBytesAtomically(target, text.toByteArray(StandardCharsets.UTF_8))
    }

    fun moveAtomically(source: File, target: File) {
        rejectSymlinkIfExists(target)
        try {
            Files.move(
                source.toPath(),
                target.toPath(),
                StandardCopyOption.ATOMIC_MOVE,
                StandardCopyOption.REPLACE_EXISTING,
            )
        } catch (_: AtomicMoveNotSupportedException) {
            Files.move(
                source.toPath(),
                target.toPath(),
                StandardCopyOption.REPLACE_EXISTING,
            )
        } catch (e: IOException) {
            throw e
        }
    }

    fun appendLine(target: File, line: String) {
        val parent = requireNotNull(target.parentFile) { "Target file has no parent directory" }
        Files.createDirectories(parent.toPath())
        rejectSymlinkIfExists(parent)
        rejectSymlinkIfExists(target)
        FileOutputStream(target, true).use { out ->
            out.write((line + "\n").toByteArray(StandardCharsets.UTF_8))
            out.flush()
        }
    }
}
