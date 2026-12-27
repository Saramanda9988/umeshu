//! Umeshu 统一字体子系统（OpenType/TTC 解析、Windows/视觉小说别名目录、
//! 轻量虚拟别名 TTC 合成与缓存、Wine 字体暂存及注册表规划）。
//!
//! 本 crate 保持纯 Rust、零额外外部依赖、全平台桌面可测，作为 Android、macOS
//! 与桌面 CLI 共享的字体唯一真源。

pub mod catalog;
pub mod plan;
pub mod sfnt;
pub mod ttc;

pub use catalog::{AliasRegion, CompatAlias};
pub use plan::{
    DESKTOP_REG_PATH, FONT_ASSOC_CHARSET_PATH, FONT_LINK_PATH, FONT_REG_ROOT, FONT_STAMP_VERSION,
    FONT_SUBSTITUTES_PATH, FONTS_REG_PATH, FontPlan, FontPlanInput, FontRegistryEntry,
    FontRegistryValue, FontStageFile, SystemFontInfo, plan_fonts,
};
pub use sfnt::{ParsedFace, TableRecord, read_font_families};
pub use ttc::{ensure_compat_cjk_ttc, is_compat_cjk_font_target};
