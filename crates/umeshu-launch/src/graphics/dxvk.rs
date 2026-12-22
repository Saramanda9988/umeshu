//! DXVK Vulkan 图形通路、Turnip 驱动选择与 `dxvk.conf` 生成逻辑。

use super::{GraphicsPlanOutput, effective_fps_cap};
use crate::{
    DeviceCaps, HostArch, LiveControlsPlan, Platform, StageFile, StageMode, SurfaceBackendKind,
    WriteFile,
};
use std::collections::BTreeMap;
use umeshu_profile::{ExecutableArch, GameSettings, TriState};

const DXVK_CORE_DLLS: &[&str] = &["d3d9.dll", "d3d11.dll", "dxgi.dll"];
const DXVK_NATIVE_REQUIRED_DLLS: &[&str] = &["dxgi.dll", "d3d11.dll"];
const DXVK_NATIVE_OPTIONAL_DLLS: &[&str] = &[
    "d3d10core.dll",
    "d3d10.dll",
    "d3d10_1.dll",
    "d3d9.dll",
    "d3d8.dll",
];
const DXVK_OPTIONAL_DLLS: &[&str] = &["d3d10core.dll"];

/// 生成 DXVK Vulkan 通路的 DLL 暂存、环境变量、`dxvk.conf` 与 Turnip 控制计划。
pub(crate) fn plan_dxvk(
    arch: ExecutableArch,
    settings: &GameSettings,
    caps: &DeviceCaps,
) -> GraphicsPlanOutput {
    let mut stage_files = Vec::new();
    let mut write_files = Vec::new();
    let mut backend_dll_overrides = Vec::new();
    let mut env = BTreeMap::new();
    let mut prefix_env_paths = BTreeMap::new();
    let mut warnings = Vec::new();

    let use_x86_native = select_x86_native(caps);
    if use_x86_native {
        stage_x86_native_set(arch == ExecutableArch::X86, &mut stage_files);
        env.insert("DXVK_WSI_DRIVER".to_string(), "Umeshu".to_string());
    } else if caps.available_components.dxvk_x86 {
        stage_dxvk_set(
            "x32",
            "drive_c/windows/syswow64",
            arch == ExecutableArch::X86,
            &mut stage_files,
        );
    }
    let x64_variant = select_x64_variant(caps);
    if x64_variant.1 {
        stage_dxvk_set(
            x64_variant.0,
            "drive_c/windows/system32",
            arch == ExecutableArch::X64,
            &mut stage_files,
        );
    }

    let target_dxvk_available = match arch {
        ExecutableArch::X86 => use_x86_native || caps.available_components.dxvk_x86,
        ExecutableArch::X64 => x64_variant.1,
    };

    if target_dxvk_available {
        if arch == ExecutableArch::X86 && use_x86_native {
            for dll in [
                "d3d8",
                "d3d9",
                "d3d10core",
                "d3d10",
                "d3d10_1",
                "d3d11",
                "dxgi",
            ] {
                backend_dll_overrides.push((dll.to_string(), "n".to_string()));
            }
        } else {
            for dll in ["d3d9", "d3d11", "dxgi", "d3d10core"] {
                backend_dll_overrides.push((dll.to_string(), "n,b".to_string()));
            }
        }
    } else {
        warnings.push(format!(
            "DXVK {:?} DLLs are not staged; Wine builtin Direct3D will be used",
            arch
        ));
    }

    // DXVK 基础环境变量与 `dxvk.conf` 相对 prefix 路径
    env.insert("DXVK_LOG_PATH".to_string(), "none".to_string());
    env.insert("DXVK_LOG_LEVEL".to_string(), "warn".to_string());
    prefix_env_paths.insert("DXVK_CONFIG_FILE".to_string(), "dxvk.conf".to_string());
    prefix_env_paths.insert(
        "DXVK_STATE_CACHE_PATH".to_string(),
        "dxvk-cache".to_string(),
    );

    write_files.push(WriteFile {
        target_in_prefix: "dxvk.conf".to_string(),
        contents: build_dxvk_conf(&settings.dxvk_conf_overrides),
        overwrite: true,
    });

    // Turnip 选择逻辑（仅 Android 平台生效）
    let use_turnip = resolve_turnip(settings.turnip, caps, &mut warnings);
    let mut live_controls = LiveControlsPlan::default();

    if use_turnip {
        apply_mesa_cache_and_turnip_debug(
            settings,
            "sysmem,noubwc",
            &mut env,
            &mut prefix_env_paths,
        );
        live_controls = apply_live_fps_control(
            settings,
            &mut env,
            &mut prefix_env_paths,
            &mut write_files,
        );
    }

    GraphicsPlanOutput {
        surface_backend: SurfaceBackendKind::Vulkan,
        use_turnip,
        backend_dll_overrides,
        env,
        prefix_env_paths,
        stage_files,
        write_files,
        live_controls,
        warnings,
    }
}

