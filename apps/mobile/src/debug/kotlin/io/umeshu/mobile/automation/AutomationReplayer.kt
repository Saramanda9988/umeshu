package io.umeshu.mobile.automation

import java.io.File
import java.nio.file.Files
import java.nio.file.LinkOption

/**
 * Loads and replays recorded `<DIR>/inputs.ndjson` command streams using relative `at_ms` timing.
 */
object AutomationReplayer {
    private const val MAX_REPLAY_BYTES = 2 * 1024 * 1024
    private const val MAX_REPLAY_LINES = 20_000

    fun loadNdjson(file: File): List<TimedInput> {
        val path = file.toPath()
        AutomationPaths.rejectSymlinkIfExists(file)
        require(Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS)) {
            "Replay input file does not exist"
        }
        require(Files.size(path) <= MAX_REPLAY_BYTES) {
            "Replay input file exceeds maximum size"
        }
        return parseNdjson(file.readText(Charsets.UTF_8))
    }

    fun parseNdjson(content: String): List<TimedInput> {
        val result = mutableListOf<TimedInput>()
        content.lineSequence().forEachIndexed { idx, rawLine ->
            val line = rawLine.trim()
            if (line.isEmpty()) return@forEachIndexed
            require(result.size < MAX_REPLAY_LINES) {
                "Replay input exceeds maximum line count ($MAX_REPLAY_LINES)"
            }
            val parsed = try {
                AutomationProtocol.parseTimedInput(line)
            } catch (e: Exception) {
                throw IllegalArgumentException("Invalid input at line ${idx + 1}: ${e.message}", e)
            }
            result.add(parsed)
        }
        return result
    }

    /**
     * Replays [inputs] sequentially against [target], sleeping for relative `at_ms` deltas.
     * Stops early if [isCancelled] becomes true or [sleepMs] returns false.
     * Returns the number of commands executed.
     */
    fun replay(
        inputs: List<TimedInput>,
        target: AutomationSessionTarget,
        sleepMs: (Long) -> Boolean = { ms ->
            try {
                if (ms > 0L) Thread.sleep(ms)
                true
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
                false
            }
        },
        isCancelled: () -> Boolean = { false },
    ): Int {
        var previousAtMs = 0L
        var executed = 0
        val keys = linkedSetOf<Int>()
        val buttons = linkedMapOf<MouseButton, AutomationCommand.MouseDown>()
        try {
            for (item in inputs) {
                if (isCancelled()) break
                val waitMs = (item.atMs - previousAtMs).coerceAtLeast(0L)
                if (item.atMs > previousAtMs) previousAtMs = item.atMs
                if (waitMs > 0L && !sleepMs(waitMs)) break
                if (isCancelled()) break
                val command = item.command
                if (command is AutomationCommand.KeyDown) keys.add(command.code)
                if (command is AutomationCommand.MouseDown) buttons[command.button] = command
                dispatchInput(command, target).getOrThrow()
                if (command is AutomationCommand.KeyUp) keys.remove(command.code)
                if (command is AutomationCommand.MouseUp) buttons.remove(command.button)
                executed++
            }
        } finally {
            // The same target can accept more commands after cancellation or a bad replay.
            for (key in keys.reversed()) runCatching { target.keyUp(key).getOrThrow() }
            for (down in buttons.values.reversed()) {
                runCatching { target.mouseUp(down.x, down.y, down.button).getOrThrow() }
            }
        }
        return executed
    }

    private fun dispatchInput(command: AutomationCommand, target: AutomationSessionTarget): Result<Unit> =
        when (command) {
            is AutomationCommand.Click -> target.click(command.x, command.y, command.button, command.holdMs)
            is AutomationCommand.Move -> target.move(command.x, command.y)
            is AutomationCommand.MouseDown -> target.mouseDown(command.x, command.y, command.button)
            is AutomationCommand.MouseUp -> target.mouseUp(command.x, command.y, command.button)
            is AutomationCommand.KeyDown -> target.keyDown(command.code)
            is AutomationCommand.KeyUp -> target.keyUp(command.code)
            is AutomationCommand.Key -> target.key(command.code, command.holdMs)
            is AutomationCommand.Text -> target.text(command.text)
            AutomationCommand.Capture,
            AutomationCommand.Stats,
            AutomationCommand.Stop,
            is AutomationCommand.Replay,
            -> Result.failure(IllegalArgumentException("Unsupported command inside replay sequence"))
        }
}
