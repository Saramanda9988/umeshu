package io.umeshu.mobile.automation

import java.io.File
import java.nio.file.Files
import java.nio.file.LinkOption

/**
 * Validated automation session configuration loaded from `<DIR>/config.json`.
 */
data class AutomationConfig(
    val exe: String?,
    val args: List<String>,
    val settingsJson: JsonObject,
    val title: String,
    val prefixId: String,
    val replayInputsFile: File?,
    val recordInputs: Boolean,
    val unattended: Boolean,
)

object AutomationConfigParser {
    private const val MAX_CONFIG_BYTES = 256 * 1024
    private const val MAX_ARGS = 256
    private const val MAX_ARG_LENGTH = 4096
    private const val MAX_TITLE_LENGTH = 120
    const val DEFAULT_PREFIX_ID = "prefix"

    private val FORBIDDEN_ENV_KEYS = setOf(
        "WINEPREFIX",
        "WINELOADER",
        "WINESERVER",
        "UMESHU_HOST_SOCKET",
        "UMESHU_DIAGNOSTIC_SOCKET",
        "HOME",
        "TMPDIR",
        "LD_PRELOAD",
        "LD_LIBRARY_PATH",
    )

    fun load(layout: AutomationLayout): AutomationConfig {
        require(Files.isDirectory(layout.runDir.toPath(), LinkOption.NOFOLLOW_LINKS)) {
            "Missing automation directory for run_id=${layout.runId}"
        }
        require(Files.isRegularFile(layout.configFile.toPath(), LinkOption.NOFOLLOW_LINKS)) {
            "Missing config.json in automation directory"
        }
        val size = Files.size(layout.configFile.toPath())
        require(size <= MAX_CONFIG_BYTES) {
            "config.json exceeds maximum allowed size"
        }
        val rawText = layout.configFile.readText(Charsets.UTF_8)
        return parse(rawText, layout)
    }

