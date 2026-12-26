//! 启动方案生成后的声明式覆盖（`LaunchOverrides`）与合并逻辑。

use crate::{LAUNCH_SCHEMA_VERSION, LaunchError, LaunchPlan, StageFile, WriteFile, validate_plan};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use umeshu_profile::{FastForwardMode, ScalingMode, TouchMode, UpscalerMode};

/// 外部游戏管理器在规划之后施加的声明式启动覆盖项。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct LaunchOverrides {
    /// 覆盖项格式版本号，固定为 [`LAUNCH_SCHEMA_VERSION`]。
    pub schema_version: u32,
    /// Wine 对游戏报告的 Windows 版本。
    #[serde(default)]
    pub windows_version: Option<String>,
    /// 覆盖目标 Wine prefix 标识。
    pub prefix_id: Option<String>,
    /// 追加到命令行末尾的额外启动参数。
    pub extra_args: Vec<String>,
    /// 字面环境变量覆盖项（优先于 `prefix_env_paths` 中的同名映射）。
    pub env_overrides: BTreeMap<String, String>,
    /// 追加或覆盖的 Wine DLL 加载模式（`name -> mode`）。
    pub dll_overrides: BTreeMap<String, String>,
    /// 按顺序追加的文件暂存声明。
    pub extra_stage_files: Vec<StageFile>,
    /// 按顺序追加的文本文件写入声明。
    pub extra_write_files: Vec<WriteFile>,
    /// 追加的 Wine 预处理命令列表。
    pub extra_pre_commands: Vec<Vec<String>>,
    /// 覆盖画面缩放模式。
    pub scaling: Option<ScalingMode>,
    /// 覆盖超分辨率滤镜模式。
    pub upscaler: Option<UpscalerMode>,
    /// 覆盖触控输入映射模式。
    pub touch_mode: Option<TouchMode>,
    /// 覆盖视觉小说快进快捷键模式。
    pub fast_forward_mode: Option<FastForwardMode>,
    /// 启动时目标帧率上限（`0` 表示不限帧，其余允许 `15..=120`）。
    pub frame_rate_cap: Option<u32>,
}

impl Default for LaunchOverrides {
    fn default() -> Self {
        Self {
            schema_version: LAUNCH_SCHEMA_VERSION,
            windows_version: None,
            prefix_id: None,
            extra_args: Vec::new(),
            env_overrides: BTreeMap::new(),
            dll_overrides: BTreeMap::new(),
            extra_stage_files: Vec::new(),
            extra_write_files: Vec::new(),
            extra_pre_commands: Vec::new(),
            scaling: None,
            upscaler: None,
            touch_mode: None,
            fast_forward_mode: None,
            frame_rate_cap: None,
        }
    }
}

