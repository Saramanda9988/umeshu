//! Filesystem boundaries and atomic replacement for executor-owned files.
//!
//! Re-exported from `umeshu-host` so desktop and Android share one implementation.

pub(crate) use umeshu_host::paths::{location, reject_link, stage_atomic, write_atomic};
pub use umeshu_host::paths::{resolve_inside_dir, resolve_target_in_prefix};
