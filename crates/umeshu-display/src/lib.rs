//! Cross-platform frame damage tracking and Vulkan compute shaders.

pub mod damage;
pub mod ffi;
pub mod shaders;
mod shaders_spv;

pub use shaders::DisplayShader;