/// 将声明式覆盖项合并到 [`LaunchPlan`] 并用 [`validate_plan`] 校验结果。
pub fn apply_overrides(
    mut plan: LaunchPlan,
    overrides: &LaunchOverrides,
) -> Result<LaunchPlan, LaunchError> {
    if overrides.schema_version != LAUNCH_SCHEMA_VERSION {
        return Err(LaunchError::UnsupportedSchemaVersion {
            component: "launch_overrides",
            version: overrides.schema_version,
        });
    }
    if let Some(version) = &overrides.windows_version {
        crate::locale::set_windows_version(&mut plan.registry, version);
        plan.font_stamp_key = crate::fonts::stamp_key(&plan.stage_files, &plan.registry);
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
    if let Some(mode) = overrides.upscaler {
        plan.presentation.upscaler = mode;
        if !overrides
            .env_overrides
            .contains_key("UMESHU_DISPLAY_UPSCALER")
            && let Some(filter) = plan.env.get_mut("UMESHU_DISPLAY_UPSCALER")
        {
            *filter = mode.as_str().into();
        }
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
        if plan.use_turnip || plan.env.get("UMESHU_GL_NATIVE").is_some_and(|v| v == "1") {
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

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{AvailableComponents, DeviceCaps, HostArch, Platform, VulkanCaps, plan};
    use umeshu_profile::{
        BundledConfigs, EngineKind, ExecutableArch, GameFacts, GameSettings, GraphicsPath,
        PROFILE_SCHEMA_VERSION, TextLocale,
    };

    fn sample_plan(graphics: GraphicsPath, use_turnip: bool, opengl_native: bool) -> LaunchPlan {
        let facts = GameFacts {
            schema_version: PROFILE_SCHEMA_VERSION,
            primary_executable: "game.exe".into(),
            executables: vec![],
            arch: ExecutableArch::X86,
            engine: EngineKind::GenericWindows,
            detected_locale: TextLocale::JapaneseShiftJis,
            recommended_graphics: graphics,
            proxy_dlls: vec![],
            bundled_fonts: vec![],
            bundled_configs: BundledConfigs::default(),
            missing_runtime_dlls: Vec::new(),
            disc_images: vec![],
        };
        let caps = DeviceCaps {
            platform: Platform::Android,
            host_arch: HostArch::Aarch64,
            kgsl_accessible: use_turnip,
            available_components: AvailableComponents {
                wine_android: true,
                wine_aaudio: true,
                cnc_ddraw: true,
                dxvk_x86: true,
                turnip: use_turnip,
                wine_vulkan: true,
                vk_loader: true,
                opengl_native,
                mesa_zink: opengl_native,
                fex_wow64: true,
                ..Default::default()
            },
            system_vulkan: Some(VulkanCaps {
                device_name: "Adreno (TM) 740".into(),
                api_version: 0x0040_3000,
                driver_version: 1,
                shader_int64: true,
                external_memory_ahb: true,
            }),
            turnip_vulkan: use_turnip.then(|| VulkanCaps {
                device_name: "Turnip Adreno (TM) 740".into(),
                api_version: 0x0040_3000,
                driver_version: 2,
                shader_int64: true,
                external_memory_ahb: true,
            }),
            ..Default::default()
        };
        plan(&facts, &GameSettings::default(), &caps).expect("sample plan")
    }

    #[test]
    fn upscaler_override_can_enable_preserve_and_disable_filter() {
        let base = sample_plan(GraphicsPath::DxvkVulkan, true, false);
        let enable = serde_json::from_str(r#"{"upscaler":"anime4k_fast"}"#).unwrap();
        let enabled = apply_overrides(base, &enable).unwrap();
        assert_eq!(enabled.presentation.upscaler, UpscalerMode::Anime4kFast);
        let unchanged = apply_overrides(enabled, &LaunchOverrides::default()).unwrap();
        assert_eq!(unchanged.presentation.upscaler, UpscalerMode::Anime4kFast);
        let disable = serde_json::from_str(r#"{"upscaler":"off"}"#).unwrap();
        let disabled = apply_overrides(unchanged, &disable).unwrap();
        assert_eq!(disabled.presentation.upscaler, UpscalerMode::Off);
    }

    #[test]
    fn overrides_merge_env_dlls_and_clear_conflicting_prefix_env_path() {
        let base = sample_plan(GraphicsPath::DxvkVulkan, true, false);
        assert!(base.prefix_env_paths.contains_key("DXVK_CONFIG_FILE"));
        let overrides = LaunchOverrides {
            prefix_id: Some("custom-prefix".into()),
            extra_args: vec!["--windowed".into()],
            env_overrides: BTreeMap::from([("DXVK_CONFIG_FILE".into(), "/custom/dxvk.conf".into())]),
            dll_overrides: BTreeMap::from([("d3d9,dxgi".into(), "n,b".into())]),
            scaling: Some(ScalingMode::Integer),
            touch_mode: Some(TouchMode::Trackpad),
            fast_forward_mode: Some(FastForwardMode::Toggle),
            frame_rate_cap: Some(45),
            ..Default::default()
        };
        let merged = apply_overrides(base, &overrides).expect("apply overrides");
        assert_eq!(merged.prefix_id, "custom-prefix");
        assert!(!merged.prefix_env_paths.contains_key("DXVK_CONFIG_FILE"));
        assert_eq!(
            merged.env.get("DXVK_CONFIG_FILE").map(String::as_str),
            Some("/custom/dxvk.conf")
        );
        assert_eq!(
            merged.env.get("UMESHU_TARGET_FPS").map(String::as_str),
            Some("45")
        );
        assert_eq!(merged.live_controls.initial_target_fps, Some(45));
        assert_eq!(merged.presentation.scaling, ScalingMode::Integer);
        assert_eq!(merged.presentation.touch_mode, TouchMode::Trackpad);
        assert_eq!(
            merged.presentation.fast_forward_mode,
            FastForwardMode::Toggle
        );
        let dlls = merged.env.get("WINEDLLOVERRIDES").expect("dll overrides");
        assert!(dlls.contains("d3d9=n,b"));
        assert!(dlls.contains("dxgi=n,b"));
    }

    #[test]
    fn overrides_updates_opengl_native_target_fps() {
        let base = sample_plan(GraphicsPath::OpenGlVulkan, false, true);
        let merged = apply_overrides(
            base,
            &LaunchOverrides {
                frame_rate_cap: Some(30),
                ..Default::default()
            },
        )
        .expect("apply opengl fps override");
        assert_eq!(
            merged.env.get("UMESHU_TARGET_FPS").map(String::as_str),
            Some("30")
        );
    }

    #[test]
    fn overrides_rejects_invalid_fps_and_schema() {
        let base = sample_plan(GraphicsPath::GdiDirtySurface, false, false);
        assert!(
            apply_overrides(
                base.clone(),
                &LaunchOverrides {
                    frame_rate_cap: Some(10),
                    ..Default::default()
                }
            )
            .is_err()
        );
        assert!(
            apply_overrides(
                base,
                &LaunchOverrides {
                    schema_version: 99,
                    ..Default::default()
                }
            )
            .is_err()
        );
    }
}
