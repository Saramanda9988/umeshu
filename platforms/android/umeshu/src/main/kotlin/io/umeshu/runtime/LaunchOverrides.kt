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
    val upscaler: UpscalerMode? = null,
    val windowsVersion: String? = null,
) {
    fun toJson(): JSONObject = JSONObject()
        .put("schema_version", schemaVersion)
        .put("prefix_id", prefixId ?: JSONObject.NULL)
        .apply { windowsVersion?.let { put("windows_version", it) } }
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
        .put("upscaler", upscaler?.wire ?: JSONObject.NULL)

    fun applyTo(plan: LaunchPlan): LaunchPlan {
        val raw = UmeshuHostBridge.nativeApplyLaunchOverrides(
            plan.toJson().toString(),
            toJson().toString(),
        )
        val obj = JSONObject(raw)
        if (obj.has("error") && !obj.isNull("error")) {
            throw PlanFailure(obj.getString("error"), obj.optJSONObject("diagnostics"))
        }
        val ok = obj.optJSONObject("ok")
            ?: error("Malformed launch overrides response from native planner")
        return LaunchPlan.fromJson(ok).copy(missingRuntimeDlls = plan.missingRuntimeDlls)
    }

    companion object {
        fun fromJson(obj: JSONObject): LaunchOverrides {
            val commands = obj.optJSONArray("extra_pre_commands") ?: JSONArray()
            return LaunchOverrides(
                schemaVersion = obj.optInt("schema_version", LAUNCH_SCHEMA_VERSION),
                prefixId = obj.optNullableString("prefix_id"),
                windowsVersion = obj.optNullableString("windows_version"),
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
                upscaler = obj.optNullableString("upscaler")?.let(UpscalerMode::fromWire),
            )
        }

        fun fromJson(json: String): LaunchOverrides = fromJson(JSONObject(json))
    }
}
