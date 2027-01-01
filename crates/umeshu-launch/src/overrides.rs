//! 启动方案的声明式覆盖（`LaunchOverrides`）与合并逻辑。

use crate::graphics::cnc_ddraw;
use crate::{LAUNCH_SCHEMA_VERSION, LaunchError, LaunchPlan, StageFile, WriteFile, validate_plan};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use umeshu_profile::{
    FastForwardMode, GameSettings, GraphicsOverride, ScalingMode, TouchMode, UpscalerMode,
};

/// 外部游戏管理器提供的声明式启动覆盖项。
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
    /// 生成新方案时选择图形后端。现有方案更换后端需要重新规划。
    #[serde(skip_serializing_if = "Option::is_none")]
    pub graphics_override: Option<GraphicsOverride>,
    /// 合并到受管 DXMT 配置的单行选项。
    pub dxmt_conf_overrides: BTreeMap<String, String>,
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
            graphics_override: None,
            dxmt_conf_overrides: BTreeMap::new(),
            scaling: None,
            upscaler: None,
            touch_mode: None,
            fast_forward_mode: None,
            frame_rate_cap: None,
        }
    }
}

impl LaunchOverrides {
    pub(crate) fn validate(&self) -> Result<(), LaunchError> {
        if self.schema_version != LAUNCH_SCHEMA_VERSION {
            return Err(LaunchError::UnsupportedSchemaVersion {
                component: "launch_overrides",
                version: self.schema_version,
            });
        }
        if let Some(fps) = self.frame_rate_cap
            && fps != 0
            && !(15..=120).contains(&fps)
        {
            return Err(LaunchError::InvalidArgument(
                "frame_rate_cap must be 0 or 15..120".into(),
            ));
        }
        crate::validate::validate_dxmt_conf(&self.dxmt_conf_overrides)?;
        for (names, mode) in &self.dll_overrides {
            if names.contains([';', '=']) || mode.contains([';', '=']) {
                return Err(LaunchError::InvalidDllOverrides(names.clone()));
            }
        }
        Ok(())
    }

    pub(crate) fn merge_settings(&self, settings: &GameSettings) -> GameSettings {
        let mut merged = settings.clone();
        if let Some(version) = &self.windows_version {
            merged.windows_version = Some(version.clone());
        }
        if let Some(id) = &self.prefix_id {
            merged.prefix_id = Some(id.clone());
        }
        merged.extra_args.extend_from_slice(&self.extra_args);
        merged.env_overrides.extend(self.env_overrides.clone());
        // DLL maps stay separate until grouped names are expanded in precedence order.
        merged.graphics_override = self.graphics_override.unwrap_or(merged.graphics_override);
        merged
            .dxmt_conf_overrides
            .extend(self.dxmt_conf_overrides.clone());
        merged.scaling = self.scaling.unwrap_or(merged.scaling);
        merged.upscaler = self.upscaler.unwrap_or(merged.upscaler);
        merged.touch_mode = self.touch_mode.unwrap_or(merged.touch_mode);
        merged.fast_forward_mode = self.fast_forward_mode.unwrap_or(merged.fast_forward_mode);
        merged.frame_rate_cap = self.frame_rate_cap.or(merged.frame_rate_cap);
        merged
    }

    pub(crate) fn merge_dll_spec(&self, spec: &str) -> Result<String, LaunchError> {
        if self.dll_overrides.is_empty() {
            return Ok(spec.to_owned());
        }
        if !spec.is_empty() {
            crate::validate::validate_winedlloverrides(spec)?;
        }
        let mut modes = Vec::new();
        for (names, mode) in spec.split(';').filter_map(|e| e.split_once('=')).chain(
            self.dll_overrides
                .iter()
                .map(|(n, m)| (n.as_str(), m.as_str())),
        ) {
            for name in names.split(',') {
                crate::upsert_dll(&mut modes, name, mode);
            }
        }
        Ok(modes
            .into_iter()
            .map(|(n, m)| format!("{n}={m}"))
            .collect::<Vec<_>>()
            .join(";"))
    }

