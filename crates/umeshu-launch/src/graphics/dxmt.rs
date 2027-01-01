//! macOS DXMT Metal 组件选择与受管配置。

use super::dxvk::apply_live_fps_control;
use super::{GraphicsPlanOutput, effective_fps_cap, stage_d3d_set};
use crate::{DeviceCaps, HostArch, Platform, StageFile, StageMode, SurfaceBackendKind, WriteFile};
use std::collections::BTreeMap;
use umeshu_profile::{ExecutableArch, GameSettings};

pub use super::required_pe_dlls;

const DXMT_CONF_HEADER: &str = "# umeshu-managed-v1\n";

fn uses_live_fps_control(settings: &GameSettings, caps: &DeviceCaps) -> bool {
    caps.platform == Platform::Macos
        && settings
            .env_overrides
            .get("UMESHU_MACOS_PRESENT")
            .is_some_and(|v| v == "host")
        && settings
            .env_overrides
            .get("UMESHU_HOST_SOCKET")
            .is_some_and(|v| !v.is_empty())
}

pub(crate) fn variant(arch: ExecutableArch, caps: &DeviceCaps) -> Option<&'static str> {
    let c = &caps.available_components;
    let arm = caps.platform == Platform::Macos && caps.host_arch == HostArch::Aarch64;
    match arch {
        ExecutableArch::X86
            if arm
                && c.dxmt_x86_native
                && c.dxmt_x86_native_d3d8 != Some(false)
                && c.dxmt_x86_native_d3d9 != Some(false) =>
        {
            Some("x32-native")
        }
        ExecutableArch::X86 => c.dxmt_x86.then_some("x32"),
        ExecutableArch::X64 if arm && c.dxmt_arm64ec => Some("arm64ec"),
        ExecutableArch::X64 => c.dxmt_x64.then_some("x64"),
    }
}

pub(crate) fn plan_dxmt(
    arch: ExecutableArch,
    settings: &GameSettings,
    caps: &DeviceCaps,
) -> GraphicsPlanOutput {
    let x86 = variant(ExecutableArch::X86, caps);
    let x64 = variant(ExecutableArch::X64, caps);
    let mut stage_files = Vec::new();
    let mut backend_dll_overrides = Vec::new();
    let mut env = BTreeMap::from([
        ("DXMT_LOG_PATH".into(), "none".into()),
        ("DXMT_LOG_LEVEL".into(), "warn".into()),
    ]);
    let is_x86 = arch == ExecutableArch::X86;
    if let Some(variant) = x86 {
        stage_d3d_set(
            "dxmt",
            variant,
            "drive_c/windows/syswow64",
            is_x86,
            |_| false,
            &mut stage_files,
        );
    }
    if let Some(variant) = x64 {
        stage_d3d_set(
            "dxmt",
            variant,
            "drive_c/windows/system32",
            !is_x86,
            |_| false,
            &mut stage_files,
        );
    }
    // Wine pairs each builtin PE bridge with the Unix module under the same WINEDLLPATH.
    // Wine's ARM64 loader redirects even non-hybrid AMD64 builtin searches
    // to aarch64-windows and selects the machine type separately.
    for (variant, pe_dir) in [(x86, "i386-windows"), (x64, "aarch64-windows")] {
        let Some(variant) = variant else { continue };
        let bridge = if variant == "x32-native" {
            "dxmt_native"
        } else {
            "winemetal"
        };
        stage_files.push(StageFile {
            asset_id: format!("dxmt/{variant}/{bridge}.dll"),
            target_in_prefix: format!("umeshu-overrides/{pe_dir}/{bridge}.dll"),
            mode: StageMode::Copy,
            optional: false,
        });
        if !backend_dll_overrides.iter().any(|(name, _)| name == bridge) {
            backend_dll_overrides.push((bridge.to_owned(), "b".to_owned()));
            stage_files.push(StageFile {
                asset_id: format!("dxmt/{bridge}.so"),
                target_in_prefix: format!("umeshu-overrides/aarch64-unix/{bridge}.so"),
                mode: StageMode::Copy,
                optional: false,
            });
        }
    }
    // Win32 and WoW64 children inherit the same backend policy. The primary
    // executable determines the config and cache path encoding.
    if x86 == Some("x32-native") {
        env.insert("UMESHU_DXMT_NATIVE_BACKEND".into(), "dxmt".into());
        if is_x86 {
            env.insert("UMESHU_DXMT_NATIVE".into(), "1".into());
        }
    }
    for dll in required_pe_dlls() {
        backend_dll_overrides.push((dll.trim_end_matches(".dll").into(), "n".into()));
    }
    let mut prefix_env_paths = BTreeMap::from([
        ("DXMT_CONFIG_FILE".into(), "dxmt.conf".into()),
        ("DXMT_SHADER_CACHE_PATH".into(), "dxmt-cache".into()),
    ]);
    let live_fps = uses_live_fps_control(settings, caps);
    let mut write_files = vec![WriteFile {
        target_in_prefix: "dxmt.conf".into(),
        contents: if live_fps {
            build_live_dxmt_conf(&settings.dxmt_conf_overrides)
        } else {
            build_dxmt_conf(
                &settings.dxmt_conf_overrides,
                effective_fps_cap(settings.frame_rate_cap),
            )
        },
        overwrite: true,
    }];
    let live_controls = if live_fps {
        apply_live_fps_control(settings, &mut env, &mut prefix_env_paths, &mut write_files)
    } else {
        Default::default()
    };
    GraphicsPlanOutput {
        surface_backend: SurfaceBackendKind::Metal,
        use_turnip: false,
        backend_dll_overrides,
        env,
        prefix_env_paths,
        stage_files,
        write_files,
        live_controls,
        warnings: Vec::new(),
    }
}

