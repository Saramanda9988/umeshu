//! DXVK Vulkan 图形通路、Turnip 驱动选择与 `dxvk.conf` 生成逻辑。

use super::{
    D3D_CORE_DLLS, D3D_NATIVE_REQUIRED_DLLS, D3D_OPTIONAL_DLLS, GraphicsPlanOutput,
    effective_fps_cap,
};
use crate::{
    DeviceCaps, HostArch, LiveControlsPlan, Platform, SurfaceBackendKind, VulkanCaps, WriteFile,
};
use std::collections::BTreeMap;
use umeshu_profile::{ExecutableArch, GameSettings, TriState};

pub(crate) const VK_API_VERSION_1_1: u32 = (1 << 22) | (1 << 12);
pub(crate) const VK_API_VERSION_1_3: u32 = (1 << 22) | (3 << 12);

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
    let unavailable_proxy = |dll: &str| {
        use_x86_native
            && match dll {
                "d3d8.dll" => caps.available_components.dxvk_x86_native_d3d8 == Some(false),
                "d3d9.dll" => caps.available_components.dxvk_x86_native_d3d9 == Some(false),
                _ => false,
            }
    };
    let has_x86_dxvk = use_x86_native || caps.available_components.dxvk_x86;
    if use_x86_native {
        // A 64-bit launcher can start a WoW64 game. Wine keeps this exact
        // driver in the Unix environment, outside every Windows PE's PEB.
        env.insert("DXVK_WSI_DRIVER".to_string(), "Umeshu".to_string());
    }
    if has_x86_dxvk {
        super::stage_d3d_set(
            "dxvk",
            if use_x86_native { "x32-native" } else { "x32" },
            "drive_c/windows/syswow64",
            arch == ExecutableArch::X86,
            unavailable_proxy,
            &mut stage_files,
        );
    }
    let x64_variant = select_x64_variant(caps);
    if x64_variant.1 {
        super::stage_d3d_set(
            "dxvk",
            x64_variant.0,
            "drive_c/windows/system32",
            arch == ExecutableArch::X64,
            |_| false,
            &mut stage_files,
        );
    }

    let has_x64_dxvk = x64_variant.1;
    let target_dxvk_available = match arch {
        ExecutableArch::X86 => has_x86_dxvk,
        ExecutableArch::X64 => has_x64_dxvk,
    };

    if !target_dxvk_available {
        warnings.push(format!(
            "DXVK {:?} DLLs are not staged; Wine builtin Direct3D will be used",
            arch
        ));
    }

    if has_x86_dxvk || has_x64_dxvk {
        // Native readiness guarantees only the required x86 proxies.
        for dll in D3D_CORE_DLLS.iter().chain(D3D_OPTIONAL_DLLS) {
            let native_only = arch == ExecutableArch::X86
                && use_x86_native
                && D3D_NATIVE_REQUIRED_DLLS.contains(dll);
            let mode = if arch == ExecutableArch::X86 && unavailable_proxy(dll) {
                // An older prefix may still contain a proxy without its native library.
                "b"
            } else if native_only {
                "n"
            } else {
                "n,b"
            };
            let name = dll.trim_end_matches(".dll");
            backend_dll_overrides.push((name.to_string(), mode.to_string()));
        }
    }

    // DXVK 基础环境变量与 `dxvk.conf` 相对 prefix 路径
    env.insert("DXVK_LOG_PATH".to_string(), "none".to_string());
    env.insert("DXVK_LOG_LEVEL".to_string(), "warn".to_string());
    prefix_env_paths.insert("DXVK_CONFIG_FILE".to_string(), "dxvk.conf".to_string());
    for key in ["DXVK_STATE_CACHE_PATH", "DXVK_SHADER_CACHE_PATH"] {
        prefix_env_paths.insert(key.to_string(), "dxvk-cache".to_string());
    }

    // Turnip provides live control. macOS and Android system Vulkan use DXVK's limiter.
    let use_turnip = resolve_turnip(settings.turnip, caps, VK_API_VERSION_1_3, &mut warnings);
    let fps = if use_turnip {
        0
    } else {
        effective_fps_cap(settings.frame_rate_cap)
    };
    // Cap DXVK's shader compiler threads to avoid pegging all cores on startup.
    let compiler_threads = match caps.platform {
        Platform::Android => Some(2),
        Platform::Macos => Some(4),
    };
    write_files.push(WriteFile {
        target_in_prefix: "dxvk.conf".to_string(),
        contents: build_dxvk_conf_with_options(
            &settings.dxvk_conf_overrides,
            fps,
            compiler_threads,
        ),
        overwrite: true,
    });

    let mut live_controls = LiveControlsPlan::default();

    if use_turnip {
        apply_mesa_cache_and_turnip_debug(
            caps,
            settings,
            "",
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

/// Only Android ARM64 supports the native DXVK backend and x86 PE proxies.
fn select_x86_native(caps: &DeviceCaps) -> bool {
    caps.platform == Platform::Android
        && caps.host_arch == HostArch::Aarch64
        && caps.available_components.dxvk_x86_native
}

/// Both ARM64 hosts prefer native ARM64EC and retain the x64 FEX fallback.
fn select_x64_variant(caps: &DeviceCaps) -> (&'static str, bool) {
    if caps.host_arch == HostArch::Aarch64 && caps.available_components.dxvk_arm64ec {
        return ("arm64ec", true);
    }
    ("x64", caps.available_components.dxvk_x64)
}

fn vulkan_caps_meets(vk: &VulkanCaps, min_api_version: u32) -> bool {
    !vk.device_name.trim().is_empty() && vk.api_version >= min_api_version
}

pub(crate) fn resolve_turnip(
    pref: TriState,
    caps: &DeviceCaps,
    min_api_version: u32,
    warnings: &mut Vec<String>,
) -> bool {
    if caps.platform != Platform::Android {
        if pref == TriState::On {
            warnings.push("turnip=on ignored on non-Android platform".to_string());
        }
        return false;
    }

    let turnip_staged = caps.available_components.turnip
        && caps.available_components.wine_vulkan
        && caps.available_components.vk_loader;
    let turnip_probed_any = caps
        .turnip_vulkan
        .as_ref()
        .is_some_and(|vk| vulkan_caps_meets(vk, VK_API_VERSION_1_1));
    let turnip_meets = caps
        .turnip_vulkan
        .as_ref()
        .is_some_and(|vk| vulkan_caps_meets(vk, min_api_version));
    let system_probed_any = caps
        .system_vulkan
        .as_ref()
        .is_some_and(|vk| vulkan_caps_meets(vk, VK_API_VERSION_1_1));
    let system_meets = caps
        .system_vulkan
        .as_ref()
        .is_some_and(|vk| vulkan_caps_meets(vk, min_api_version));
    let turnip_usable = turnip_staged && caps.kgsl_accessible && turnip_meets;

    match pref {
        TriState::On => {
            if !turnip_staged {
                warnings.push(
                    "turnip=on requested, but native winevulkan, Turnip, or vk_loader is not staged"
                        .to_string(),
                );
            } else if !caps.kgsl_accessible {
                warnings.push(
                    "turnip=on requested, but /dev/kgsl-3d0 is not accessible on this device"
                        .to_string(),
                );
            } else if !turnip_probed_any {
                warnings.push(
                    "turnip=on requested, but bundled Turnip Vulkan probe failed on this device"
                        .to_string(),
                );
            } else if !turnip_meets {
                warnings.push(
                    "turnip=on requested, but bundled Turnip Vulkan API version is below backend requirements"
                        .to_string(),
                );
            }
            true
        }
        TriState::Off => {
            if !system_probed_any {
                warnings.push(
                    "turnip=off requested, but system Vulkan driver is unavailable on this device"
                        .to_string(),
                );
            } else if !system_meets {
                warnings.push(
                    "turnip=off requested, but system Vulkan API version is below backend requirements"
                        .to_string(),
                );
            }
            false
        }
        TriState::Auto => {
            if turnip_usable {
                true
            } else if system_meets {
                false
            } else if turnip_staged
                && caps.kgsl_accessible
                && turnip_probed_any
                && !system_probed_any
            {
                warnings.push(
                    "Bundled Turnip Vulkan API version is below backend requirements and system Vulkan is unavailable"
                        .to_string(),
                );
                true
            } else if system_probed_any {
                warnings.push(
                    "Bundled Turnip is unusable on this device and system Vulkan API version is below backend requirements"
                        .to_string(),
                );
                false
            } else {
                warnings.push(
                    "Neither bundled Turnip nor system Vulkan is usable on this device; Vulkan rendering may fail"
                        .to_string(),
                );
                false
            }
        }
    }
}

/// 判断当前设备是否需要为 Adreno 740 启用 `TP_UBWC_FLAG_HINT`。
///
/// Mesa Turnip 为兼容早期 Android 13/14 的 v6xx 固件，对 Adreno 740 默认关闭
/// `TPL1_DBG_ECO_CNTL1.TP_UBWC_FLAG_HINT`。Android 15/16 及 v676+ 高通系统驱动
/// 启用了该位；两端不一致会导致 UBWC 出现竖条、16x4 黑块与棋盘格花屏。
pub(crate) fn needs_a740_tp_ubwc_flag_hint(caps: &DeviceCaps) -> bool {
    let is_a740 = caps.gpu.contains("740")
        || caps
            .system_vulkan
            .as_ref()
            .is_some_and(|vk| vk.device_name.contains("740"))
        || caps
            .turnip_vulkan
            .as_ref()
            .is_some_and(|vk| vk.device_name.contains("740"));
    if !is_a740 {
        return false;
    }
    if caps.api_level >= 35 {
        return true;
    }
    // Qualcomm Vulkan driverVersion encoding: (major << 22) | (minor << 12) | patch,
    // e.g. 512.676.1 -> 0x802a4001.
    caps.system_vulkan.as_ref().is_some_and(|vk| {
        let major = vk.driver_version >> 22;
        let minor = (vk.driver_version >> 12) & 0x3ff;
        major == 512 && minor >= 676
    })
}

/// 启用 Mesa 单文件着色器磁盘缓存并设置 Turnip `TU_DEBUG` 与设备特性标志。
pub(crate) fn apply_mesa_cache_and_turnip_debug(
    caps: &DeviceCaps,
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

    if needs_a740_tp_ubwc_flag_hint(caps) {
        env.insert(
            "FD_DEV_FEATURES".to_string(),
            "enable_tp_ubwc_flag_hint=1".to_string(),
        );
    }

    match settings.turnip_debug.as_deref() {
        Some("") => {
            // 用户显式留空，表示不注入 TU_DEBUG
        }
        Some(custom) => {
            env.insert("TU_DEBUG".to_string(), custom.to_string());
        }
        None => {
            if !default_turnip_debug.is_empty() {
                env.insert("TU_DEBUG".to_string(), default_turnip_debug.to_string());
            }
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
    build_dxvk_conf_with_options(overrides, 0, None)
}

fn build_dxvk_conf_with_options(
    overrides: &BTreeMap<String, String>,
    fps: u32,
    compiler_threads: Option<u32>,
) -> String {
    let fps = fps.to_string();
    let threads = compiler_threads.map(|n| n.to_string());
    let mut base_defaults = vec![
        ("d3d9.maxFrameRate", fps.as_str()),
        ("dxgi.maxFrameRate", fps.as_str()),
        ("dxvk.latencySleep", "False"),
    ];
    if let Some(ref threads) = threads {
        base_defaults.push(("dxvk.numCompilerThreads", threads.as_str()));
    }

    let mut out = String::from("# umeshu-managed-v2\n");
    for &(key, default_val) in &base_defaults {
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn x64_launcher_keeps_the_unix_driver_for_wow64_children_only_on_android() {
        let mut caps = DeviceCaps {
            platform: Platform::Android,
            host_arch: HostArch::Aarch64,
            ..DeviceCaps::default()
        };
        caps.available_components.dxvk_x86_native = true;
        caps.available_components.dxvk_x64 = true;
        let plan = plan_dxvk(ExecutableArch::X64, &GameSettings::default(), &caps);
        assert_eq!(plan.env["DXVK_WSI_DRIVER"], "Umeshu");
        for (variant, dir) in [("x64", "system32"), ("x32-native", "syswow64")] {
            assert!(plan.stage_files.iter().any(|file| {
                file.asset_id == format!("dxvk/{variant}/d3d9.dll")
                    && file.target_in_prefix == format!("drive_c/windows/{dir}/d3d9.dll")
            }));
        }
        caps.platform = Platform::Macos;
        let plan = plan_dxvk(ExecutableArch::X64, &GameSettings::default(), &caps);
        assert!(!plan.env.contains_key("DXVK_WSI_DRIVER"));
    }

    #[test]
    fn arm64_hosts_prefer_hybrid_dlls_for_main_and_child_x64_processes() {
        for platform in [Platform::Android, Platform::Macos] {
            let mut caps = DeviceCaps {
                platform,
                host_arch: HostArch::Aarch64,
                ..DeviceCaps::default()
            };
            caps.available_components.dxvk_arm64ec = true;
            caps.available_components.dxvk_x86_native = true;
            for has_fallback in [true, false] {
                caps.available_components.dxvk_x64 = has_fallback;
                for arch in [ExecutableArch::X64, ExecutableArch::X86] {
                    let plan = plan_dxvk(arch, &GameSettings::default(), &caps);
                    assert!(
                        !plan
                            .stage_files
                            .iter()
                            .any(|file| file.asset_id.starts_with("dxvk/x64/"))
                    );
                    for dll in D3D_CORE_DLLS.iter().chain(D3D_OPTIONAL_DLLS) {
                        assert!(plan.stage_files.iter().any(|file| {
                            file.asset_id == format!("dxvk/arm64ec/{dll}")
                                && file.target_in_prefix
                                    == format!("drive_c/windows/system32/{dll}")
                        }));
                    }
                    assert_eq!(
                        plan.stage_files
                            .iter()
                            .any(|file| file.asset_id == "dxvk/arm64ec/dxgi.dll"
                                && file.target_in_prefix == "umeshu-overrides/dxgi.dll"),
                        arch == ExecutableArch::X64
                    );
                }
            }
            caps.host_arch = HostArch::X86_64;
            assert_eq!(select_x64_variant(&caps), ("x64", false));
            caps.available_components.dxvk_x64 = true;
            assert_eq!(select_x64_variant(&caps), ("x64", true));
        }
    }

    #[test]
    fn android_pe_dxvk_stages_optional_dlls_for_both_guest_architectures() {
        let mut caps = DeviceCaps {
            platform: Platform::Android,
            ..DeviceCaps::default()
        };
        caps.available_components.dxvk_x86 = true;
        caps.available_components.dxvk_x64 = true;
        for (arch, variant, system) in [
            (ExecutableArch::X86, "x32", "syswow64"),
            (ExecutableArch::X64, "x64", "system32"),
        ] {
            let plan = plan_dxvk(arch, &GameSettings::default(), &caps);
            let dlls = [
                "d3d8",
                "d3d9",
                "d3d10",
                "d3d10_1",
                "d3d10core",
                "d3d11",
                "dxgi",
            ];
            let system_dir = format!("drive_c/windows/{system}");
            for dll in dlls {
                let optional = !matches!(dll, "d3d9" | "d3d11" | "dxgi");
                for dir in [system_dir.as_str(), "umeshu-overrides"] {
                    assert!(plan.stage_files.iter().any(|s| {
                        s.asset_id == format!("dxvk/{variant}/{dll}.dll")
                            && s.target_in_prefix == format!("{dir}/{dll}.dll")
                            && s.optional == optional
                    }));
                }
                assert!(
                    plan.backend_dll_overrides
                        .iter()
                        .any(|(name, mode)| name == dll && mode == "n,b")
                );
            }
        }
    }

    fn dxvk_conf_from_plan(platform: Platform, overrides: BTreeMap<String, String>) -> String {
        let caps = DeviceCaps {
            platform,
            ..DeviceCaps::default()
        };
        let settings = GameSettings {
            dxvk_conf_overrides: overrides,
            ..GameSettings::default()
        };
        let plan = plan_dxvk(ExecutableArch::X64, &settings, &caps);
        plan.write_files
            .into_iter()
            .find(|w| w.target_in_prefix == "dxvk.conf")
            .expect("dxvk.conf must be emitted")
            .contents
    }

    #[test]
    fn android_dxvk_caps_compiler_threads_by_default_and_allows_override() {
        let default_conf = dxvk_conf_from_plan(Platform::Android, BTreeMap::new());
        assert!(default_conf.contains("dxvk.numCompilerThreads = 2\n"));
        assert_eq!(default_conf.matches("dxvk.numCompilerThreads").count(), 1);

        let overridden_conf = dxvk_conf_from_plan(
            Platform::Android,
            BTreeMap::from([("dxvk.numCompilerThreads".to_string(), "4".to_string())]),
        );
        assert!(overridden_conf.contains("dxvk.numCompilerThreads = 4\n"));
        assert!(!overridden_conf.contains("dxvk.numCompilerThreads = 2\n"));
        assert_eq!(
            overridden_conf.matches("dxvk.numCompilerThreads").count(),
            1
        );
    }

    #[test]
    fn macos_dxvk_caps_compiler_threads_by_default_and_allows_override() {
        let default_conf = dxvk_conf_from_plan(Platform::Macos, BTreeMap::new());
        assert!(default_conf.contains("dxvk.numCompilerThreads = 4\n"));
        assert_eq!(default_conf.matches("dxvk.numCompilerThreads").count(), 1);

        let overridden_conf = dxvk_conf_from_plan(
            Platform::Macos,
            BTreeMap::from([("dxvk.numCompilerThreads".to_string(), "8".to_string())]),
        );
        assert!(overridden_conf.contains("dxvk.numCompilerThreads = 8\n"));
        assert!(!overridden_conf.contains("dxvk.numCompilerThreads = 4\n"));
        assert_eq!(
            overridden_conf.matches("dxvk.numCompilerThreads").count(),
            1
        );
    }

    #[test]
    fn build_dxvk_conf_preserves_default_keys() {
        let standalone = build_dxvk_conf(&BTreeMap::new());
        assert_eq!(
            standalone,
            "# umeshu-managed-v2\nd3d9.maxFrameRate = 0\ndxgi.maxFrameRate = 0\ndxvk.latencySleep = False\n"
        );
    }

    #[test]
    fn a740_tp_ubwc_flag_hint_matches_android_15_or_v676_blobs() {
        let a740_old = DeviceCaps {
            platform: Platform::Android,
            gpu: "Adreno (TM) 740".to_string(),
            api_level: 34,
            system_vulkan: Some(VulkanCaps {
                device_name: "Adreno (TM) 740".to_string(),
                api_version: VK_API_VERSION_1_3,
                driver_version: (512 << 22) | (615 << 12),
                ..VulkanCaps::default()
            }),
            ..DeviceCaps::default()
        };
        assert!(!needs_a740_tp_ubwc_flag_hint(&a740_old));

        let a740_android16 = DeviceCaps {
            api_level: 36,
            ..a740_old.clone()
        };
        assert!(needs_a740_tp_ubwc_flag_hint(&a740_android16));

        let a740_v676_api34 = DeviceCaps {
            system_vulkan: Some(VulkanCaps {
                device_name: "Adreno (TM) 740".to_string(),
                api_version: VK_API_VERSION_1_3,
                driver_version: (512 << 22) | (676 << 12) | 1,
                ..VulkanCaps::default()
            }),
            ..a740_old.clone()
        };
        assert!(needs_a740_tp_ubwc_flag_hint(&a740_v676_api34));

        let a750_android16 = DeviceCaps {
            gpu: "Adreno (TM) 750".to_string(),
            api_level: 36,
            system_vulkan: Some(VulkanCaps {
                device_name: "Adreno (TM) 750".to_string(),
                api_version: VK_API_VERSION_1_3,
                driver_version: (512 << 22) | (762 << 12),
                ..VulkanCaps::default()
            }),
            ..a740_old
        };
        assert!(!needs_a740_tp_ubwc_flag_hint(&a750_android16));
    }
}