    fun parse(rawJson: String, layout: AutomationLayout): AutomationConfig {
        require(Files.isDirectory(layout.gameDir.toPath(), LinkOption.NOFOLLOW_LINKS)) {
            "Missing game directory in automation directory"
        }
        val root = AutomationJson.parseObject(rawJson)

        val rawExe = when (val exeVal = root["exe"]) {
            null, JsonNull -> null
            is JsonString -> exeVal.value.trim().takeIf { it.isNotEmpty() }
                ?: throw IllegalArgumentException("config.exe must not be blank")
            else -> throw IllegalArgumentException("config.exe must be a string")
        }

        val args = when (val argsVal = root["args"]) {
            null, JsonNull -> emptyList()
            is JsonArray -> {
                require(argsVal.size <= MAX_ARGS) { "config.args exceeds maximum count ($MAX_ARGS)" }
                argsVal.elements.mapIndexed { idx, elem ->
                    val str = (elem as? JsonString)?.value
                        ?: throw IllegalArgumentException("config.args[$idx] must be a string")
                    require(str.length <= MAX_ARG_LENGTH && '\u0000' !in str) {
                        "config.args[$idx] contains forbidden characters or exceeds length limit"
                    }
                    str
                }
            }
            else -> throw IllegalArgumentException("config.args must be a string array")
        }

        val rawSettings = when (val settingsVal = root["settings"]) {
            null, JsonNull -> JsonObject()
            is JsonObject -> settingsVal
            else -> throw IllegalArgumentException("config.settings must be an object")
        }

        val title = when (val titleVal = root["title"]) {
            null, JsonNull -> layout.runId
            is JsonString -> titleVal.value.trim().take(MAX_TITLE_LENGTH).ifBlank { layout.runId }
            else -> throw IllegalArgumentException("config.title must be a string")
        }

        val replayFileName = when (val replayVal = root["replay_inputs"]) {
            null, JsonNull -> null
            is JsonString -> replayVal.value.trim().takeIf { it.isNotEmpty() }
                ?: throw IllegalArgumentException("config.replay_inputs must not be blank")
            else -> throw IllegalArgumentException("config.replay_inputs must be a string")
        }
        val replayInputsFile = replayFileName?.let { name ->
            val file = AutomationPaths.resolveRunFile(layout.runDir, name)
            require(Files.isRegularFile(file.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                "Missing replay_inputs file: $name"
            }
            file
        }

        val explicitRecord = when (val recVal = root["record_inputs"]) {
            null, JsonNull -> null
            is JsonBool -> recVal.value
            else -> throw IllegalArgumentException("config.record_inputs must be a boolean")
        }
        val recordInputs = explicitRecord ?: false

        // Validate executable path strictly inside layout.gameDir (read-only game copy).
        val settingsExe = when (val v = rawSettings["executable"]) {
            null, JsonNull -> null
            is JsonString -> v.value.trim().takeIf { it.isNotEmpty() }
                ?: throw IllegalArgumentException("settings.executable must not be blank")
            else -> throw IllegalArgumentException("settings.executable must be a string")
        }
        val effectiveExe = rawExe ?: settingsExe
        val normalizedExe = effectiveExe?.let { rel ->
            val resolved = AutomationPaths.resolveInsideDir(layout.gameDir, rel, allowSelfDot = false)
            require(Files.isRegularFile(resolved.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                "Configured executable not found in game directory"
            }
            layout.gameDir.canonicalFile.toPath().relativize(resolved.toPath()).toString().replace('\\', '/')
        }

        // Validate working_dir stays strictly inside layout.gameDir.
        val normalizedWorkDir = when (val v = rawSettings["working_dir"]) {
            null, JsonNull -> null
            is JsonString -> {
                val resolved = AutomationPaths.resolveInsideDir(layout.gameDir, v.value, allowSelfDot = true)
                require(Files.isDirectory(resolved.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                    "Configured working_dir not found in game directory"
                }
                val gamePath = layout.gameDir.canonicalFile.toPath()
                if (resolved.toPath() == gamePath) "." else gamePath.relativize(resolved.toPath()).toString().replace('\\', '/')
            }
            else -> throw IllegalArgumentException("settings.working_dir must be a string")
        }

        // Force an isolated, validated prefix_id under layout.prefixRoot.
        val prefixId = when (val v = rawSettings["prefix_id"]) {
            null, JsonNull -> DEFAULT_PREFIX_ID
            is JsonString -> AutomationPaths.validatePrefixId(v.value.trim())
            else -> throw IllegalArgumentException("settings.prefix_id must be a string")
        }

        // Reject disc_images that escape gameDir or use absolute paths.
        val validatedDiscs = when (val v = rawSettings["disc_images"]) {
            null, JsonNull -> null
            is JsonArray -> {
                v.elements.mapIndexed { idx, elem ->
                    val str = (elem as? JsonString)?.value
                        ?: throw IllegalArgumentException("settings.disc_images[$idx] must be a string")
                    val resolved = AutomationPaths.resolveInsideDir(layout.gameDir, str, allowSelfDot = false)
                    require(Files.isRegularFile(resolved.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                        "Configured disc image not found in game directory"
                    }
                    layout.gameDir.canonicalFile.toPath().relativize(resolved.toPath()).toString().replace('\\', '/')
                }
            }
            else -> throw IllegalArgumentException("settings.disc_images must be a string array")
        }

        // Reject forbidden or executor-owned environment overrides.
        when (val envVal = rawSettings["env_overrides"]) {
            null, JsonNull -> Unit
            is JsonObject -> {
                for ((k, v) in envVal.fields) {
                    require(k.isNotBlank() && '\u0000' !in k && '=' !in k) {
                        "Invalid settings.env_overrides key"
                    }
                    require(k.uppercase() !in FORBIDDEN_ENV_KEYS) {
                        "Forbidden env_overrides key: $k"
                    }
                    val str = (v as? JsonString)?.value
                        ?: throw IllegalArgumentException("settings.env_overrides[$k] must be a string")
                    require('\u0000' !in str) { "Invalid NUL character in env_overrides[$k]" }
                }
            }
            else -> throw IllegalArgumentException("settings.env_overrides must be an object")
        }

        // Merge settings.extra_args + config.args cleanly.
        val settingsExtraArgs = when (val v = rawSettings["extra_args"]) {
            null, JsonNull -> emptyList()
            is JsonArray -> v.elements.mapIndexed { idx, elem ->
                val str = (elem as? JsonString)?.value
                    ?: throw IllegalArgumentException("settings.extra_args[$idx] must be a string")
                require(str.length <= MAX_ARG_LENGTH && '\u0000' !in str) {
                    "settings.extra_args[$idx] is invalid"
                }
                str
            }
            else -> throw IllegalArgumentException("settings.extra_args must be a string array")
        }
        val mergedArgs = settingsExtraArgs + args
        require(mergedArgs.size <= MAX_ARGS) { "Combined arguments exceed maximum count ($MAX_ARGS)" }

        val mergedSettings = LinkedHashMap(rawSettings.fields)
        if (normalizedExe != null) mergedSettings["executable"] = JsonString(normalizedExe)
        if (normalizedWorkDir != null) mergedSettings["working_dir"] = JsonString(normalizedWorkDir)
        mergedSettings["prefix_id"] = JsonString(prefixId)
        mergedSettings["extra_args"] = jsonStringArray(mergedArgs)
        if (validatedDiscs != null) mergedSettings["disc_images"] = jsonStringArray(validatedDiscs)

        return AutomationConfig(
            exe = normalizedExe,
            args = mergedArgs,
            settingsJson = JsonObject(mergedSettings),
            title = title,
            prefixId = prefixId,
            replayInputsFile = replayInputsFile,
            recordInputs = recordInputs,
            unattended = !recordInputs && root.optBoolean("unattended") == true,
        )
    }
}
