package io.umeshu.runtime

import org.json.JSONArray
import org.json.JSONObject

data class LaunchOverrides(
    val schemaVersion: Int = LAUNCH_SCHEMA_VERSION,
    val prefixId: String? = null,
    val extraArgs: List<String> = emptyList(),
    val envOverrides: Map<String, String> = emptyMap(),
    val dllOverrides: Map<String, String> = emptyMap(),
    val extraStageFiles: List<StageFile> = emptyList(),
    val extraWriteFiles: List<WriteFile> = emptyList(),
    val extraPreCommands: List<List<String>> = emptyList(),
    val scaling: ScalingMode? = null,
    val touchMode: TouchMode? = null,
    val fastForwardMode: FastForwardMode? = null,
    val frameRateCap: Int? = null,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("schema_version", schemaVersion)
        .put("prefix_id", prefixId ?: JSONObject.NULL)
        .put("extra_args", JSONArray(extraArgs))
        .put("env_overrides", JSONObject(envOverrides))
        .put("dll_overrides", JSONObject(dllOverrides))
        .put("extra_stage_files", JSONArray(extraStageFiles.map { it.toJson() }))
        .put("extra_write_files", JSONArray(extraWriteFiles.map { it.toJson() }))
        .put("extra_pre_commands", JSONArray(extraPreCommands.map { JSONArray(it) }))
        .put("scaling", scaling?.wire ?: JSONObject.NULL)
        .put("touch_mode", touchMode?.wire ?: JSONObject.NULL)
        .put("fast_forward_mode", fastForwardMode?.wire ?: JSONObject.NULL)
        .put("frame_rate_cap", frameRateCap ?: JSONObject.NULL)

    fun applyTo(plan: LaunchPlan): LaunchPlan {
        require(schemaVersion == LAUNCH_SCHEMA_VERSION) { "Unsupported launch overrides version $schemaVersion" }
        val env = (plan.env + envOverrides).toMutableMap()
        if (dllOverrides.isNotEmpty()) {
            val modes = linkedMapOf<String, String>()
            fun setModes(names: String, mode: String) {
                for (name in names.split(',')) modes[name.trim().lowercase()] = mode
            }
            val existing = env["WINEDLLOVERRIDES"].orEmpty()
            if (existing.isNotEmpty()) {
                for (entry in existing.split(';')) {
                    require('=' in entry) { "Missing '=' in WINEDLLOVERRIDES entry: $entry" }
                    setModes(entry.substringBefore('='), entry.substringAfter('='))
                }
            }
            dllOverrides.forEach(::setModes)
            env["WINEDLLOVERRIDES"] = modes.entries.joinToString(";") { (name, mode) -> "$name=$mode" }
        }

        var writes = plan.writeFiles + extraWriteFiles
        var controls = plan.liveControls
        if (frameRateCap != null) {
            require(frameRateCap == 0 || frameRateCap in 15..120) { "Frame rate cap must be 0 or 15..120" }
            controls = controls.copy(initialTargetFps = frameRateCap)
            if (plan.useTurnip || plan.env["UMESHU_GL_NATIVE"] == "1") {
                env["UMESHU_TARGET_FPS"] = frameRateCap.toString()
            }
            writes = writes.map { file ->
                val contents = when {
                    file.targetInPrefix == controls.targetFpsFile -> "$frameRateCap\n"
                    file.targetInPrefix.endsWith("/ddraw.ini") ->
                        file.contents.replace(Regex("(?im)^([ \\t]*maxfps[ \\t]*=)[^\\r\\n]*")) {
                            "${it.groupValues[1]}$frameRateCap"
                        }
                    file.targetInPrefix == "dxvk.conf" && !plan.useTurnip ->
                        file.contents.replace(Regex("(?m)^((?:dxgi|d3d9)\\.maxFrameRate[ \\t]*=)[^\\r\\n]*")) {
                            "${it.groupValues[1]} $frameRateCap"
                        }
                    else -> file.contents
                }
                file.copy(contents = contents)
            }
        }
        val updatedPresentation = plan.presentation.copy(
            scaling = scaling ?: plan.presentation.scaling,
            touchMode = touchMode ?: plan.presentation.touchMode,
            fastForwardMode = fastForwardMode ?: plan.presentation.fastForwardMode,
        )
        return plan.copy(
            prefixId = prefixId ?: plan.prefixId,
            args = plan.args + extraArgs,
            env = env,
            stageFiles = plan.stageFiles + extraStageFiles,
            writeFiles = writes,
            preCommands = plan.preCommands + extraPreCommands,
            presentation = updatedPresentation,
            liveControls = controls,
        )
    }

    companion object {
        fun fromJson(obj: JSONObject): LaunchOverrides {
            val commands = obj.optJSONArray("extra_pre_commands") ?: JSONArray()
            return LaunchOverrides(
                schemaVersion = obj.optInt("schema_version", LAUNCH_SCHEMA_VERSION),
                prefixId = obj.optNullableString("prefix_id"),
                extraArgs = obj.optStringList("extra_args"),
                envOverrides = obj.optStringMap("env_overrides"),
                dllOverrides = obj.optStringMap("dll_overrides"),
                extraStageFiles = obj.objectList("extra_stage_files", StageFile::fromJson),
                extraWriteFiles = obj.objectList("extra_write_files", WriteFile::fromJson),
                extraPreCommands = List(commands.length()) { i ->
                    val command = commands.getJSONArray(i)
                    List(command.length()) { command.getString(it) }
                },
                scaling = obj.optNullableString("scaling")?.let(ScalingMode::fromWire),
                touchMode = obj.optNullableString("touch_mode")?.let(TouchMode::fromWire),
                fastForwardMode = obj.optNullableString("fast_forward_mode")?.let(FastForwardMode::fromWire),
                frameRateCap = obj.optNullableInt("frame_rate_cap"),
            )
        }

        fun fromJson(json: String): LaunchOverrides = fromJson(JSONObject(json))
    }
}