/// Return true when ARM64 Android or ARM64 Linux has the in-process ARM64
/// native DXVK backend and x86 PE proxy DLLs staged.
fn select_x86_native(caps: &DeviceCaps) -> bool {
    caps.host_arch == HostArch::Aarch64
        && matches!(caps.platform, Platform::Android | Platform::Linux)
        && caps.available_components.dxvk_x86_native
}

fn stage_x86_native_set(copy_to_overrides: bool, out: &mut Vec<StageFile>) {
    let mut push_dll = |asset_id: String, dll: &str, optional: bool| {
        out.push(StageFile {
            asset_id: asset_id.clone(),
            target_in_prefix: format!("drive_c/windows/syswow64/{dll}"),
            mode: StageMode::Copy,
            optional,
        });
        if copy_to_overrides {
            out.push(StageFile {
                asset_id,
                target_in_prefix: format!("umeshu-overrides/{dll}"),
                mode: StageMode::Copy,
                optional,
            });
        }
    };

    for dll in DXVK_NATIVE_REQUIRED_DLLS {
        push_dll(format!("dxvk/x32-native/{dll}"), dll, false);
    }
    for dll in DXVK_NATIVE_OPTIONAL_DLLS {
        push_dll(format!("dxvk/x32-native/{dll}"), dll, true);
    }
}

/// Select the x64 DXVK variant for the current desktop host.
///
/// Proton's ARM64 build places ARM64EC/ARM64X DLLs in the `aarch64-windows`
/// tree. ARM64 Linux and macOS use that variant when present, while Android
/// keeps the existing x64 DLLs because its tested runtime executes them with
/// FEX. The x64 fallback preserves the existing desktop setup.
fn select_x64_variant(caps: &DeviceCaps) -> (&'static str, bool) {
    let arm64ec_host = caps.host_arch == HostArch::Aarch64
        && matches!(caps.platform, Platform::Macos | Platform::Linux);
    if arm64ec_host {
        if caps.available_components.dxvk_arm64ec {
            return ("arm64ec", true);
        }
        return ("x64", caps.available_components.dxvk_x64);
    }
    ("x64", caps.available_components.dxvk_x64)
}

fn stage_dxvk_set(
    arch_dir: &str,
    windows_dir: &str,
    copy_to_overrides: bool,
    out: &mut Vec<StageFile>,
) {
    let entries = DXVK_CORE_DLLS
        .iter()
        .map(|dll| (*dll, false))
        .chain(DXVK_OPTIONAL_DLLS.iter().map(|dll| (*dll, true)));

    for (dll, optional) in entries {
        let asset_id = format!("dxvk/{arch_dir}/{dll}");
        out.push(StageFile {
            asset_id: asset_id.clone(),
            target_in_prefix: format!("{windows_dir}/{dll}"),
            mode: StageMode::Copy,
            optional,
        });
        if copy_to_overrides {
            out.push(StageFile {
                asset_id,
                target_in_prefix: format!("umeshu-overrides/{dll}"),
                mode: StageMode::Copy,
                optional,
            });
        }
    }
}

