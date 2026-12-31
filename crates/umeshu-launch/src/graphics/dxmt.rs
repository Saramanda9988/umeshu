//! macOS DXMT Metal 组件选择与受管配置。

use super::{
    D3D_CORE_DLLS, D3D_NATIVE_REQUIRED_DLLS, D3D_OPTIONAL_DLLS, GraphicsPlanOutput,
    effective_fps_cap, stage_d3d_set,
};
use crate::{DeviceCaps, HostArch, Platform, StageFile, StageMode, SurfaceBackendKind, WriteFile};
use std::collections::BTreeMap;
use umeshu_profile::{ExecutableArch, GameSettings};

pub(crate) fn plan_dxmt(
    arch: ExecutableArch,
    settings: &GameSettings,
    caps: &DeviceCaps,
) -> GraphicsPlanOutput {
    let c = &caps.available_components;
    let apple_silicon = caps.platform == Platform::Macos && caps.host_arch == HostArch::Aarch64;
    let native = apple_silicon && c.dxmt_x86_native;
    let x86 = if native {
        Some("x32-native")
    } else {
        c.dxmt_x86.then_some("x32")
    };
    let x64 = if apple_silicon && c.dxmt_arm64ec {
        Some("arm64ec")
    } else {
        c.dxmt_x64.then_some("x64")
    };
    let unavailable = |dll: &str| {
        native
            && match dll {
                "d3d8.dll" => c.dxmt_x86_native_d3d8 == Some(false),
                "d3d9.dll" => c.dxmt_x86_native_d3d9 == Some(false),
                _ => false,
            }
    };
    let mut stage_files = Vec::new();
    let mut backend_dll_overrides = Vec::new();
    let mut warnings = Vec::new();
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
            unavailable,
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
    let target = if is_x86 { x86 } else { x64 };
    if target.is_none() {
        warnings.push(format!(
            "DXMT {arch:?} DLLs are not staged; Wine builtin Direct3D will be used"
        ));
    }
    // The primary executable determines how the config and cache paths are encoded.
    if native && (is_x86 || x64.is_none()) {
        env.insert("UMESHU_DXMT_NATIVE".into(), "1".into());
    }
    if x86.is_some() || x64.is_some() {
        for dll in D3D_CORE_DLLS.iter().chain(D3D_OPTIONAL_DLLS) {
            let mode = if is_x86 && unavailable(dll) {
                "b"
            } else if is_x86 && native && D3D_NATIVE_REQUIRED_DLLS.contains(dll) {
                "n"
            } else {
                "n,b"
            };
            backend_dll_overrides.push((dll.trim_end_matches(".dll").into(), mode.into()));
        }
    }
    GraphicsPlanOutput {
        surface_backend: SurfaceBackendKind::Metal,
        use_turnip: false,
        backend_dll_overrides,
        env,
        prefix_env_paths: BTreeMap::from([
            ("DXMT_CONFIG_FILE".into(), "dxmt.conf".into()),
            ("DXMT_SHADER_CACHE_PATH".into(), "dxmt-cache".into()),
        ]),
        stage_files,
        write_files: vec![WriteFile {
            target_in_prefix: "dxmt.conf".into(),
            contents: build_dxmt_conf(
                &settings.dxmt_conf_overrides,
                effective_fps_cap(settings.frame_rate_cap),
            ),
            overwrite: true,
        }],
        live_controls: Default::default(),
        warnings,
    }
}

pub(crate) fn patch_config(file: &mut WriteFile, overrides: &crate::LaunchOverrides) {
    let mut pending = config_options(&overrides.dxmt_conf_overrides, overrides.frame_rate_cap);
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

/// 生成按键名排序的受管配置，同时兼容上游 D3D11 的 MetalFX 键名。
#[must_use]
pub fn build_dxmt_conf(overrides: &BTreeMap<String, String>, fps: u32) -> String {
    let mut text = String::from("# umeshu-managed-v1\n");
    for (key, value) in config_options(overrides, Some(fps)) {
        text.push_str(&format!("{key} = {value}\n"));
    }
    text
}
