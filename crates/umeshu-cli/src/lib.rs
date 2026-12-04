//! Desktop Wine backend for game managers on Linux and macOS.

pub mod overrides;
mod paths;
pub mod probe;
mod registry;
pub mod rpc;
pub mod runner;
mod store;

/// Errors returned by the host filesystem, planner, serializer, or Wine.
pub type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
