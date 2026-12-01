//! 纯 GDI / 窗口表面脏区直通图形通路规划。

use super::GraphicsPlanOutput;
use crate::{LiveControlsPlan, SurfaceBackendKind};
use std::collections::BTreeMap;

/// 生成纯 GDI 图形通路规划（CPU 表面、无附加图形 DLL 覆盖）。
pub(crate) fn plan_gdi() -> GraphicsPlanOutput {
    GraphicsPlanOutput {
        surface_backend: SurfaceBackendKind::Cpu,
        use_turnip: false,
        backend_dll_overrides: Vec::new(),
        env: BTreeMap::new(),
        prefix_env_paths: BTreeMap::new(),
        stage_files: Vec::new(),
        write_files: Vec::new(),
        live_controls: LiveControlsPlan::default(),
        warnings: Vec::new(),
    }
}
