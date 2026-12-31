package io.umeshu.mobile.automation

import java.io.File
import java.nio.charset.StandardCharsets
import java.nio.file.Files
import java.nio.file.LinkOption
import java.util.concurrent.atomic.AtomicBoolean

enum class MouseButton(val wire: String, val protocolId: Int) {
    LEFT("left", 1),
    RIGHT("right", 2),
    MIDDLE("middle", 3);

    companion object {
        fun parse(value: JsonValue?): MouseButton = when (value) {
            null, JsonNull -> LEFT
            is JsonString -> entries.firstOrNull { it.wire.equals(value.value.trim(), ignoreCase = true) }
                ?: throw IllegalArgumentException("Invalid mouse button: ${value.value}")
            is JsonNumber -> {
                val id = value.asExactInt()
                    ?: throw IllegalArgumentException("Mouse button must be an integer or string")
                entries.firstOrNull { it.protocolId == id }
                    ?: throw IllegalArgumentException("Mouse button out of range (1..3): $id")
            }
            else -> throw IllegalArgumentException("Mouse button must be a string or integer")
        }
    }
}

class AutomationBlocked(val code: String) : IllegalStateException(code)

sealed class AutomationCommand {
    data class Click(
        val x: Int,
        val y: Int,
        val button: MouseButton = MouseButton.LEFT,
        val holdMs: Long = DEFAULT_CLICK_HOLD_MS,
    ) : AutomationCommand()

    data class Move(val x: Int, val y: Int) : AutomationCommand()

    data class MouseDown(
        val x: Int,
        val y: Int,
        val button: MouseButton = MouseButton.LEFT,
    ) : AutomationCommand()

    data class MouseUp(
        val x: Int,
        val y: Int,
        val button: MouseButton = MouseButton.LEFT,
    ) : AutomationCommand()

    data class KeyDown(val code: Int) : AutomationCommand()
    data class KeyUp(val code: Int) : AutomationCommand()
    data class Key(val code: Int, val holdMs: Long = DEFAULT_KEY_HOLD_MS) : AutomationCommand()
    data class Text(val text: String) : AutomationCommand()
    data object Capture : AutomationCommand()
    data object Stats : AutomationCommand()
    data object Stop : AutomationCommand()
    data class Replay(
        val fileName: String? = null,
        val inlineInputs: List<TimedInput>? = null,
    ) : AutomationCommand()

    fun toInputJson(atMs: Long): JsonObject {
        val b = JsonObjectBuilder().put("at_ms", atMs)
        when (this) {
            is Click -> {
                b.put("cmd", "click").put("x", x).put("y", y)
                if (button != MouseButton.LEFT) b.put("button", button.wire)
                if (holdMs != DEFAULT_CLICK_HOLD_MS) b.put("hold_ms", holdMs)
            }
            is Move -> b.put("cmd", "move").put("x", x).put("y", y)
            is MouseDown -> {
                b.put("cmd", "mouse_down").put("x", x).put("y", y)
                if (button != MouseButton.LEFT) b.put("button", button.wire)
            }
            is MouseUp -> {
                b.put("cmd", "mouse_up").put("x", x).put("y", y)
                if (button != MouseButton.LEFT) b.put("button", button.wire)
            }
            is KeyDown -> b.put("cmd", "key_down").put("code", code)
            is KeyUp -> b.put("cmd", "key_up").put("code", code)
            is Key -> {
                b.put("cmd", "key").put("code", code)
                if (holdMs != DEFAULT_KEY_HOLD_MS) b.put("hold_ms", holdMs)
            }
            is Text -> b.put("cmd", "text").put("text", text)
            Capture, Stats, Stop, is Replay ->
                throw IllegalStateException("Command $this cannot be serialized as a recorded input")
        }
        return b.build()
    }

    companion object {
        const val DEFAULT_CLICK_HOLD_MS = 80L
        const val DEFAULT_KEY_HOLD_MS = 40L
        const val MAX_HOLD_MS = 2_000L
        const val MAX_TEXT_LENGTH = 4_096
        const val MIN_VK = 1
        const val MAX_VK = 255
    }
}