    pub(crate) fn append_extras(&self, plan: &mut LaunchPlan) {
        plan.stage_files.extend_from_slice(&self.extra_stage_files);
        plan.pre_commands
            .extend_from_slice(&self.extra_pre_commands);
        let start = plan.write_files.len();
        plan.write_files.extend_from_slice(&self.extra_write_files);
        if let Some(fps) = self.frame_rate_cap {
            // Preserve legacy headerless INI fragments without reprocessing generated files.
            for file in &mut plan.write_files[start..] {
                if file.target_in_prefix.ends_with("/ddraw.ini")
                    && cnc_ddraw::is_ini_fragment_with_key(&file.contents, "maxfps")
                {
                    file.contents =
                        cnc_ddraw::patch_ini_key(&file.contents, "maxfps", &fps.to_string());
                }
            }
        }
    }
}

fn patch_fps_files(files: &mut [WriteFile], controls: &crate::LiveControlsPlan, fps: u32) {
    for file in files {
        if controls.target_fps_file.as_ref() == Some(&file.target_in_prefix) {
            file.contents = format!("{fps}\n");
        } else if file.target_in_prefix.ends_with("/ddraw.ini")
            || file.target_in_prefix == "ddraw.ini"
        {
            file.contents = cnc_ddraw::patch_ini_key(&file.contents, "maxfps", &fps.to_string());
        } else if !controls.supports_live_fps && file.target_in_prefix == "dxvk.conf" {
            file.contents = file
                .contents
                .split_inclusive('\n')
                .map(|line| {
                    if let Some((key, _)) = line.split_once('=')
                        && matches!(key.trim(), "dxgi.maxFrameRate" | "d3d9.maxFrameRate")
                    {
                        let ending = &line[line.trim_end_matches(['\r', '\n']).len()..];
                        return format!("{key}= {fps}{ending}");
                    }
                    line.to_owned()
                })
                .collect();
        }
    }
}

/// 将覆盖项应用于现有方案。生成新方案时优先使用 [crate::plan_with_overrides]。
pub fn apply_overrides(
    mut plan: LaunchPlan,
    overrides: &LaunchOverrides,
) -> Result<LaunchPlan, LaunchError> {
    overrides.validate()?;
    if overrides.graphics_override.is_some() {
        return Err(LaunchError::InvalidArgument(
            "graphics_override requires replanning with game facts and device capabilities".into(),
        ));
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
        let spec = plan.env.entry("WINEDLLOVERRIDES".into()).or_default();
        *spec = overrides.merge_dll_spec(spec)?;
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
    if let Some(fps) = overrides.frame_rate_cap {
        plan.live_controls.initial_target_fps = Some(fps);
        if plan.live_controls.supports_live_fps
            && !overrides.env_overrides.contains_key("UMESHU_TARGET_FPS")
        {
            plan.env.insert("UMESHU_TARGET_FPS".into(), fps.to_string());
        }
        patch_fps_files(&mut plan.write_files, &plan.live_controls, fps);
    }
    if !overrides.dxmt_conf_overrides.is_empty() || overrides.frame_rate_cap.is_some() {
        for file in &mut plan.write_files {
            if file.target_in_prefix == "dxmt.conf" {
                crate::graphics::dxmt::patch_config(file, overrides, plan.live_controls.supports_live_fps);
            }
        }
    }
    overrides.append_extras(&mut plan);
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
            engine_version: None,
            archive_formats: vec![],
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
    fn legacy_dxvk_fps_uses_control_capability_instead_of_driver_name() {
        let overrides = LaunchOverrides {
            frame_rate_cap: Some(45),
            ..Default::default()
        };
        for live in [false, true] {
            let mut base = sample_plan(GraphicsPath::DxvkVulkan, false, false);
            base.live_controls.supports_live_fps = live;
            let updated = apply_overrides(base, &overrides).unwrap();
            let conf = updated
                .write_files
                .iter()
                .find(|f| f.target_in_prefix == "dxvk.conf")
                .unwrap();
            let expected = if live { 60 } else { 45 };
            assert_eq!(
                conf.contents
                    .matches(&format!("maxFrameRate = {expected}\n"))
                    .count(),
                2
            );
            assert_eq!(updated.env.contains_key("UMESHU_TARGET_FPS"), live);
        }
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
