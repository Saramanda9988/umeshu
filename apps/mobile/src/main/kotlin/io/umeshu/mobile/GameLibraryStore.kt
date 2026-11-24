package io.umeshu.mobile

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import android.provider.DocumentsContract.Document
import android.util.AtomicFile
import io.umeshu.runtime.GameProfile
import org.json.JSONException
import org.json.JSONObject
import java.io.File
import java.io.FileNotFoundException
import java.io.IOException
import java.nio.file.Files
import java.nio.file.LinkOption
import java.util.UUID

data class GameEntry(
    val id: String,
    val name: String,
    val dir: File,
    val profile: GameProfile?,
    val detectError: String?,
)

class GameLibraryStore(context: Context) {
    private val app = context.applicationContext
    private val root = File(app.filesDir, "games")
    private val metadata = AtomicFile(File(root, "library.json"))

    fun listGames(): List<GameEntry> = synchronized(libraryLock) {
        check(root.mkdirs() || Files.isDirectory(root.toPath(), LinkOption.NOFOLLOW_LINKS)) { "Cannot access $root" }
        val previous = readMetadata()
        val updated = JSONObject()
        val external = app.getExternalFilesDir(null)?.let { File(it, "games").apply { mkdirs() } }
        val entries = listOfNotNull(root, external).flatMap { parent ->
            gameDirs(parent).map { dir ->
                val id = gameId(dir)
                val name = previous.optJSONObject(id)?.optString("name").orEmpty().ifBlank { dir.name }
                detect(dir, name).also { updated.put(id, it.metadata()) }
            }
        }
        writeMetadata(updated)
        entries.sortedWith(compareBy(String.CASE_INSENSITIVE_ORDER) { entry: GameEntry -> entry.name }.thenBy { it.id })
    }

    fun importFromTreeUri(treeUri: Uri, onProgress: (String) -> Unit = {}): Result<GameEntry> = runCatching {
        require(DocumentsContract.isTreeUri(treeUri)) { "Select a document tree" }
        val resolver = app.contentResolver
        val treeId = DocumentsContract.getTreeDocumentId(treeUri)
        val rootUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, treeId)
        val title = resolver.query(rootUri, arrayOf(Document.COLUMN_DISPLAY_NAME), null, null, null)?.use {
            if (it.moveToFirst()) it.getString(0) else null
        }.orEmpty().ifBlank { "Game" }
        val slug = title.replace(Regex("[^\\p{L}\\p{N}_-]+"), "-").trim('-').take(48).ifBlank { "game" }
        // Keep incomplete copies on the same filesystem and outside either scanned games directory.
        val staging = Files.createTempDirectory(app.cacheDir.toPath(), ".game-import-").toFile()
        try {
            copyChildren(treeUri, treeId, staging, 0, onProgress)
            onProgress("Detecting $title…")
            synchronized(libraryLock) {
                check(root.mkdirs() || Files.isDirectory(root.toPath(), LinkOption.NOFOLLOW_LINKS)) { "Cannot access $root" }
                var dest = File(root, slug)
                var suffix = 2
                while (Files.exists(dest.toPath(), LinkOption.NOFOLLOW_LINKS)) dest = File(root, "$slug-${suffix++}")
                val index = readMetadata()
                check(staging.renameTo(dest)) { "Cannot publish $title" }
                try {
                    val entry = detect(dest, title)
                    writeMetadata(index.put(entry.id, entry.metadata()))
                    entry
                } catch (e: Exception) {
                    dest.deleteRecursively()
                    throw e
                }
            }
        } finally {
            staging.deleteRecursively()
        }
    }

    private fun copyChildren(tree: Uri, parentId: String, dest: File, depth: Int, progress: (String) -> Unit) {
        require(depth <= 64) { "Game folder exceeds 64 levels" }
        val resolver = app.contentResolver
        val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parentId)
        val columns = arrayOf(Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE)
        val cursor = resolver.query(children, columns, null, null, null) ?: error("Cannot list ${dest.name}")
        cursor.use {
            check(!it.extras.getBoolean(DocumentsContract.EXTRA_LOADING)) { "Folder is still loading. Try the import again." }
            check(it.extras.getString(DocumentsContract.EXTRA_ERROR) == null) { "Provider could not list ${dest.name}" }
            val idColumn = it.getColumnIndexOrThrow(Document.COLUMN_DOCUMENT_ID)
            val nameColumn = it.getColumnIndexOrThrow(Document.COLUMN_DISPLAY_NAME)
            val typeColumn = it.getColumnIndexOrThrow(Document.COLUMN_MIME_TYPE)
            while (it.moveToNext()) {
                val id = requireNotNull(it.getString(idColumn)) { "Missing document ID" }
                val name = requireNotNull(it.getString(nameColumn)) { "Missing document name" }
                require(name.isNotBlank() && name != "." && name != ".." && name.none { c -> c == '/' || c == '\\' || c == '\u0000' }) {
                    "Unsafe document name in ${dest.name}"
                }
                val target = File(dest, name)
                progress("Copying $name…")
                if (it.getString(typeColumn) == Document.MIME_TYPE_DIR) {
                    check(target.mkdir()) { "Cannot create folder $name" }
                    copyChildren(tree, id, target, depth + 1, progress)
                } else {
                    check(target.createNewFile()) { "Duplicate filename $name" }
                    val source = DocumentsContract.buildDocumentUriUsingTree(tree, id)
                    val stream = resolver.openInputStream(source) ?: error("Cannot open $name")
                    stream.use { input -> target.outputStream().use { output -> input.copyTo(output) } }
                }
            }
        }
    }

    fun removeGame(id: String): Boolean = synchronized(libraryLock) {
        if (!Files.isDirectory(root.toPath(), LinkOption.NOFOLLOW_LINKS)) return false
        val dir = gameDirs(root).firstOrNull { gameId(it) == id } ?: return false
        try {
            val index = readMetadata()
            // Files.walk leaves symbolic links as leaves, including links a running game created.
            Files.walk(dir.toPath()).use { paths -> paths.sorted(Comparator.reverseOrder()).forEach { Files.delete(it) } }
            index.remove(id)
            writeMetadata(index)
            true
        } catch (_: IOException) {
            false
        }
    }

    private fun gameDirs(parent: File): List<File> = parent.listFiles().orEmpty().filter {
        Files.isDirectory(it.toPath(), LinkOption.NOFOLLOW_LINKS)
    }

    private fun gameId(dir: File) = UUID.nameUUIDFromBytes(dir.absolutePath.toByteArray(Charsets.UTF_8)).toString()

    private fun detect(dir: File, name: String): GameEntry {
        val result = GameProfile.detect(dir)
        return GameEntry(gameId(dir), name, dir, result.getOrNull(), result.exceptionOrNull()?.let { it.message ?: it.toString() })
    }

    private fun GameEntry.metadata() = JSONObject().put("name", name).put("profile", profile?.toJson())
        .put("detectError", detectError)

    private fun readMetadata(): JSONObject = try {
        JSONObject(metadata.readFully().toString(Charsets.UTF_8))
    } catch (_: FileNotFoundException) {
        JSONObject()
    } catch (_: JSONException) {
        // Directory scans can reconstruct the index if an older cache cannot be read.
        JSONObject()
    }

    private fun writeMetadata(index: JSONObject) {
        val output = metadata.startWrite()
        try {
            output.write(index.toString().toByteArray(Charsets.UTF_8))
            metadata.finishWrite(output)
        } catch (e: Exception) {
            metadata.failWrite(output)
            throw e
        }
    }

    private companion object { val libraryLock = Any() }
}