data class TimedInput(
    val atMs: Long,
    val command: AutomationCommand,
) {
    fun toJson(): JsonObject = command.toInputJson(atMs)
}

data class AutomationRequest(
    val id: JsonValue,
    val command: AutomationCommand,
)

data class CaptureOutcome(
    val frame: Long,
    val width: Int,
    val height: Int,
    val generation: Int,
    val source: String = "test",
)

data class AutomationMetrics(
    val state: String,
    val frame: Long = 0L,
    val generation: Int = 0,
    val contentWidth: Int = 0,
    val contentHeight: Int = 0,
    val viewWidth: Int = 0,
    val viewHeight: Int = 0,
    val surfaceReady: Boolean = false,
    val peerCount: Int = 0,
    val rendererPid: Int? = null,
    val winePid: Int? = null,
    val deduplicatedFrames: Long = 0L,
    val incrementalFrames: Long = 0L,
    val fullFrames: Long = 0L,
    val lastDirtyTiles: Int = 0,
    val lastTotalTiles: Int = 0,
    val presenterActive: Boolean = false,
    val backend: String = "cpu",
    val scaling: String = "fit",
    val upscaler: String = "off",
    val audioSamples: Long? = null,
    val audioUnderruns: Long? = null,
) {
    fun effectiveWidth(): Int = if (contentWidth > 0) contentWidth else viewWidth
    fun effectiveHeight(): Int = if (contentHeight > 0) contentHeight else viewHeight

    fun appendFields(builder: JsonObjectBuilder) {
        builder
            .put("state", state)
            .put("frame", frame)
            .put("presented_frames", frame)
            .put("generation", generation)
            .put("width", effectiveWidth())
            .put("height", effectiveHeight())
            .put("content_width", contentWidth)
            .put("content_height", contentHeight)
            .put("view_width", viewWidth)
            .put("view_height", viewHeight)
            .put("surface_ready", surfaceReady)
            .put("peer_count", peerCount)
            .put("renderer_pid", rendererPid)
            .put("wine_pid", winePid)
            .put("deduplicated_frames", deduplicatedFrames)
            .put("incremental_frames", incrementalFrames)
            .put("full_frames", fullFrames)
            .put("last_dirty_tiles", lastDirtyTiles)
            .put("last_total_tiles", lastTotalTiles)
            .put("presenter_active", presenterActive)
            .put("backend", backend)
            .put("scaling", scaling)
            .put("upscaler", upscaler)
        audioSamples?.let { builder.put("audio_samples", it) }
        audioUnderruns?.let { builder.put("audio_underruns", it) }
    }
}

/**
 * Platform bridge consumed by [AutomationController] and [AutomationReplayer].
 * Implemented by [AutomationActivity] on Android and by fakes in JVM unit tests.
 */
interface AutomationSessionTarget {
    fun currentMetrics(): AutomationMetrics
    fun move(x: Int, y: Int): Result<Unit>
    fun mouseDown(x: Int, y: Int, button: MouseButton): Result<Unit>
    fun mouseUp(x: Int, y: Int, button: MouseButton): Result<Unit>
    fun click(x: Int, y: Int, button: MouseButton, holdMs: Long): Result<Unit>
    fun keyDown(vkCode: Int): Result<Unit>
    fun keyUp(vkCode: Int): Result<Unit>
    fun key(vkCode: Int, holdMs: Long): Result<Unit>
    fun text(value: String): Result<Unit>
    fun capture(targetFile: File): Result<CaptureOutcome>
    fun stop(): Result<Unit>
}

object AutomationProtocol {
    const val MAX_REQUEST_BYTES = 256 * 1024

    fun parseRequest(rawJson: String): AutomationRequest {
        val obj = AutomationJson.parseObject(rawJson)
        val id = extractId(obj)
        val command = parseCommand(obj, allowControlCommands = true)
        return AutomationRequest(id, command)
    }

    fun parseTimedInput(rawJson: String): TimedInput {
        val obj = AutomationJson.parseObject(rawJson)
        val atMs = requireNonNegativeLong(obj, "at_ms")
        val command = parseCommand(obj, allowControlCommands = false)
        return TimedInput(atMs, command)
    }

