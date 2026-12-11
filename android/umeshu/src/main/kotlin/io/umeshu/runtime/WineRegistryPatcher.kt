package io.umeshu.runtime

import java.io.File
import java.nio.file.AtomicMoveNotSupportedException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.Locale

/**
 * Offline reader/writer for Wine's `WINE REGISTRY Version 2` hive files
 * (`system.reg`, `user.reg`, `userdef.reg`).
 *
 * Modifying `.reg` files directly before `wineserver` starts eliminates the
 * multi-second `wineserver` + `regedit.exe` round-trip during prefix setup and
 * font/driver updates, while preserving Wine's exact 7-bit ASCII `\xNNNN`
 * Unicode escaping rules (`server/unicode.c:dump_strW`).
 */
internal object WineRegistryPatcher {
    private const val HEADER_SYSTEM = "WINE REGISTRY Version 2\n;; All keys relative to \\\\Machine\n\n#arch=win64\n"
    private const val HEADER_USER = "WINE REGISTRY Version 2\n;; All keys relative to \\\\User\\\\S-1-5-21-0-0-0-1000\n\n#arch=win64\n"
    private const val HEADER_USERDEF = "WINE REGISTRY Version 2\n;; All keys relative to \\\\User\\\\.Default\n\n#arch=win64\n"

    /**
     * Desktop/enterprise services that visual novels do not use and that slow
     * down every Wine startup (or fail to load because their modules are pruned).
     * Keep `MountMgr`, `RpcSs`, and `nsiproxy` intact.
     */
    val DISABLED_DESKTOP_SERVICES: Set<String> = setOf(
        "bits",
        "eventlog",
        "http",
        "msiserver",
        "ndis",
        "plugplay",
        "scardsvr",
        "spooler",
        "stisvc",
        "winebth",
        "winebus",
        "winehid",
        "wineusb",
        "winexinput",
    )

    private enum class Hive(val fileName: String, val defaultHeader: String) {
        SYSTEM("system.reg", HEADER_SYSTEM),
        USER("user.reg", HEADER_USER),
        USERDEF("userdef.reg", HEADER_USERDEF),
    }

    private data class HiveKey(val hive: Hive, val relativePath: String)

    private sealed interface Mutation {
        data class SetValue(val name: String, val value: RegistryValue) : Mutation
        data class DeleteValue(val name: String) : Mutation
    }

    /**
     * Applies [entries] directly into `system.reg`, `user.reg`, and `userdef.reg`.
     * Must only be called when no `wineserver` is running for [prefix].
     */
    fun applyEntries(prefix: File, entries: List<RegistryEntry>) {
        if (entries.isEmpty()) return
        val byHive = LinkedHashMap<Hive, LinkedHashMap<String, MutableList<Mutation>>>()
        for (entry in entries) {
            val resolved = resolveHiveKey(entry.path) ?: continue
            val sections = byHive.getOrPut(resolved.hive) { LinkedHashMap() }
            sections.getOrPut(resolved.relativePath) { mutableListOf() }
                .add(Mutation.SetValue(entry.name, entry.value))
        }
        for ((hive, sections) in byHive) {
            patchHiveFile(File(prefix, hive.fileName), hive.defaultHeader, sections, createMissingSections = true)
        }
    }

    /**
     * Disables unused desktop background services (`Start = 4`) and removes
     * `winemenubuilder` from HKLM `Run` inside `system.reg` so every subsequent
     * launch skips unnecessary Wine background daemons.
     */
    fun pruneDesktopServices(prefix: File) {
        val systemReg = File(prefix, Hive.SYSTEM.fileName)
        if (!systemReg.isFile) return
        val sections = LinkedHashMap<String, MutableList<Mutation>>()
        for (service in DISABLED_DESKTOP_SERVICES) {
            sections["System\\CurrentControlSet\\Services\\$service"] = mutableListOf(
                Mutation.SetValue("Start", RegistryValue.Dword(4L)),
            )
        }
        sections["Software\\Microsoft\\Windows\\CurrentVersion\\Run"] = mutableListOf(
            Mutation.DeleteValue("winemenubuilder"),
        )
        // Only disable services that actually exist in system.reg (avoid creating empty stub keys).
        patchHiveFile(systemReg, Hive.SYSTEM.defaultHeader, sections, createMissingSections = false)
    }

    private fun resolveHiveKey(fullPath: String): HiveKey? {
        val normalized = fullPath.trim().replace('/', '\\').trim('\\')
        val firstSep = normalized.indexOf('\\')
        if (firstSep <= 0) return null
        val root = normalized.substring(0, firstSep).uppercase(Locale.US)
        val rest = normalized.substring(firstSep + 1)
        if (rest.isEmpty()) return null
        return when (root) {
            "HKEY_LOCAL_MACHINE", "HKLM" -> HiveKey(Hive.SYSTEM, rest)
            "HKEY_CLASSES_ROOT", "HKCR" -> HiveKey(Hive.SYSTEM, "Software\\Classes\\$rest")
            "HKEY_CURRENT_USER", "HKCU" -> HiveKey(Hive.USER, rest)
            "HKEY_USERS", "HKU" -> {
                val lower = rest.lowercase(Locale.US)
                when {
                    lower.startsWith(".default\\") -> HiveKey(Hive.USERDEF, rest.substring(".default\\".length))
                    else -> null
                }
            }
            else -> null
        }
    }

