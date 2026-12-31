//! 图形通路（GDI、cnc-ddraw、DXVK、DXMT、OpenGL/Zink）的纯规划子模块。

pub mod cnc_ddraw;
pub mod dxmt;
pub mod dxvk;
pub mod gdi;
pub mod opengl;

use crate::{DeviceCaps, LiveControlsPlan, StageFile, StageMode, SurfaceBackendKind, WriteFile};
use std::collections::BTreeMap;
use umeshu_profile::{
    ExecutableArch, GameFacts, GameSettings, GraphicsOverride, GraphicsPath,
};

/// 图形通路规划产出的增量结果。
pub(crate) struct GraphicsPlanOutput {
    pub surface_backend: SurfaceBackendKind,
    pub use_turnip: bool,
    pub backend_dll_overrides: Vec<(String, String)>,
    pub env: BTreeMap<String, String>,
    pub prefix_env_paths: BTreeMap<String, String>,
    pub stage_files: Vec<StageFile>,
    pub write_files: Vec<WriteFile>,
    pub live_controls: LiveControlsPlan,
    pub warnings: Vec<String>,
}

/// 根据用户覆盖与目录识别结果解析最终图形通路。
#[must_use]
pub fn resolve_graphics_path(facts: &GameFacts, settings: &GameSettings) -> GraphicsPath {
    match settings.graphics_override {
        GraphicsOverride::Auto => facts.recommended_graphics,
        GraphicsOverride::Gdi => GraphicsPath::GdiDirtySurface,
        GraphicsOverride::CncDdraw => GraphicsPath::CncDdraw,
        GraphicsOverride::Dxmt => GraphicsPath::DxmtMetal,
        GraphicsOverride::Dxvk => GraphicsPath::DxvkVulkan,
        GraphicsOverride::OpenGl => GraphicsPath::OpenGlVulkan,
    }
}

/// The macOS offscreen driver has no WGL surface. Keep OpenGL on Wine's Cocoa driver.
#[must_use]
pub fn requires_cocoa_opengl(graphics: GraphicsPath, writes: &[WriteFile]) -> bool {
    graphics == GraphicsPath::OpenGlVulkan
        || (graphics == GraphicsPath::CncDdraw
            && writes.iter().any(|file| {
                file.target_in_prefix.ends_with("/ddraw.ini")
                    && cnc_ddraw::uses_opengl(&file.contents)
            }))
}

/// 解析生效的帧率上限：
/// - `None` 表示默认 `60` FPS；
/// - `Some(0)` 表示不限帧（返回 `0`）；
/// - `Some(n)` 限制在 `15..=120` 范围内。
#[must_use]
pub const fn effective_fps_cap(frame_rate_cap: Option<u32>) -> u32 {
    match frame_rate_cap {
        None => 60,
        Some(0) => 0,
        Some(n) => {
            if n < 15 {
                15
            } else if n > 120 {
                120
            } else {
                n
            }
        }
    }
}

/// 按图形通路分发生成对应的环境变量、暂存文件、配置文件与实时控制描述。
pub(crate) fn plan_graphics(
    graphics: GraphicsPath,
    arch: ExecutableArch,
    facts: &GameFacts,
    settings: &GameSettings,
    caps: &DeviceCaps,
) -> GraphicsPlanOutput {
    match graphics {
        GraphicsPath::GdiDirtySurface => {
            let mut output = gdi::plan_gdi();
            if facts.recommended_graphics == GraphicsPath::GdiDirtySurface
                && (facts.bundled_configs.has_ddraw_ini
                    || facts.proxy_dlls.iter().any(|name| name == "ddraw"))
            {
                // A bundled ddraw proxy can also lack IDirect3D7::CreateDevice.
                output
                    .backend_dll_overrides
                    .push(("ddraw".into(), "b".into()));
            }
            output
        }
        GraphicsPath::DxmtMetal => dxmt::plan_dxmt(arch, settings, caps),
        GraphicsPath::CncDdraw => cnc_ddraw::plan_cnc_ddraw(arch, facts, settings, caps),
        GraphicsPath::DxvkVulkan => dxvk::plan_dxvk(arch, settings, caps),
        GraphicsPath::OpenGlVulkan => opengl::plan_opengl(arch, settings, caps),
    }
}

pub(super) const D3D_CORE_DLLS: &[&str] = &["d3d9.dll", "d3d11.dll", "dxgi.dll"];
pub(super) const D3D_NATIVE_REQUIRED_DLLS: &[&str] = &["dxgi.dll", "d3d11.dll"];
pub(super) const D3D_OPTIONAL_DLLS: &[&str] =
    &["d3d10core.dll", "d3d8.dll", "d3d10.dll", "d3d10_1.dll"];

fn stage_d3d_set(
    backend: &str,
    arch_dir: &str,
    windows_dir: &str,
    copy_to_overrides: bool,
    unavailable: impl Fn(&str) -> bool,
    out: &mut Vec<StageFile>,
) {
    let required = if arch_dir == "x32-native" {
        D3D_NATIVE_REQUIRED_DLLS
    } else {
        D3D_CORE_DLLS
    };
    let bridge = match (backend, arch_dir) {
        ("dxmt", "x32-native") => Some("dxmt_native.dll"),
        ("dxmt", _) => Some("winemetal.dll"),
        _ => None,
    };
    for dll in D3D_CORE_DLLS
        .iter()
        .chain(D3D_OPTIONAL_DLLS)
        .copied()
        .chain(bridge)
    {
        if unavailable(dll) {
            continue;
        }
        let optional = bridge != Some(dll) && !required.contains(&dll);
        let asset_id = format!("{backend}/{arch_dir}/{dll}");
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