    internal fun tryExtractId(rawJson: String): JsonValue {
        return runCatching {
            val obj = AutomationJson.parseObject(rawJson)
            obj["id"]?.takeIf { it is JsonNumber || it is JsonString } ?: JsonNull
        }.getOrDefault(JsonNull)
    }

    private fun extractId(obj: JsonObject): JsonValue {
        val id = obj["id"] ?: throw IllegalArgumentException("Missing required field: id")
        when (id) {
            is JsonNumber -> {
                require(id.asExactLong() != null) { "Request id must be an integer" }
                return id
            }
            else -> throw IllegalArgumentException("Request id must be an integer")
        }
    }

    internal fun parseCommand(obj: JsonObject, allowControlCommands: Boolean): AutomationCommand {
        val cmd = obj.optString("cmd")?.trim()
            ?.takeIf { it.isNotEmpty() }
            ?: throw IllegalArgumentException("Missing required string field: cmd")
        return when (cmd) {
            "click" -> AutomationCommand.Click(
                x = requireNonNegativeInt(obj, "x"),
                y = requireNonNegativeInt(obj, "y"),
                button = MouseButton.parse(obj["button"]),
                holdMs = optionalHoldMs(obj, AutomationCommand.DEFAULT_CLICK_HOLD_MS),
            )
            "move" -> AutomationCommand.Move(
                x = requireNonNegativeInt(obj, "x"),
                y = requireNonNegativeInt(obj, "y"),
            )
            "mouse_down" -> AutomationCommand.MouseDown(
                x = requireNonNegativeInt(obj, "x"),
                y = requireNonNegativeInt(obj, "y"),
                button = MouseButton.parse(obj["button"]),
            )
            "mouse_up" -> AutomationCommand.MouseUp(
                x = requireNonNegativeInt(obj, "x"),
                y = requireNonNegativeInt(obj, "y"),
                button = MouseButton.parse(obj["button"]),
            )
            "key_down" -> AutomationCommand.KeyDown(code = requireVkCode(obj))
            "key_up" -> AutomationCommand.KeyUp(code = requireVkCode(obj))
            "key" -> AutomationCommand.Key(
                code = requireVkCode(obj),
                holdMs = optionalHoldMs(obj, AutomationCommand.DEFAULT_KEY_HOLD_MS),
            )
            "text" -> {
                val text = obj.optString("text")
                    ?: throw IllegalArgumentException("Missing required string field: text")
                require(text.isNotEmpty()) { "text must not be empty" }
                require(text.length <= AutomationCommand.MAX_TEXT_LENGTH) {
                    "text exceeds maximum length (${AutomationCommand.MAX_TEXT_LENGTH})"
                }
                require('\u0000' !in text) { "text must not contain NUL characters" }
                AutomationCommand.Text(text)
            }
            "capture" -> {
                require(allowControlCommands) { "capture is not allowed inside recorded input sequences" }
                AutomationCommand.Capture
            }
            "stats" -> {
                require(allowControlCommands) { "stats is not allowed inside recorded input sequences" }
                AutomationCommand.Stats
            }
            "stop" -> {
                require(allowControlCommands) { "stop is not allowed inside recorded input sequences" }
                AutomationCommand.Stop
            }
            "replay" -> {
                require(allowControlCommands) { "Nested replay is not allowed" }
                val file = when (val v = obj["file"]) {
                    null, JsonNull -> null
                    is JsonString -> v.value.trim().takeIf { it.isNotEmpty() }
                        ?: throw IllegalArgumentException("replay.file must not be blank")
                    else -> throw IllegalArgumentException("replay.file must be a string")
                }
                val inlineInputs = when (val v = obj["inputs"]) {
                    null, JsonNull -> null
                    is JsonArray -> v.elements.mapIndexed { idx, elem ->
                        val itemObj = elem as? JsonObject
                            ?: throw IllegalArgumentException("replay.inputs[$idx] must be an object")
                        val atMs = requireNonNegativeLong(itemObj, "at_ms")
                        val subCmd = parseCommand(itemObj, allowControlCommands = false)
                        TimedInput(atMs, subCmd)
                    }
                    else -> throw IllegalArgumentException("replay.inputs must be an array")
                }
                require((file != null) xor (inlineInputs != null)) {
                    "replay requires exactly one of 'file' or 'inputs'"
                }
                AutomationCommand.Replay(fileName = file, inlineInputs = inlineInputs)
            }
            else -> throw IllegalArgumentException("Unknown command: $cmd")
        }
    }