    private fun patchHiveFile(
        file: File,
        defaultHeader: String,
        mutationsByPath: Map<String, List<Mutation>>,
        createMissingSections: Boolean,
    ) {
        if (mutationsByPath.isEmpty()) return
        val existingText = if (file.isFile) file.readText(Charsets.UTF_8) else defaultHeader
        val lines = existingText.split('\n').map { it.trimEnd('\r') }

        // Map canonical lowercase relative path -> (original path, ordered mutations).
        val pending = LinkedHashMap<String, Pair<String, MutableMap<String, Mutation>>>()
        for ((path, muts) in mutationsByPath) {
            val key = canonicalPath(path)
            val entry = pending.getOrPut(key) { path to LinkedHashMap() }
            for (m in muts) {
                val valueKey = when (m) {
                    is Mutation.SetValue -> canonicalValueName(m.name)
                    is Mutation.DeleteValue -> canonicalValueName(m.name)
                }
                entry.second[valueKey] = m
            }
        }

        val touchedSections = HashSet<String>()
        val out = ArrayList<String>(lines.size + 64)
        var i = 0
        while (i < lines.size) {
            val line = lines[i]
            val sectionPath = parseSectionHeader(line)
            if (sectionPath == null) {
                out.add(line)
                i++
                continue
            }

            val canonSection = canonicalPath(sectionPath)
            val sectionMutations = pending[canonSection]?.second
            if (sectionMutations == null) {
                out.add(line)
                i++
                continue
            }

            touchedSections.add(canonSection)
            out.add(line)
            i++

            // Collect lines belonging to this section (up to next section header or EOF).
            val remaining = LinkedHashMap(sectionMutations)
            val sectionLines = ArrayList<String>()
            while (i < lines.size && parseSectionHeader(lines[i]) == null) {
                // Join backslash-continued value lines into one logical item.
                val startIdx = i
                var endIdx = i
                while (endIdx < lines.size - 1 && lines[endIdx].endsWith("\\")) {
                    endIdx++
                }
                val firstLine = lines[startIdx]
                val parsedName = parseValueName(firstLine)
                if (parsedName != null) {
                    val canonName = canonicalValueName(parsedName)
                    val mut = remaining.remove(canonName)
                    if (mut != null) {
                        if (mut is Mutation.SetValue) {
                            sectionLines.add(formatValueLine(mut.name, mut.value))
                        }
                        // DeleteValue simply drops the existing line(s).
                        i = endIdx + 1
                        continue
                    }
                }
                for (k in startIdx..endIdx) {
                    sectionLines.add(lines[k])
                }
                i = endIdx + 1
            }

            // Insert any SetValue mutations that were not already present in this section,
            // placing them before trailing blank lines so formatting stays clean.
            var insertAt = sectionLines.size
            while (insertAt > 0 && sectionLines[insertAt - 1].isBlank()) {
                insertAt--
            }
            val additions = ArrayList<String>()
            for (mut in remaining.values) {
                if (mut is Mutation.SetValue) {
                    additions.add(formatValueLine(mut.name, mut.value))
                }
            }
            if (additions.isNotEmpty()) {
                sectionLines.addAll(insertAt, additions)
            }
            out.addAll(sectionLines)
        }

        if (createMissingSections) {
            val nowSec = System.currentTimeMillis() / 1000L
            for ((canonSection, pair) in pending) {
                if (canonSection in touchedSections) continue
                val setValues = pair.second.values.filterIsInstance<Mutation.SetValue>()
                if (setValues.isEmpty()) continue
                if (out.isNotEmpty() && out.last().isNotBlank()) {
                    out.add("")
                }
                out.add("[${encodeWineKeyPath(pair.first)}] $nowSec")
                for (sv in setValues) {
                    out.add(formatValueLine(sv.name, sv.value))
                }
                out.add("")
            }
        }

        val rendered = out.joinToString("\n").let { if (it.endsWith("\n")) it else "$it\n" }
        writeTextAtomically(file, rendered)
    }

    internal fun parseSectionHeader(line: String): String? {
        val trimmed = line.trimStart()
        if (!trimmed.startsWith('[')) return null
        var i = 1
        val sb = StringBuilder()
        while (i < trimmed.length) {
            val ch = trimmed[i]
            if (ch == ']') {
                return sb.toString()
            }
            if (ch == '\\' && i + 1 < trimmed.length) {
                val (decoded, nextIdx) = decodeWineEscape(trimmed, i + 1)
                sb.append(decoded)
                i = nextIdx
            } else {
                sb.append(ch)
                i++
            }
        }
        return null
    }