pub(crate) fn resolve_turnip(
    pref: TriState,
    caps: &DeviceCaps,
    warnings: &mut Vec<String>,
) -> bool {
    if caps.platform != Platform::Android {
        if pref == TriState::On {
            warnings.push("turnip=on ignored on non-Android platform".to_string());
        }
        return false;
    }

    let turnip_ready = caps.available_components.turnip
        && caps.available_components.wine_vulkan
        && caps.available_components.vk_loader;
    match pref {
        TriState::On => {
            if !turnip_ready {
                warnings.push(
                    "turnip=on requested, but native winevulkan, Turnip, or vk_loader is not staged"
                        .to_string(),
                );
            }
            true
        }
        TriState::Off => false,
        TriState::Auto => turnip_ready,
    }
}

/// 启用 Mesa 单文件着色器磁盘缓存并设置 Turnip `TU_DEBUG`。
pub(crate) fn apply_mesa_cache_and_turnip_debug(
    settings: &GameSettings,
    default_turnip_debug: &str,
    env: &mut BTreeMap<String, String>,
    prefix_env_paths: &mut BTreeMap<String, String>,
) {
    prefix_env_paths.insert(
        "MESA_SHADER_CACHE_DIR".to_string(),
        "mesa-cache".to_string(),
    );
    // Mesa hardcodes shader disk cache off by default on DETECT_OS_ANDROID;
    // explicitly enable it with single-file Fossilize storage inside the prefix.
    env.insert(
        "MESA_SHADER_CACHE_DISABLE".to_string(),
        "false".to_string(),
    );
    env.insert(
        "MESA_DISK_CACHE_SINGLE_FILE".to_string(),
        "true".to_string(),
    );
    env.insert(
        "MESA_SHADER_CACHE_MAX_SIZE".to_string(),
        "256M".to_string(),
    );

    match settings.turnip_debug.as_deref() {
        Some("") => {
            // 用户显式留空，表示不注入 TU_DEBUG
        }
        Some(custom) => {
            env.insert("TU_DEBUG".to_string(), custom.to_string());
        }
        None => {
            env.insert("TU_DEBUG".to_string(), default_turnip_debug.to_string());
        }
    }
}

/// 配置 `UMESHU_TARGET_FPS_FILE` / `UMESHU_TARGET_FPS` 热更新帧率控制。
pub(crate) fn apply_live_fps_control(
    settings: &GameSettings,
    env: &mut BTreeMap<String, String>,
    prefix_env_paths: &mut BTreeMap<String, String>,
    write_files: &mut Vec<WriteFile>,
) -> LiveControlsPlan {
    let fps = effective_fps_cap(settings.frame_rate_cap);
    prefix_env_paths.insert(
        "UMESHU_TARGET_FPS_FILE".to_string(),
        "umeshu-target-fps".to_string(),
    );
    env.insert("UMESHU_TARGET_FPS".to_string(), fps.to_string());
    write_files.push(WriteFile {
        target_in_prefix: "umeshu-target-fps".to_string(),
        contents: format!("{fps}\n"),
        overwrite: true,
    });
    LiveControlsPlan {
        target_fps_file: Some("umeshu-target-fps".to_string()),
        initial_target_fps: Some(fps),
        supports_live_fps: true,
    }
}

/// 生成受 Umeshu 管理的 `dxvk.conf` 文本，并合并用户额外覆盖项。
#[must_use]
pub fn build_dxvk_conf(overrides: &BTreeMap<String, String>) -> String {
    let base_defaults = [
        ("d3d9.maxFrameRate", "0"),
        ("dxgi.maxFrameRate", "0"),
        ("dxvk.latencySleep", "False"),
    ];

    let mut out = String::from("# umeshu-managed-v2\n");
    for (key, default_val) in base_defaults {
        let val = overrides
            .get(key)
            .map(String::as_str)
            .unwrap_or(default_val);
        out.push_str(&format!("{key} = {val}\n"));
    }
    for (key, val) in overrides {
        if base_defaults.iter().any(|(k, _)| k == key) {
            continue;
        }
        out.push_str(&format!("{key} = {val}\n"));
    }
    out
}
