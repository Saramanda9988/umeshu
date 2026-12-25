//! macOS backend for Apple Silicon game managers using bundled ARM64 Wine,
//! FEX, MoltenVK and the umeshu-display Vulkan Present Layer.

pub mod overrides;
mod paths;
pub mod probe;
mod registry;
pub mod rpc;
pub mod runner;
mod store;

/// Errors returned by the host filesystem, planner, serializer, or Wine.
pub type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
