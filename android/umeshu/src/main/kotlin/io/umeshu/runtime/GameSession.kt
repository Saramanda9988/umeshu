package io.umeshu.runtime

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.view.WindowManager
import org.json.JSONObject
import java.io.File
import java.io.RandomAccessFile
import java.nio.file.Files
import java.util.UUID
import java.util.concurrent.CancellationException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.FutureTask
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.thread
import kotlin.concurrent.withLock

class GameSession(context: Context, private val surfaceView: UmeshuSurfaceView) : AutoCloseable {
    sealed class State {
        object Idle : State()
        data class Preparing(val message: String) : State()
        data class Running(val title: String, val profile: GameProfile, val winePid: Int, val socketPath: String) : State()
        data class Exited(val title: String, val exitCode: Int?, val abnormal: Boolean, val summary: String, val logDir: File?) : State()
        data class Failed(val title: String, val error: String, val logDir: File?) : State()
    }

    private val context = context.applicationContext
    private val main = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private var closed = false
    private var request: Request? = null

    @Volatile var onStateChanged: (State) -> Unit = {}
    @Volatile var currentState: State = State.Idle
        private set
    @Volatile var targetFps: Int = 60
        private set
    @Volatile private var activePrefix: File? = null
    @Volatile private var activeProfile: GameProfile? = null

    fun setTargetFps(fps: Int) {
        val clamped = fps.coerceIn(15, 120)
        targetFps = clamped
        val prefix = activePrefix
        val profile = activeProfile
        if (prefix != null) {
            PrefixManager(context).updateTargetFps(prefix, profile, clamped)
        }
    }

    private class Request {
        // The worker sleeps until either Wine exits or a caller requests shutdown.
        val finishedOrStopping = CountDownLatch(1)
        @Volatile var stopRequested = false
            private set

        @Synchronized fun stop() {
            if (finishedOrStopping.count == 0L) return
            stopRequested = true
            finishedOrStopping.countDown()
        }

        @Synchronized fun finished() { finishedOrStopping.countDown() }

        fun checkActive() {
            if (stopRequested) throw CancellationException("Launch stopped")
        }
    }

    private fun publish(state: State) {
        currentState = state
        main.post { onStateChanged(state) }
    }

    private fun onMain(action: () -> Unit) {
        val task = FutureTask(action)
        check(main.post(task)) { "Android main looper has stopped" }
        task.get()
    }

    fun launchGdiProbe(arch: String = "x86", width: Int = 640, height: Int = 480) {
        launch("GDI Probe ($arch)", "gdi-probe") {
            val exe = StagedRuntime(context).ensureGdiProbe(arch) ?: error("Stage gdi_probe_$arch.exe in runtime/probes or bundle it in assets/probes")
            GameProfile.forProbe(exe, arch, listOf("--width", "$width", "--height", "$height"))
        }
    }

    fun launchGame(title: String, profile: GameProfile, prefixId: String? = null) = launch(title, prefixId) { profile }

    @Synchronized private fun launch(title: String, prefixId: String?, profile: () -> GameProfile) {
        if (closed) return
        val next = Request()
        synchronized(ownership) {
            latest?.stop()
            latest = next
        }
        request = next
        worker.execute {
            // A replacement Activity can launch before the old Activity finishes asynchronous cleanup.
            sessionLock.withLock {
                if (next.stopRequested) publish(State.Exited(title, null, false, "Stopped $title before launch", null))
                else supervise(title, prefixId, profile, next)
            }
            synchronized(ownership) { if (latest === next) latest = null }
        }
    }

    @Synchronized fun stop() { request?.stop() }

    @Synchronized override fun close() {
        closed = true
        stop()
        worker.shutdown()
    }

