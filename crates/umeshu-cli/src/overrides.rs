//! Versioned, declarative modifications applied after planning.
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use umeshu_launch::{LaunchError, LaunchPlan, StageFile, WriteFile, validate_plan};
use umeshu_profile::{FastForwardMode, ScalingMode, TouchMode};

/// Additional launch settings supplied by the external game manager.
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct LaunchOverrides {
    /// Overrides format version, currently 1.
    pub schema_version: u32,
    /// Replacement prefix identifier.
    pub prefix_id: Option<String>,
    /// Arguments appended to the original command.
    pub extra_args: Vec<String>,
    /// Literal environment values, taking precedence over relative mappings.
    pub env_overrides: BTreeMap<String, String>,
    /// Additional or replacement Wine DLL load modes, keyed by DLL name.
    pub dll_overrides: BTreeMap<String, String>,
    /// Additional assets to stage in order.
    pub extra_stage_files: Vec<StageFile>,
    /// Additional generated files to write in order.
    pub extra_write_files: Vec<WriteFile>,
    /// Additional Wine preparation commands.
    pub extra_pre_commands: Vec<Vec<String>>,
    /// Replacement presentation scaling mode.
    pub scaling: Option<ScalingMode>,
    /// Replacement touchscreen input mapping mode.
    pub touch_mode: Option<TouchMode>,
    /// Replacement visual novel fast-forward trigger mode.
    pub fast_forward_mode: Option<FastForwardMode>,
    /// Startup FPS cap, with zero denoting unlimited.
    pub frame_rate_cap: Option<u32>,
}
impl Default for LaunchOverrides {
    fn default() -> Self {
        Self {
            schema_version: 1,
            prefix_id: None,
            extra_args: vec![],
            env_overrides: BTreeMap::new(),
            dll_overrides: BTreeMap::new(),
            extra_stage_files: vec![],
            extra_write_files: vec![],
            extra_pre_commands: vec![],
            scaling: None,
            touch_mode: None,
            fast_forward_mode: None,
            frame_rate_cap: None,
        }
    }
}

/// Merge declarations and validate the resulting plan with the shared validator.
pub fn apply_overrides(
    mut plan: LaunchPlan,
    overrides: &LaunchOverrides,
) -> Result<LaunchPlan, LaunchError> {
    if overrides.schema_version != 1 {
        return Err(LaunchError::UnsupportedSchemaVersion {
            component: "launch_overrides",
            version: overrides.schema_version,
        });
    }
    if let Some(id) = &overrides.prefix_id {
        plan.prefix_id.clone_from(id);
    }
    plan.args.extend_from_slice(&overrides.extra_args);
    for (k, v) in &overrides.env_overrides {
        plan.prefix_env_paths.remove(k);
        plan.env.insert(k.clone(), v.clone());
    }
    if !overrides.dll_overrides.is_empty() {
        validate_plan(&plan)?;
        let spec = plan.env.entry("WINEDLLOVERRIDES".into()).or_default();
        let mut modes: Vec<(String, String)> = Vec::new();
        for (names, mode) in spec.split(';').filter_map(|e| e.split_once('=')).chain(
            overrides
                .dll_overrides
                .iter()
                .map(|(n, m)| (n.as_str(), m.as_str())),
        ) {
            if names.contains([';', '=']) || mode.contains([';', '=']) {
                return Err(LaunchError::InvalidDllOverrides(names.into()));
            }
            for name in names.split(',') {
                let name = name.trim().to_ascii_lowercase();
                if let Some((_, value)) = modes.iter_mut().find(|(n, _)| n == &name) {
                    *value = mode.to_owned();
                } else {
                    modes.push((name, mode.to_owned()));
                }
            }
        }
        *spec = modes
            .into_iter()
            .map(|(n, m)| format!("{n}={m}"))
            .collect::<Vec<_>>()
            .join(";");
    }
    if let Some(mode) = overrides.scaling {
        plan.presentation.scaling = mode;
    }
    if let Some(mode) = overrides.touch_mode {
        plan.presentation.touch_mode = mode;
    }
    if let Some(mode) = overrides.fast_forward_mode {
        plan.presentation.fast_forward_mode = mode;
    }
    plan.write_files
        .extend_from_slice(&overrides.extra_write_files);
    if let Some(fps) = overrides.frame_rate_cap {
        if fps != 0 && !(15..=120).contains(&fps) {
            return Err(LaunchError::InvalidArgument(
                "frame_rate_cap must be 0 or 15..120".into(),
            ));
        }
        plan.live_controls.initial_target_fps = Some(fps);
        if plan.use_turnip {
            plan.env.insert("UMESHU_TARGET_FPS".into(), fps.to_string());
        }
        for file in &mut plan.write_files {
            if plan.live_controls.target_fps_file.as_ref() == Some(&file.target_in_prefix) {
                file.contents = format!("{fps}\n");
                continue;
            }
            let ddraw = file.target_in_prefix.ends_with("/ddraw.ini");
            if !ddraw && (file.target_in_prefix != "dxvk.conf" || plan.use_turnip) {
                continue;
            }
            file.contents = file
                .contents
                .split_inclusive('\n')
                .map(|line| {
                    let Some((key, _)) = line.split_once('=') else {
                        return line.to_owned();
                    };
                    let space = if ddraw && key.trim().eq_ignore_ascii_case("maxfps") {
                        ""
                    } else if !ddraw
                        && matches!(key.trim_end(), "dxgi.maxFrameRate" | "d3d9.maxFrameRate")
                    {
                        " "
                    } else {
                        return line.to_owned();
                    };
                    let ending = &line[line.trim_end_matches(['\r', '\n']).len()..];
                    format!("{key}={space}{fps}{ending}")
                })
                .collect();
        }
    }
    plan.stage_files
        .extend_from_slice(&overrides.extra_stage_files);
    plan.pre_commands
        .extend_from_slice(&overrides.extra_pre_commands);
    validate_plan(&plan)?;
    Ok(plan)
}
