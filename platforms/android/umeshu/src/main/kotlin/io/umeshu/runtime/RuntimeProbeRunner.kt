package io.umeshu.runtime

import android.content.Context
import android.os.Process
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileNotFoundException
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.file.Files
import java.util.concurrent.TimeUnit

/** Run on a worker thread. Each invocation owns its socket, output files and Wine prefix. */
class RuntimeProbeRunner @JvmOverloads constructor(
    private val context: Context,
    private val config: UmeshuRuntimeConfig = UmeshuRuntimeConfig.default(context),
) {
    enum class ExecOutcome { PASSED, NOT_STAGED, LAUNCH_FAILURE, MODULE_ARCH_MISMATCH, TRANSLATION_ERROR, CHILD_PROCESS_FAILURE, OUTPUT_MISMATCH }

    private data class Command(val stdout: String = "", val stderr: String = "", val exit: Int? = null, val error: String? = null) {
        val fields = stdout.lineSequence().filter { '=' in it }.associate { it.substringBefore('=') to it.substringAfter('=').trim() }
        fun json() = JSONObject().put("exitCode", exit ?: JSONObject.NULL).put("stdout", stdout).put("stderr", stderr)
            .put("error", error ?: JSONObject.NULL).put("fields", JSONObject(fields))
    }

    private val staged = StagedRuntime(context, config)
    private val stageDir = File(config.runtimeDir, "probes")
    private val runDir = File(stageDir, "run-${System.nanoTime()}")

    fun run(): JSONObject {
        Files.createDirectories(config.cacheDir.toPath())
        check(runDir.mkdirs()) { "Cannot create $runDir" }
        val native = nativeProbe()
        val result = JSONObject().put("native", native).put("runDir", runDir.path)
        for (arch in listOf("x86", "x64")) result.put(arch, peProbe(arch))
        return result
    }

    private fun command(args: List<String>, env: Map<String, String> = emptyMap(), timeout: Long = 60,
                        onStarted: () -> Unit = {}): Command {
        val stdout = File.createTempFile("stdout-", ".log", runDir)
        val stderr = File.createTempFile("stderr-", ".log", runDir)
        var child: java.lang.Process? = null
        var error: String? = null
        var exit: Int? = null
        try {
            val builder = ProcessBuilder(args).directory(runDir).redirectOutput(stdout).redirectError(stderr)
            builder.environment().putAll(env)
            val process = builder.start()
            child = process
            onStarted()
            if (process.waitFor(timeout, TimeUnit.SECONDS)) exit = process.exitValue() else error = "Timeout after ${timeout}s"
        } catch (e: IOException) { error = e.toString() }
        finally {
            child?.let { if (it.isAlive) { it.destroyForcibly(); it.waitFor(2, TimeUnit.SECONDS) } }
        }
        fun sample(file: File): String = file.inputStream().bufferedReader().use {
            val chars = CharArray(512 * 1024)
            var used = 0
            while (used < chars.size) {
                val n = it.read(chars, used, chars.size - used)
                if (n < 0) break
                used += n
            }
            String(chars, 0, used)
        }
        return Command(sample(stdout), sample(stderr), exit, error)
    }

    private fun nativeProbe(): JSONObject {
        val exe = File(staged.nativeDir, "libumeshu_exec_probe.so")
        if (!exe.isFile) return outcome(ExecOutcome.NOT_STAGED, "Missing $exe")
        val socket = File(config.cacheDir, "e${System.nanoTime().toString(16)}").path
        val handle = UmeshuHostBridge.nativeCreateHostSession(socket, 1, 1)
        if (handle == 0L) return outcome(ExecOutcome.LAUNCH_FAILURE, "Could not open $socket")
        var handshake = -1
        val cmd = try {
            command(listOf(exe.path, "--socket", socket), timeout = 8) {
                handshake = UmeshuHostBridge.nativeAcceptRenderer(handle, 1, 1, 60000, 3000)
            }
        } finally { UmeshuHostBridge.nativeDestroyHostSession(handle) }
        val f = cmd.fields
        val pid = f["PID"]?.toIntOrNull() ?: 0
        val modules = listOf("libc.so" to "DLOPEN_LIBC", "libvulkan.so" to "DLOPEN_VULKAN").filter { f[it.second] == "1" }
        val status = when {
            cmd.error != null || cmd.exit != 0 || handshake < 0 -> ExecOutcome.LAUNCH_FAILURE
            f["ARCH"] != "aarch64" -> ExecOutcome.MODULE_ARCH_MISMATCH
            pid <= 0 || pid != handshake || pid == Process.myPid() || f["PPID"]?.toIntOrNull() != Process.myPid() ||
                (f["PAGE_SIZE"]?.toLongOrNull() ?: 0L) <= 0 || f["DLOPEN_LIBC"] != "1" || f["HANDSHAKE_OK"] != "1" ||
                cmd.stdout.lineSequence().none { it == "UMESHU_EXEC_PROBE_PASS" } -> ExecOutcome.OUTPUT_MISMATCH
            else -> ExecOutcome.PASSED
        }
        return cmd.json().put("outcome", status.name).put("handshake", handshake).put("loadedModules", JSONArray(modules.map { it.first }))
    }

    private fun peProbe(arch: String): JSONObject {
        val name = "pe_probe_$arch.exe"
        val exe = File(runDir, name)
        try {
            val external = File(stageDir, name)
            val input = if (external.isFile) external.inputStream() else context.assets.open("probes/$name")
            input.use { stream -> exe.outputStream().use { stream.copyTo(it) } }
        } catch (e: FileNotFoundException) { return outcome(ExecOutcome.NOT_STAGED, "Missing asset probes/$name") }
        catch (e: IOException) { return outcome(ExecOutcome.LAUNCH_FAILURE, e.toString()) }
        val machine = peMachine(exe)
        val expected = if (arch == "x86") 0x014c else 0x8664
        if (machine != expected) return outcome(ExecOutcome.MODULE_ARCH_MISMATCH, "Expected PE machine 0x${expected.toString(16)}, read $machine")
        val wine = staged.wine
        val server = staged.wineserver
        val fexName = if (arch == "x86") "libwow64fex.dll" else "libarm64ecfex.dll"
        val fex = staged.find(fexName)
        val info = JSONObject().put("machine", machine).put("executable", exe.path)
        if (wine == null || server == null || fex == null) {
            val missing = listOfNotNull(if (wine == null) "wine" else null, if (server == null) "wineserver" else null, if (fex == null) fexName else null)
            return info.put("outcome", ExecOutcome.NOT_STAGED.name).put("missing", JSONArray(missing))
        }
        val prefix = File(runDir, "prefix-$arch")
        val system32 = File(prefix, "drive_c/windows/system32")
        try {
            check(prefix.mkdirs()) { "Could not create $prefix" }
        } catch (e: Exception) { return info.put("outcome", ExecOutcome.LAUNCH_FAILURE.name).put("reason", e.toString()) }
        val env = mapOf("WINEPREFIX" to prefix.path, "WINELOADER" to wine.path, "WINESERVER" to server.path,
            "WINEUNIXLIBDIR" to staged.nativeDir.path,
            "WINE_DLL_DIR" to File(staged.wineDir, "lib/wine").path,
            "WINE_DATA_DIR" to File(staged.wineDir, "share/wine").path,
            "WINEDLLOVERRIDES" to "mscoree,mshtml,winemenubuilder.exe=d",
            "TMPDIR" to config.cacheDir.path, "HOME" to config.homeDir.path,
            "LD_LIBRARY_PATH" to "${staged.nativeDir}:${File(staged.wineDir, "lib")}", "WINEDEBUG" to "+loaddll",
            "WINEDLLPATH" to (listOfNotNull(fex.parentFile, File(staged.wineDir, "lib/wine")) + config.extraDllSearchDirs).distinct().joinToString(":"))
        info.put("prefix", prefix.path).put("wine", wine.path).put("wineserver", server.path).put("fex", fex.path)
            .put("wineVersion", command(listOf(wine.path, "--version"), env, 10).json())
        val start = command(listOf(server.path, "-p60"), env, 10)
        info.put("serverStart", start.json())
        try {
            if (start.exit != 0 || start.error != null) return info.put("outcome", ExecOutcome.LAUNCH_FAILURE.name)
            fun stageTranslators(): JSONObject {
                if (!system32.isDirectory) check(system32.mkdirs()) { "Could not create $system32" }
                val map = JSONObject()
                for ((source, dllName) in listOf("libwow64fex.dll" to "xtajit.dll", "libarm64ecfex.dll" to "xtajit64.dll")) {
                    staged.find(source)?.let { map.put(source, it.copyTo(File(system32, dllName), overwrite = true).path) }
                }
                return map
            }
            // Stage xtajit.dll before wineboot so Wow64Install (syswow64\rundll32.exe) can populate
            // syswow64, then re-stage after wineboot because Wine 11.0 overwrites xtajit64.dll.
            try { stageTranslators() } catch (e: Exception) {
                return info.put("outcome", ExecOutcome.LAUNCH_FAILURE.name).put("reason", e.toString())
            }
            val init = command(listOf(wine.path, "wineboot", "--init"), env, 60)
            info.put("prefixInit", init.json())
            if (init.exit != 0 || init.error != null) return info.put("outcome", ExecOutcome.LAUNCH_FAILURE.name)
            val translators = try { stageTranslators() } catch (e: Exception) {
                return info.put("outcome", ExecOutcome.LAUNCH_FAILURE.name).put("reason", e.toString())
            }
            info.put("translatorModules", translators)
            val cmd = command(listOf(wine.path, exe.path), env, 90)
            val loaded = cmd.stderr.lineSequence().filter { it.contains("loaddll:", ignoreCase = true) }.distinct().toList()
            return info.put("command", cmd.json()).put("loadedModules", JSONArray(loaded)).put("outcome", classify(cmd, arch).name)
        } finally { info.put("serverStop", command(listOf(server.path, "-k"), env, 10).json()) }
    }

    private fun classify(cmd: Command, arch: String): ExecOutcome {
        val f = cmd.fields
        val log = cmd.stderr.lowercase()
        val checksum = f["ARITH_CHECKSUM"]
        val pid = f["PID"]?.toLongOrNull()
        val child = f["CHILD_PID"]?.toLongOrNull()
        return when {
            listOf("wrong elf class", "bad exe format", "invalid image format", "c000007b").any { it in log } -> ExecOutcome.MODULE_ARCH_MISMATCH
            listOf("illegal instruction", "unhandled page fault", "c000001d", "segmentation fault").any { it in log } ||
                cmd.exit in listOf(132, 139) || (cmd.exit == 2 && checksum != null) ||
                (checksum != null && !checksum.equals("1E1A1D72", true)) -> ExecOutcome.TRANSLATION_ERROR
            f["CHILD_SPAWN_OK"] == "0" || (cmd.exit == 3 && f["COMPILE_ARCH"] != null) -> ExecOutcome.CHILD_PROCESS_FAILURE
            cmd.error != null || (cmd.exit != 0 && f["COMPILE_ARCH"] == null) -> ExecOutcome.LAUNCH_FAILURE
            f["COMPILE_ARCH"] != null && f["COMPILE_ARCH"] != arch -> ExecOutcome.MODULE_ARCH_MISMATCH
            cmd.exit != 0 || f["UMESHU_PE_PROBE_VERSION"] != "1" || f["COMPILE_ARCH"] != arch ||
                f["PTR_SIZE"] != (if (arch == "x86") "4" else "8") || pid == null || pid <= 0 ||
                f["IS_WOW64"] !in listOf("0", "1") || checksum == null || f["CHILD_ARCH"] != arch ||
                child == null || child <= 0 || child == pid || f["CHILD_OK"] != "1" || f["CHILD_SPAWN_OK"] != "1" ||
                cmd.stdout.trimEnd().lineSequence().lastOrNull() != "UMESHU_PE_PROBE_PASS" -> ExecOutcome.OUTPUT_MISMATCH
            else -> ExecOutcome.PASSED
        }
    }

    private fun peMachine(file: File): Int? = try {
        RandomAccessFile(file, "r").use { input ->
            if (input.length() < 64 || input.readUnsignedShort() != 0x4d5a) return null
            input.seek(0x3c)
            val offset = Integer.reverseBytes(input.readInt()).toLong() and 0xffffffffL
            if (offset < 64 || offset > input.length() - 24) return null
            input.seek(offset)
            if (input.readInt() != 0x50450000) null else java.lang.Short.reverseBytes(input.readShort()).toInt() and 0xffff
        }
    } catch (_: IOException) { null }

    private fun outcome(value: ExecOutcome, reason: String) = JSONObject().put("outcome", value.name).put("reason", reason)
}