    private fun supervise(title: String, prefixId: String?, resolveProfile: () -> GameProfile, request: Request) {
        val prefixes = PrefixManager(context, request::checkActive)
        var profile: GameProfile? = null
        var logDir: File? = null
        var prefix: File? = null
        var env: Map<String, String>? = null
        var socket: File? = null
        var handle = 0L
        var attached = false
        var child: Process? = null
        var exitCode: Int? = null
        var failure: Throwable? = null
        try {
            publish(State.Preparing("Preparing $title"))
            val root = context.getExternalFilesDir(null) ?: context.filesDir
            val logs = File(root, "logs")
            Files.createDirectories(logs.toPath())
            var ts = System.currentTimeMillis()
            while (File(logs, "session-$ts").exists()) ts++
            logDir = File(logs, "session-$ts")
            check(logDir.mkdir()) { "Cannot create $logDir" }
            profile = resolveProfile()
            check(profile.executableFile.isFile) { "Missing game executable ${profile.executableFile}" }
            val id = prefixId ?: UUID.nameUUIDFromBytes(profile.gameDir.canonicalPath.toByteArray()).toString()
            prefix = prefixes.prefixDir(id)
            activePrefix = prefix
            activeProfile = profile
            val fps = targetFps
            request.checkActive()
            prefixes.ensureReady(prefix, profile, logDir, targetFps = fps) { message ->
                request.checkActive()
                publish(State.Preparing(message))
            }.getOrThrow()
            request.checkActive()
            socket = File(context.cacheDir, "u${System.nanoTime().toString(16)}.sock")
            env = prefixes.buildWineEnv(prefix, profile, socket.path, targetFps = fps)
            val (desktopW, desktopH) = resolveVirtualDesktop()
            handle = UmeshuHostBridge.nativeCreateHostSession(socket.path, 640, 480)
            check(handle != 0L) { "Cannot create host socket $socket" }
            val status = UmeshuHostBridge.nativeStartHostLoop(handle, desktopW, desktopH, 60000)
            check(status >= 0) { "Cannot start host loop ($status)" }
            attached = true // attachSession can throw after it stores the handle.
            val backend = if (profile.graphics == "dxvk_vulkan") SurfaceBackend.VULKAN else SurfaceBackend.CPU
            val useTurnip = profile.preferTurnipDriver
            onMain {
                surfaceView.setBackend(backend)
                surfaceView.setUseTurnip(useTurnip)
                surfaceView.attachSession(handle)
            }
            request.checkActive()
            prefixes.runCommand(listOf(env.getValue("WINESERVER"), "-p30"), env, prefix, File(logDir, "wineserver.log"), 10)
            request.checkActive()
            val command = listOf(env.getValue("WINELOADER"), profile.executableFile.absolutePath) + profile.extraArgs
            val builder = ProcessBuilder(command).directory(profile.gameDir).redirectInput(File("/dev/null"))
                .redirectOutput(File(logDir, "stdout.log")).redirectError(File(logDir, "stderr.log"))
            builder.environment().putAll(env)
            val process = builder.start()
            child = process
            publish(State.Running(title, profile, processId(process), socket.path))
            thread(name = "umeshu-wine-wait") {
                process.waitFor()
                request.finished()
            }
            request.finishedOrStopping.await()
        } catch (e: CancellationException) {
            // The caller stopped a launch while the prefix or host was being prepared.
        } catch (e: Exception) { failure = e }
        catch (e: LinkageError) { failure = e }
        finally {
            fun cleanup(action: () -> Unit) {
                runCatching(action).onFailure { if (failure == null) failure = it else failure?.addSuppressed(it) }
            }
            request.finished()
            if (request.stopRequested && handle != 0L) cleanup {
                UmeshuHostBridge.nativeSendLifecycleCmd(handle, UmeshuProtocol.LIFECYCLE_REQUEST_SHUTDOWN, Int.MAX_VALUE)
            }
            child?.let { process -> cleanup {
                if (process.isAlive && !process.waitFor(1500, TimeUnit.MILLISECONDS)) process.destroyForcibly()
                exitCode = process.waitFor()
            } }
            if (env != null && prefix != null) cleanup { prefixes.killWineServer(prefix, env) }
            if (attached) cleanup { onMain { surfaceView.detachSession() } }
            if (handle != 0L) cleanup { UmeshuHostBridge.nativeDestroyHostSession(handle) }
            socket?.let { cleanup { Files.deleteIfExists(it.toPath()) } }
            activePrefix = null
            activeProfile = null
        }
        val stopped = request.stopRequested
        val abnormal = !stopped && exitCode != 0
        val summary = when {
            failure != null -> failure?.message ?: failure.toString()
            stopped -> "Stopped $title"
            abnormal -> "$title exited with code $exitCode"
            else -> "$title exited normally"
        }
        val reportError = logDir?.let { dir -> runCatching {
            writeReport(dir, title, profile, exitCode, abnormal, stopped, summary)
        }.exceptionOrNull() }
        val detail = if (reportError == null) summary else "$summary. Could not write session report: ${reportError.message}"
        publish(if (failure != null) State.Failed(title, detail, logDir) else State.Exited(title, exitCode, abnormal, detail, logDir))
    }

    private fun resolveVirtualDesktop(): Pair<Int, Int> {
        val bounds = runCatching {
            context.getSystemService(WindowManager::class.java)?.maximumWindowMetrics?.bounds
        }.getOrNull()
        val (rawW, rawH) = if (bounds != null && bounds.width() > 0 && bounds.height() > 0) {
            bounds.width() to bounds.height()
        } else {
            val metrics = context.resources.displayMetrics
            metrics.widthPixels to metrics.heightPixels
        }
        val landW = maxOf(rawW, rawH)
        val landH = minOf(rawW, rawH)
        return maxOf(landW, 1920) to maxOf(landH, 1080)
    }

    private fun processId(process: Process): Int {
        val textPid = Regex("\\bpid=(\\d+)").find(process.toString())?.groupValues?.get(1)?.toIntOrNull()
        return textPid ?: runCatching {
            process.javaClass.getDeclaredField("pid").apply { isAccessible = true }.getInt(process)
        }.getOrDefault(-1)
    }

    private fun writeReport(logDir: File, title: String, profile: GameProfile?, exitCode: Int?, abnormal: Boolean, stopped: Boolean, summary: String) {
        fun tail(name: String): String {
            val file = File(logDir, name)
            if (!file.isFile) return ""
            return RandomAccessFile(file, "r").use { input ->
                val length = input.length()
                val size = minOf(length, 8192L).toInt()
                input.seek(length - size)
                String(ByteArray(size).also(input::readFully), Charsets.UTF_8)
            }
        }
        val reports = File(logDir.parentFile?.parentFile, "reports")
        Files.createDirectories(reports.toPath())
        val json = JSONObject().put("title", title).put("profile", profile?.toJson() ?: JSONObject.NULL)
            .put("gameDir", profile?.gameDir?.path ?: JSONObject.NULL).put("exitCode", exitCode ?: JSONObject.NULL)
            .put("abnormal", abnormal).put("stopRequested", stopped).put("summary", summary).put("logDir", logDir.path)
            .put("stdoutTail", tail("stdout.log")).put("stderrTail", tail("stderr.log"))
        val target = File(reports, "game-${logDir.name}.json")
        val temp = File.createTempFile(".session-", null, reports)
        try {
            temp.writeText(json.toString(2))
            android.system.Os.rename(temp.path, target.path)
        } finally { temp.delete() }
    }

    private companion object {
        val ownership = Any()
        var latest: Request? = null
        val sessionLock = ReentrantLock(true)
    }
}
