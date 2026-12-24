//! 原生 OpenGL（`umeshu-gl` + Mesa Zink -> Vulkan）图形通路规划逻辑。

use super::GraphicsPlanOutput;
use super::dxvk::{
    VK_API_VERSION_1_1, apply_live_fps_control, apply_mesa_cache_and_turnip_debug, resolve_turnip,
};
use crate::{DeviceCaps, LiveControlsPlan, Platform, SurfaceBackendKind};
use std::collections::BTreeMap;
use umeshu_profile::{ExecutableArch, GameSettings};

/// 生成 OpenGL -> Vulkan 通路的环境变量、着色器缓存与帧率控制计划。
pub(crate) fn plan_opengl(
    _arch: ExecutableArch,
    settings: &GameSettings,
    caps: &DeviceCaps,
) -> GraphicsPlanOutput {
    let mut env = BTreeMap::new();
    let mut prefix_env_paths = BTreeMap::new();
    let mut write_files = Vec::new();
    let mut warnings = Vec::new();
    let mut use_turnip = false;
    let mut live_controls = LiveControlsPlan::default();

    match caps.platform {
        Platform::Android => {
            env.insert("UMESHU_GL_NATIVE".to_string(), "1".to_string());
            env.insert("GALLIUM_DRIVER".to_string(), "zink".to_string());
            env.insert(
                "MESA_LOADER_DRIVER_OVERRIDE".to_string(),
                "zink".to_string(),
            );
            env.insert("LIBGL_ALWAYS_SOFTWARE".to_string(), "0".to_string());
            env.insert(
                "MESA_SHADER_CACHE_DISABLE".to_string(),
                "false".to_string(),
            );
            env.insert(
                "MESA_DISK_CACHE_SINGLE_FILE".to_string(),
                "true".to_string(),
            );
            prefix_env_paths.insert(
                "MESA_SHADER_CACHE_DIR".to_string(),
                "mesa-cache".to_string(),
            );

            use_turnip = resolve_turnip(settings.turnip, caps, VK_API_VERSION_1_1, &mut warnings);
            if use_turnip {
                // Keep sysmem,noubwc on Android OpenGL/Zink as well: GMEM tiling
                // and mesa_glthread=true can trigger Turnip/Zink VK_ERROR_DEVICE_LOST
                // GPU hangs on Adreno 7xx with linear AHB swapchains.
                // Also disable Zink's Turnip-only renderpass reordering (ZINK_DEBUG=norp):
                // track_renderpasses targets GMEM tiling (disabled on desktop GPUs) and
                // causes Adreno 740 VK_ERROR_DEVICE_LOST under sysmem,noubwc.
                apply_mesa_cache_and_turnip_debug(
                    settings,
                    "sysmem,noubwc",
                    &mut env,
                    &mut prefix_env_paths,
                );
                env.insert("ZINK_DEBUG".to_string(), "norp".to_string());
            }
            live_controls = apply_live_fps_control(
                settings,
                &mut env,
                &mut prefix_env_paths,
                &mut write_files,
            );

            if !caps.available_components.opengl_native {
                warnings.push(
                    "Native OpenGL bridge (libumeshu_gl.so) is not staged; OpenGL games may fail to create a context"
                        .to_string(),
                );
            }
            if !caps.available_components.mesa_zink {
                warnings.push(
                    "Mesa Zink runtime is not staged; hardware OpenGL-on-Vulkan translation is unavailable"
                        .to_string(),
                );
            }
        }
        Platform::Macos => {
            warnings.push(
                "macOS host Wine uses Apple OpenGL (capped at OpenGL 4.1 Core / 2.1 Compatibility); games requiring newer OpenGL features may need MoltenVK/Zink or Linux"
                    .to_string(),
            );
        }
        Platform::Linux => {
            // Desktop Linux uses host Wine's opengl32 backed by the system GL/Zink driver.
        }
    }

    GraphicsPlanOutput {
        surface_backend: SurfaceBackendKind::Vulkan,
        use_turnip,
        backend_dll_overrides: Vec::new(),
        env,
        prefix_env_paths,
        stage_files: Vec::new(),
        write_files,
        live_controls,
        warnings,
    }
}
