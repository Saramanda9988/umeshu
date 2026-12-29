//! Cross-platform frame damage tracking and Vulkan compute shaders.

mod bypass;
pub mod damage;
pub mod ffi;
mod regions;
pub mod shaders;
mod shaders_spv;

pub use shaders::{DisplayEffects, DisplayShader, DisplayStyle};

/// Configured display filter, using the numeric IDs in `umeshu_display.h`.
/// Bilinear video bypass is an effective filter only, never a configuration.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[repr(u32)]
pub enum UpscalerMode {
    /// Preserve the input resolution.
    #[default]
    Off = 0,
    /// FSR 1.0 spatial upscaling and sharpening.
    Fsr1 = 1,
    /// Anime4K Fast upscaling.
    Anime4kFast = 2,
}

impl UpscalerMode {
    /// Return the filter ID used by the display C ABI.
    #[must_use]
    pub const fn to_raw(self) -> u32 {
        self as u32
    }

    /// Decode a configured filter ID, rejecting unknown or effective-only IDs.
    #[must_use]
    pub const fn from_raw(raw: u32) -> Option<Self> {
        match raw {
            0 => Some(Self::Off),
            1 => Some(Self::Fsr1),
            2 => Some(Self::Anime4kFast),
            _ => None,
        }
    }

    /// Multiplier for each input dimension.
    #[must_use]
    pub const fn scale_factor(self) -> u32 {
        match self {
            Self::Off => 1,
            Self::Fsr1 | Self::Anime4kFast => 2,
        }
    }

    /// Radius of the filter's receptive field in input pixels.
    #[must_use]
    pub const fn receptive_field_px(self) -> u32 {
        match self {
            Self::Off => 0,
            Self::Fsr1 => 2,
            Self::Anime4kFast => 6,
        }
    }

    /// Number of surrounding tile rings needed to cover the receptive field.
    #[must_use]
    pub const fn expand_radius_tiles(self) -> u32 {
        self.receptive_field_px().div_ceil(damage::TILE_SIZE)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn configured_filters_match_host_ids_and_footprints() {
        assert_eq!(UpscalerMode::default(), UpscalerMode::Off);
        for (mode, id, scale, pixels, tiles) in [
            (UpscalerMode::Off, 0, 1, 0, 0),
            (UpscalerMode::Fsr1, 1, 2, 2, 1),
            (UpscalerMode::Anime4kFast, 2, 2, 6, 1),
        ] {
            assert_eq!(mode.to_raw(), id);
            assert_eq!(UpscalerMode::from_raw(id), Some(mode));
            assert_eq!(mode.scale_factor(), scale);
            assert_eq!(mode.receptive_field_px(), pixels);
            assert_eq!(mode.expand_radius_tiles(), tiles);
        }
        assert_eq!(UpscalerMode::from_raw(damage::UPSCALER_BILINEAR), None);
        assert_eq!(UpscalerMode::from_raw(u32::MAX), None);
    }
}
