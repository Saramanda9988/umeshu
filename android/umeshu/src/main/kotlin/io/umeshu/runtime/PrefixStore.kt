package io.umeshu.runtime

import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.nio.file.FileVisitResult
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.nio.file.SimpleFileVisitor
import java.nio.file.attribute.BasicFileAttributes

data class PrefixInfo(
    val prefixId: String,
    val dir: File,
    val initialized: Boolean,
    val sizeBytes: Long,
    val lastModifiedMs: Long,
    val saveDirs: List<File>,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("prefix_id", prefixId)
        .put("dir", dir.path)
        .put("initialized", initialized)
        .put("size_bytes", sizeBytes)
        .put("last_modified_ms", lastModifiedMs)
        .put("save_dirs", JSONArray(saveDirs.map { it.path }))
}

interface PrefixStore {
    fun prefixDir(prefixId: String): File
    fun listPrefixes(): List<PrefixInfo>
    fun getPrefix(prefixId: String): PrefixInfo?
    fun deletePrefix(prefixId: String): Result<Unit>
    fun resetPrefix(prefixId: String): Result<Unit>
    fun discoverSaveDirs(prefixId: String): List<File>
    fun listLogDirs(): List<File>
    fun clearLogs(): Result<Int>
}

/** walkFileTree's default traversal visits a link itself, including broken links. */
internal fun deleteTree(dir: File) {
    val root = dir.toPath()
    if (!Files.exists(root, NOFOLLOW_LINKS)) return
    Files.walkFileTree(root, object : SimpleFileVisitor<Path>() {
        override fun visitFile(file: Path, attrs: BasicFileAttributes): FileVisitResult {
            Files.delete(file)
            return FileVisitResult.CONTINUE
        }

        override fun postVisitDirectory(dir: Path, exc: IOException?): FileVisitResult {
            if (exc != null) throw exc
            Files.delete(dir)
            return FileVisitResult.CONTINUE
        }
    })
}

class DefaultPrefixStore(private val config: UmeshuRuntimeConfig) : PrefixStore {
    private fun safeName(id: String): String = id.replace(Regex("[^a-zA-Z0-9._-]"), "")
        .takeUnless { it.isEmpty() || it == "." || it == ".." } ?: "default"

    private fun children(root: File): List<File> {
        require(!Files.isSymbolicLink(root.toPath())) { "Refusing symbolic link: $root" }
        if (!root.exists()) return emptyList()
        return (root.listFiles() ?: throw IOException("Cannot list $root")).sortedBy { it.name }
    }

    override fun prefixDir(prefixId: String): File {
        val root = config.prefixRoot
        val dir = File(root, safeName(prefixId))
        require(!Files.isSymbolicLink(root.toPath()) && !Files.isSymbolicLink(dir.toPath()) &&
            dir.canonicalFile.parentFile == root.canonicalFile) { "Invalid prefix directory: $dir" }
        return dir
    }

    override fun listPrefixes(): List<PrefixInfo> = children(config.prefixRoot)
        .filter { safeName(it.name) == it.name && Files.isDirectory(it.toPath(), NOFOLLOW_LINKS) }
        .mapNotNull { getPrefix(it.name) }

    override fun getPrefix(prefixId: String): PrefixInfo? {
        val dir = prefixDir(prefixId)
        if (!dir.isDirectory) return null
        var size = 0L
        Files.walkFileTree(dir.toPath(), object : SimpleFileVisitor<Path>() {
            override fun visitFile(file: Path, attrs: BasicFileAttributes): FileVisitResult {
                if (attrs.isRegularFile) size += attrs.size()
                return FileVisitResult.CONTINUE
            }
        })
        val initialized = listOf(".umeshu-prefix-v2", "system.reg").all {
            Files.isRegularFile(File(dir, it).toPath(), NOFOLLOW_LINKS)
        }
        return PrefixInfo(dir.name, dir, initialized, size, dir.lastModified(), discoverSaveDirs(prefixId))
    }

    override fun deletePrefix(prefixId: String): Result<Unit> = runCatching { deleteTree(prefixDir(prefixId)) }

    /** Leave an empty directory for Wine to initialize on the next launch. */
    override fun resetPrefix(prefixId: String): Result<Unit> = runCatching {
        val dir = prefixDir(prefixId)
        deleteTree(dir)
        Files.createDirectories(dir.toPath())
        Unit
    }

    override fun discoverSaveDirs(prefixId: String): List<File> {
        val prefix = prefixDir(prefixId).canonicalFile
        fun realDirectory(dir: File): Boolean = dir.isDirectory && dir == dir.canonicalFile
        val users = File(prefix, "drive_c/users")
        if (!realDirectory(users)) return emptyList()
        val names = listOf("AppData/Roaming", "AppData/Local", "AppData/LocalLow", "Documents", "My Documents", "Saved Games")
        return children(users).filter(::realDirectory).flatMap { user ->
            names.map { File(user, it) }.filter(::realDirectory)
        }
    }

    override fun listLogDirs(): List<File> = children(config.logRoot)
        .filter { Files.isDirectory(it.toPath(), NOFOLLOW_LINKS) }

    /** Returns the number of top-level log entries removed. */
    override fun clearLogs(): Result<Int> = runCatching {
        val entries = children(config.logRoot)
        entries.forEach(::deleteTree)
        entries.size
    }
}