pub(crate) fn patch_config(
    file: &mut WriteFile,
    overrides: &crate::LaunchOverrides,
    live_fps: bool,
) {
    let fps = if live_fps {
        None
    } else {
        overrides.frame_rate_cap
    };
    let mut pending = config_options(&overrides.dxmt_conf_overrides, fps);
    let mut output = String::new();
    for line in file.contents.split_inclusive('\n') {
        if let Some((key, _)) = line.split_once('=')
            && let Some(value) = pending.remove(key.trim())
        {
            output.push_str(&format!("{} = {value}\n", key.trim()));
        } else {
            output.push_str(line);
        }
    }
    if !output.ends_with('\n') {
        output.push('\n');
    }
    for (key, value) in pending {
        output.push_str(&format!("{key} = {value}\n"));
    }
    file.contents = output;
}

fn config_options(
    overrides: &BTreeMap<String, String>,
    fps: Option<u32>,
) -> BTreeMap<String, String> {
    let mut options = overrides.clone();
    if let Some(fps) = fps {
        for key in ["d3d11.preferredMaxFrameRate", "d3d9.maxFrameRate"] {
            options.entry(key.into()).or_insert_with(|| fps.to_string());
        }
    }
    if let Some(value) = options.get("dxmt.metalSpatialUpscaleFactor").cloned() {
        options
            .entry("d3d11.metalSpatialUpscaleFactor".into())
            .or_insert(value);
    }
    options
}

fn build_live_dxmt_conf(overrides: &BTreeMap<String, String>) -> String {
    let mut options = config_options(overrides, None);
    // Keep upstream D3D11 uncapped when MacosFrameSender enforces live FPS via
    // UMESHU_TARGET_FPS_FILE so users can raise FPS dynamically without a static
    // D3D11 ceiling, while still honoring explicit dxmt_conf_overrides.
    options
        .entry("d3d11.preferredMaxFrameRate".into())
        .or_insert_with(|| "0".into());
    render_config(options)
}

fn render_config(options: BTreeMap<String, String>) -> String {
    let mut text = String::from(DXMT_CONF_HEADER);
    for (key, value) in options {
        text.push_str(&format!("{key} = {value}\n"));
    }
    text
}

/// 生成按键名排序的受管配置，同时兼容上游 D3D11 的 MetalFX 键名。
#[must_use]
pub fn build_dxmt_conf(overrides: &BTreeMap<String, String>, fps: u32) -> String {
    render_config(config_options(overrides, Some(fps)))
}
