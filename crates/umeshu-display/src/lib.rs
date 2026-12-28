//! Cross-platform frame damage tracking and Vulkan compute shaders.

mod bypass;
pub mod damage;
pub mod ffi;
mod regions;
pub mod shaders;
mod shaders_spv;

pub use shaders::{DisplayEffects, DisplayShader, DisplayStyle};
