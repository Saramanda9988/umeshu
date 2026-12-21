//! 四条图形通路（GDI、cnc-ddraw、DXVK、OpenGL/Zink）的纯规划子模块。

pub mod cnc_ddraw;
pub mod dxvk;
pub mod gdi;
pub mod opengl;

use crate::{DeviceCaps, LiveControlsPlan, StageFile, SurfaceBackendKind, WriteFile};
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
        GraphicsOverride::Dxvk => GraphicsPath::DxvkVulkan,
        GraphicsOverride::OpenGl => GraphicsPath::OpenGlVulkan,
    }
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
        GraphicsPath::GdiDirtySurface => gdi::plan_gdi(),
        GraphicsPath::CncDdraw => cnc_ddraw::plan_cnc_ddraw(arch, facts, settings, caps),
        GraphicsPath::DxvkVulkan => dxvk::plan_dxvk(arch, settings, caps),
        GraphicsPath::OpenGlVulkan => opengl::plan_opengl(arch, settings, caps),
    }
}