    private fun requireNonNegativeInt(obj: JsonObject, key: String): Int {
        val num = (obj[key] as? JsonNumber)?.asExactInt()
            ?: throw IllegalArgumentException("Missing or non-integer field: $key")
        require(num >= 0) { "Field '$key' must be non-negative" }
        return num
    }

    private fun requireNonNegativeLong(obj: JsonObject, key: String): Long {
        val num = (obj[key] as? JsonNumber)?.asExactLong()
            ?: throw IllegalArgumentException("Missing or non-integer field: $key")
        require(num >= 0L) { "Field '$key' must be non-negative" }
        return num
    }

    private fun requireVkCode(obj: JsonObject): Int {
        val code = (obj["code"] as? JsonNumber)?.asExactInt()
            ?: throw IllegalArgumentException("Missing or non-integer field: code")
        require(code in AutomationCommand.MIN_VK..AutomationCommand.MAX_VK) {
            "Windows VK code out of range (${AutomationCommand.MIN_VK}..${AutomationCommand.MAX_VK}): $code"
        }
        return code
    }

    private fun optionalHoldMs(obj: JsonObject, defaultMs: Long): Long {
        val raw = obj["hold_ms"] ?: return defaultMs
        if (raw === JsonNull) return defaultMs
        val value = (raw as? JsonNumber)?.asExactLong()
            ?: throw IllegalArgumentException("Field 'hold_ms' must be an integer")
        require(value in 0L..AutomationCommand.MAX_HOLD_MS) {
            "Field 'hold_ms' out of range (0..${AutomationCommand.MAX_HOLD_MS})"
        }
        return value
    }

    fun okResponse(id: JsonValue, extra: JsonObjectBuilder.() -> Unit = {}): JsonObject =
        jsonObject {
            put("id", id)
            put("ok", true)
            extra()
        }

    fun errorResponse(id: JsonValue, message: String): JsonObject =
        jsonObject {
            put("id", id)
            put("ok", false)
            put("error", message.ifBlank { "Command failed" })
        }
}

/**
 * Polls `<DIR>/request.json`, removes it BEFORE executing the command, and atomically writes
 * `<DIR>/response.json` with matching `id`, `ok`, optional `error`, and result fields.
 */