    internal fun parseValueName(line: String): String? {
        val trimmed = line.trimStart()
        if (trimmed.isEmpty() || trimmed.startsWith(';') || trimmed.startsWith('#')) return null
        if (trimmed.startsWith("@=")) return "@"
        if (!trimmed.startsWith('"')) return null
        var i = 1
        val sb = StringBuilder()
        while (i < trimmed.length) {
            val ch = trimmed[i]
            if (ch == '"') {
                return if (i + 1 < trimmed.length && trimmed[i + 1] == '=') sb.toString() else null
            }
            if (ch == '\\' && i + 1 < trimmed.length) {
                val (decoded, nextIdx) = decodeWineEscape(trimmed, i + 1)
                sb.append(decoded)
                i = nextIdx
            } else {
                sb.append(ch)
                i++
            }
        }
        return null
    }

    private fun decodeWineEscape(s: String, idx: Int): Pair<Char, Int> {
        val ch = s[idx]
        return when (ch) {
            'a' -> '\u0007' to (idx + 1)
            'b' -> '\b' to (idx + 1)
            'e' -> '\u001B' to (idx + 1)
            'f' -> '\u000C' to (idx + 1)
            'n' -> '\n' to (idx + 1)
            'r' -> '\r' to (idx + 1)
            't' -> '\t' to (idx + 1)
            'v' -> '\u000B' to (idx + 1)
            'x' -> {
                var pos = idx + 1
                var value = 0
                var digits = 0
                while (pos < s.length && digits < 4) {
                    val d = Character.digit(s[pos], 16)
                    if (d < 0) break
                    value = (value shl 4) or d
                    pos++
                    digits++
                }
                if (digits == 0) ('x' to (idx + 1)) else (value.toChar() to pos)
            }
            in '0'..'7' -> {
                var pos = idx
                var value = 0
                var digits = 0
                while (pos < s.length && digits < 3 && s[pos] in '0'..'7') {
                    value = (value shl 3) or (s[pos] - '0')
                    pos++
                    digits++
                }
                value.toChar() to pos
            }
            else -> ch to (idx + 1)
        }
    }

    internal fun encodeWineString(value: String, escapeBrackets: Boolean = false): String {
        val sb = StringBuilder(value.length + 16)
        for (ch in value) {
            val code = ch.code
            when {
                code > 127 -> sb.append(String.format(Locale.US, "\\x%04x", code))
                ch == '\\' -> sb.append("\\\\")
                !escapeBrackets && ch == '"' -> sb.append("\\\"")
                escapeBrackets && (ch == '[' || ch == ']') -> sb.append('\\').append(ch)
                ch == '\n' -> sb.append("\\n")
                ch == '\r' -> sb.append("\\r")
                ch == '\t' -> sb.append("\\t")
                code < 32 -> sb.append(String.format(Locale.US, "\\%03o", code))
                else -> sb.append(ch)
            }
        }
        return sb.toString()
    }

    private fun encodeWineKeyPath(relativePath: String): String =
        relativePath.split('\\').joinToString("\\\\") { segment ->
            encodeWineString(segment, escapeBrackets = true)
        }

    internal fun formatValueLine(name: String, value: RegistryValue): String {
        val lhs = if (name == "@") "@" else "\"${encodeWineString(name)}\""
        return when (value) {
            is RegistryValue.Str -> "$lhs=\"${encodeWineString(value.value)}\""
            is RegistryValue.Dword -> {
                val dword = value.value and 0xffffffffL
                "$lhs=dword:${String.format(Locale.US, "%08x", dword)}"
            }
            is RegistryValue.MultiSz -> "$lhs=hex(7):${multiSzHex(value.values)}"
        }
    }

    private fun multiSzHex(entries: List<String>): String {
        val payload = if (entries.isEmpty()) {
            "\u0000"
        } else {
            entries.joinToString("\u0000") + "\u0000\u0000"
        }
        return payload.toByteArray(Charsets.UTF_16LE)
            .joinToString(",") { "%02x".format(Locale.US, it) }
    }

    private fun canonicalPath(path: String): String =
        path.trim().replace('/', '\\').trim('\\').lowercase(Locale.US)

    private fun canonicalValueName(name: String): String =
        if (name == "@") "@" else name.lowercase(Locale.US)

    private fun writeTextAtomically(target: File, contents: String) {
        val dir = requireNotNull(target.parentFile)
        Files.createDirectories(dir.toPath())
        val temp = File.createTempFile(".reg-", null, dir)
        try {
            temp.writeText(contents, Charsets.UTF_8)
            try {
                Files.move(
                    temp.toPath(),
                    target.toPath(),
                    StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING,
                )
            } catch (_: AtomicMoveNotSupportedException) {
                Files.move(temp.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING)
            }
        } finally {
            temp.delete()
        }
    }
}
