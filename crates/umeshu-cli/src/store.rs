//! Private per-game Wine prefix directories.
//!
//! Re-exported from `umeshu-host` so desktop and Android share one implementation.

pub(crate) use umeshu_host::prefix_store::{PrefixLock, lock_prefix};
pub use umeshu_host::prefix_store::{PrefixInfo, PrefixStore, discover_save_dirs};