class AutomationController(
    private val layout: AutomationLayout,
    private val target: AutomationSessionTarget,
    private val sanitizeError: (String) -> String = { it },
    private val sleepMs: (Long) -> Boolean = { ms ->
        try {
            if (ms > 0L) Thread.sleep(ms)
            true
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
            false
        }
    },
    private val isCancelled: () -> Boolean = { false },
) {
    /**
     * Checks for a pending `request.json`. If found, consumes (deletes) it first, executes the
     * command, writes `response.json` atomically, and returns `true`.
     */
    fun pollOnce(): Boolean {
        val reqPath = layout.requestFile.toPath()
        if (!Files.exists(reqPath, LinkOption.NOFOLLOW_LINKS)) return false

        if (Files.isSymbolicLink(reqPath)) {
            runCatching { Files.deleteIfExists(reqPath) }
            writeResponse(AutomationProtocol.errorResponse(JsonNull, "Refusing symbolic link request.json"))
            return true
        }
        if (!Files.isRegularFile(reqPath, LinkOption.NOFOLLOW_LINKS)) {
            writeResponse(AutomationProtocol.errorResponse(JsonNull, "request.json is not a regular file"))
            return true
        }

        val rawBytes: ByteArray
        try {
            val size = Files.size(reqPath)
            if (size > AutomationProtocol.MAX_REQUEST_BYTES) {
                Files.deleteIfExists(reqPath)
                writeResponse(
                    AutomationProtocol.errorResponse(
                        JsonNull,
                        "request.json exceeds maximum allowed size (${AutomationProtocol.MAX_REQUEST_BYTES} bytes)",
                    ),
                )
                return true
            }
            rawBytes = Files.readAllBytes(reqPath)
        } catch (e: Exception) {
            // File may have been replaced concurrently; delete if still present and report cleanly.
            runCatching { Files.deleteIfExists(reqPath) }
            writeResponse(
                AutomationProtocol.errorResponse(
                    JsonNull,
                    sanitizeError("Failed to read request.json: ${e.message ?: e.javaClass.simpleName}"),
                ),
            )
            return true
        }

        // Contract: remove request.json BEFORE executing or writing response.json.
        runCatching { Files.deleteIfExists(reqPath) }

        val rawText = String(rawBytes, StandardCharsets.UTF_8)
        val response = executeRawRequest(rawText)
        writeResponse(response)
        return true
    }

    fun executeRawRequest(rawText: String): JsonObject {
        val request = try {
            AutomationProtocol.parseRequest(rawText)
        } catch (e: Exception) {
            val fallbackId = AutomationProtocol.tryExtractId(rawText)
            return AutomationProtocol.errorResponse(
                fallbackId,
                sanitizeError(e.message ?: "Malformed request"),
            )
        }
        return execute(request)
    }

    fun execute(request: AutomationRequest): JsonObject {
        val id = request.id
        return try {
            when (val cmd = request.command) {
                is AutomationCommand.Move -> {
                    target.move(cmd.x, cmd.y).getOrThrow()
                    AutomationProtocol.okResponse(id) {
                        put("x", cmd.x)
                        put("y", cmd.y)
                    }
                }
                is AutomationCommand.MouseDown -> {
                    target.mouseDown(cmd.x, cmd.y, cmd.button).getOrThrow()
                    AutomationProtocol.okResponse(id) {
                        put("x", cmd.x)
                        put("y", cmd.y)
                        put("button", cmd.button.wire)
                    }
                }
                is AutomationCommand.MouseUp -> {
                    target.mouseUp(cmd.x, cmd.y, cmd.button).getOrThrow()
                    AutomationProtocol.okResponse(id) {
                        put("x", cmd.x)
                        put("y", cmd.y)
                        put("button", cmd.button.wire)
                    }
                }
                is AutomationCommand.Click -> {
                    target.click(cmd.x, cmd.y, cmd.button, cmd.holdMs).getOrThrow()
                    AutomationProtocol.okResponse(id) {
                        put("x", cmd.x)
                        put("y", cmd.y)
                        put("button", cmd.button.wire)
                    }
                }
                is AutomationCommand.KeyDown -> {
                    target.keyDown(cmd.code).getOrThrow()
                    AutomationProtocol.okResponse(id) { put("code", cmd.code) }
                }
                is AutomationCommand.KeyUp -> {
                    target.keyUp(cmd.code).getOrThrow()
                    AutomationProtocol.okResponse(id) { put("code", cmd.code) }
                }
                is AutomationCommand.Key -> {
                    target.key(cmd.code, cmd.holdMs).getOrThrow()
                    AutomationProtocol.okResponse(id) { put("code", cmd.code) }
                }
                is AutomationCommand.Text -> {
                    target.text(cmd.text).getOrThrow()
                    AutomationProtocol.okResponse(id)
                }
                AutomationCommand.Capture -> {
                    val out = target.capture(layout.frameFile).getOrThrow()
                    AutomationProtocol.okResponse(id) {
                        put("frame", out.frame)
                        put("width", out.width)
                        put("height", out.height)
                        put("generation", out.generation)
                        put("source", out.source)
                    }
                }
                AutomationCommand.Stats -> {
                    val metrics = target.currentMetrics()
                    AutomationProtocol.okResponse(id) {
                        metrics.appendFields(this)
                    }
                }
                AutomationCommand.Stop -> {
                    target.stop().getOrThrow()
                    AutomationProtocol.okResponse(id)
                }
                is AutomationCommand.Replay -> {
                    val inputs = when {
                        cmd.inlineInputs != null -> cmd.inlineInputs
                        cmd.fileName != null -> {
                            val replayFile = AutomationPaths.resolveRunFile(layout.runDir, cmd.fileName)
                            AutomationReplayer.loadNdjson(replayFile)
                        }
                        else -> emptyList()
                    }
                    val count = AutomationReplayer.replay(
                        inputs = inputs,
                        target = target,
                        sleepMs = sleepMs,
                        isCancelled = isCancelled,
                    )
                    AutomationProtocol.okResponse(id) {
                        put("replayed", count)
                    }
                }
            }
        } catch (e: AutomationBlocked) {
            jsonObject {
                put("id", id)
                put("ok", false)
                put("blocked", true)
                put("code", e.code)
                put("error", e.code)
            }
        } catch (e: Exception) {
            AutomationProtocol.errorResponse(
                id,
                sanitizeError(e.message ?: e.javaClass.simpleName),
            )
        }
    }

    private fun writeResponse(response: JsonObject) {
        AutomationPaths.writeTextAtomically(layout.responseFile, response.toJsonString() + "\n")
    }
}

