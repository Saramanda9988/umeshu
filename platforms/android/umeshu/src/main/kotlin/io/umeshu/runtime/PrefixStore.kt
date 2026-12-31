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

    companion object {
        fun fromJson(obj: JSONObject): PrefixInfo = PrefixInfo(
            prefixId = obj.getString("prefix_id"),
            dir = File(obj.getString("dir")),
            initialized = obj.getBoolean("initialized"),
            sizeBytes = obj.getLong("size_bytes"),
            lastModifiedMs = obj.getLong("last_modified_ms"),
            saveDirs = obj.optStringList("save_dirs").map { File(it) },
        )
    }
}

interface PrefixStore {
    fun prefixDir(prefixId: String): File
    fun listPrefixes(): List<PrefixInfo>
    fun getPrefix(prefixId: String): PrefixInfo?
    fun deletePrefix(prefixId: String): Result<Unit>
    fun resetPrefix(prefixId: String): Result<Unit>
    fun discoverSaveDirs(prefixId: String): List<File>
    fun discoverSaveDirs(prefixId: String, gameDir: File?): List<File> = discoverSaveDirs(prefixId)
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
    private fun parseNativeEnvelope(raw: String, invalidArgument: Boolean = false): JSONObject {
        val obj = JSONObject(raw)
        if (obj.has("error") && !obj.isNull("error")) {
            val message = obj.getString("error")
            if (invalidArgument) throw IllegalArgumentException(message) else throw IOException(message)
        }
        return obj
    }

    private fun children(root: File): List<File> {
        require(!Files.isSymbolicLink(root.toPath())) { "Refusing symbolic link: $root" }
        if (!root.exists()) return emptyList()
        return (root.listFiles() ?: throw IOException("Cannot list $root")).sortedBy { it.name }
    }

    override fun prefixDir(prefixId: String): File {
        val obj = parseNativeEnvelope(
            UmeshuHostBridge.nativePrefixResolveDir(config.prefixRoot.path, prefixId),
            invalidArgument = true,
        )
        val path = obj.optNullableString("ok")
            ?: throw IllegalArgumentException("Malformed prefix directory response from native store")
        return File(path)
    }

    override fun listPrefixes(): List<PrefixInfo> {
        val obj = parseNativeEnvelope(UmeshuHostBridge.nativePrefixList(config.prefixRoot.path))
        val arr = obj.optJSONArray("ok")
            ?: throw IOException("Malformed prefix list response from native store")
        return List(arr.length()) { PrefixInfo.fromJson(arr.getJSONObject(it)) }
    }

    override fun getPrefix(prefixId: String): PrefixInfo? {
        val obj = parseNativeEnvelope(UmeshuHostBridge.nativePrefixGet(config.prefixRoot.path, prefixId))
        if (!obj.has("ok") || obj.isNull("ok")) return null
        return PrefixInfo.fromJson(obj.getJSONObject("ok"))
    }

    override fun deletePrefix(prefixId: String): Result<Unit> = runCatching {
        val error = UmeshuHostBridge.nativePrefixDelete(config.prefixRoot.path, prefixId)
        if (error != null) throw IOException(error)
    }

    /** Leave an empty directory for Wine to initialize on the next launch. */
    override fun resetPrefix(prefixId: String): Result<Unit> = runCatching {
        val error = UmeshuHostBridge.nativePrefixReset(config.prefixRoot.path, prefixId)
        if (error != null) throw IOException(error)
    }

    override fun discoverSaveDirs(prefixId: String): List<File> {
        val obj = parseNativeEnvelope(UmeshuHostBridge.nativePrefixDiscoverSaves(config.prefixRoot.path, prefixId))
        val arr = obj.optJSONArray("ok")
            ?: throw IOException("Malformed save directory response from native store")
        return List(arr.length()) { File(arr.getString(it)) }
    }

    override fun discoverSaveDirs(prefixId: String, gameDir: File?): List<File> {
        if (gameDir == null) return discoverSaveDirs(prefixId)
        val obj = parseNativeEnvelope(
            UmeshuHostBridge.nativePrefixDiscoverSavesWithGame(
                config.prefixRoot.path,
                prefixId,
                gameDir.path,
            ),
        )
        val arr = obj.optJSONArray("ok")
            ?: throw IOException("Malformed save directory response from native store")
        return List(arr.length()) { File(arr.getString(it)) }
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