/**
 * Writes raw session lifecycle events to `<DIR>/events.ndjson` and the terminal `exited` object
 * atomically to `<DIR>/result.json`.
 */
class AutomationEventSink(
    private val layout: AutomationLayout,
    val sessionId: String,
    private val sanitizeText: (String) -> String = { it },
) {
    private val writeLock = Any()
    private val preparingEmitted = AtomicBoolean(false)
    private val launchedEmitted = AtomicBoolean(false)
    private val terminalWritten = AtomicBoolean(false)
    @Volatile private var lastLogDirRel: String? = null

    fun hasTerminalResult(): Boolean = terminalWritten.get()

    fun emitPreparing(prefixDir: File?, logDir: File?): JsonObject? {
        if (!preparingEmitted.compareAndSet(false, true)) return null
        val logDirRel = logDir?.let { safeRel(it) }
        val prefixDirRel = prefixDir?.let { safeRel(it) }
        lastLogDirRel = logDirRel
        val event = jsonObject {
            put("event", "preparing")
            put("session_id", sessionId)
            put("prefix_dir", prefixDirRel)
            put("log_dir", logDirRel)
        }
        appendEvent(event)
        return event
    }

    fun emitLaunched(pid: Int?): JsonObject? {
        if (!launchedEmitted.compareAndSet(false, true)) return null
        val event = jsonObject {
            put("event", "launched")
            put("pid", pid?.takeIf { it > 0 })
            put("session_id", sessionId)
        }
        appendEvent(event)
        return event
    }

    fun emitDiagnostic(raw: String) {
        if (terminalWritten.get()) return
        val diagnostic = sanitizeJsonObject(AutomationJson.parseObject(raw))
        appendEvent(jsonObject {
            put("event", "diagnostic")
            put("session_id", sessionId)
            put("diagnostic", diagnostic)
        })
    }

    fun emitExited(
        exitCode: Int?,
        abnormal: Boolean,
        stopped: Boolean,
        summary: String,
        logDir: File?,
        nativeDiagnosticsJson: String? = null,
        errorPhase: String? = null,
        errorCode: String? = null,
        replayError: String? = null,
    ): JsonObject? {
        if (!terminalWritten.compareAndSet(false, true)) return null
        val cleanSummary = sanitizeText(summary).ifBlank {
            when {
                stopped -> "Stopped"
                abnormal -> "Session failed"
                else -> "Exited normally"
            }
        }
        val logDirRel = logDir?.let { safeRel(it) } ?: lastLogDirRel
        val diagnostics = buildDiagnostics(
            nativeDiagnosticsJson = nativeDiagnosticsJson,
            exitCode = exitCode,
            abnormal = abnormal,
            stopped = stopped,
            summary = cleanSummary,
            errorPhase = errorPhase,
            errorCode = errorCode,
        )
        val exited = jsonObject {
            put("event", "exited")
            put("session_id", sessionId)
            put("summary", cleanSummary)
            put("diagnostics", diagnostics)
            put("exit_code", exitCode)
            put("signal", null as Int?)
            put("stopped", diagnostics.optBoolean("stopped") ?: stopped)
            put("abnormal", abnormal)
            put("handed_off", diagnostics.optBoolean("handed_off") ?: false)
            put("private_server_stopped", diagnostics.optBoolean("private_server_stopped"))
            put("report_saved", diagnostics.optBoolean("report_saved"))
            putIfNotNull("automation_error", replayError?.let(sanitizeText))
            put("log_dir", logDirRel)
        }
        synchronized(writeLock) {
            AutomationPaths.appendLine(layout.eventsFile, exited.toJsonString())
            AutomationPaths.writeTextAtomically(layout.resultFile, exited.toJsonString() + "\n")
        }
        return exited
    }

    private fun safeRel(dir: File): String? = runCatching {
        AutomationPaths.toSafeDataDirRelative(layout.dataDir, dir)
    }.getOrNull()

    private fun appendEvent(event: JsonObject) {
        synchronized(writeLock) {
            AutomationPaths.appendLine(layout.eventsFile, event.toJsonString())
        }
    }

    private fun buildDiagnostics(
        nativeDiagnosticsJson: String?,
        exitCode: Int?,
        abnormal: Boolean,
        stopped: Boolean,
        summary: String,
        errorPhase: String?,
        errorCode: String?,
    ): JsonObject {
        val parsedNative = nativeDiagnosticsJson?.let {
            runCatching { AutomationJson.parseObject(it) }.getOrNull()
        }
        // If `:umeshu` already produces the structured cross-platform diagnostics schema, preserve it.
        if (parsedNative != null && parsedNative.optInt("schema_version") != null && parsedNative.optArray("events") != null) {
            return sanitizeJsonObject(parsedNative)
        }

        val missingDlls = parsedNative?.optArray("missing_runtime_dlls") ?: JsonArray()
        val presenterDiag = parsedNative?.optObject("presenter_diagnostic")?.let(::sanitizeJsonObject)

        val events = mutableListOf<JsonValue>()
        var nextId = 1L
        var primaryId: Long? = null

        if (presenterDiag != null) {
            val recovered = presenterDiag.optBoolean("recovered") ?: false
            val id = nextId++
            events.add(
                jsonObject {
                    put("id", id)
                    put("source", "host.presenter")
                    put("phase", presenterDiag.optString("phase") ?: "present")
                    put("code", presenterDiag.optString("error_kind") ?: "presenter.error")
                    put("severity", if (recovered) "warning" else "error")
                    put("evidence", "host")
                    put("recovered", recovered)
                    putIfNotNull("message", presenterDiag.optString("message"))
                },
            )
            if (!stopped && abnormal && !recovered && primaryId == null) {
                primaryId = id
            }
        }

        if (!stopped && abnormal) {
            val id = nextId++
            val code = errorCode ?: if (exitCode != null && exitCode != 0) "host.process.exit" else "host.session.failed"
            val phase = errorPhase ?: if (exitCode != null) "run" else "session"
            val event = jsonObject {
                put("id", id)
                put("source", "host")
                put("phase", phase)
                put("code", code)
                put("severity", "error")
                put("evidence", "host")
                put("message", summary)
                if (exitCode != null && exitCode != 0) {
                    put(
                        "native_code",
                        jsonObject {
                            put("domain", "exit_code")
                            put("value", exitCode)
                        },
                    )
                }
            }
            events.add(event)
            if (primaryId == null) primaryId = id
        }

        return jsonObject {
            put("schema_version", 1)
            put("coverage", "partial")
            put("primary_id", primaryId)
            put("dropped_count", 0)
            put("events", JsonArray(events))
            put("guest_failure", false)
            put("producer_seen", false)
            put("missing_runtime_dlls", sanitizeJsonArray(missingDlls))
            put("presenter_diagnostic", presenterDiag ?: JsonNull)
        }
    }

    private fun sanitizeJsonValue(value: JsonValue): JsonValue = when (value) {
        is JsonString -> JsonString(sanitizeText(value.value))
        is JsonObject -> sanitizeJsonObject(value)
        is JsonArray -> sanitizeJsonArray(value)
        else -> value
    }

    private fun sanitizeJsonObject(obj: JsonObject): JsonObject =
        JsonObject(obj.fields.mapValues { (_, v) -> sanitizeJsonValue(v) })

    private fun sanitizeJsonArray(arr: JsonArray): JsonArray =
        JsonArray(arr.elements.map(::sanitizeJsonValue))
}
