//! Vulkan 1.1 compute shaders for incremental presentation.

use crate::shaders_spv;

/// Output treatments, matching the Vulkan style push constant.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[repr(u32)]
pub enum DisplayStyle {
    /// Preserve the source colors.
    #[default]
    None = 0,
    /// Aperture grille with warm phosphors.
    Crt = 1,
    /// Backlit LCD with a fine subpixel grid.
    Lcd = 2,
    /// Low-glare reading tint.
    WarmPaper = 3,
}

impl DisplayStyle {
    /// Decode a C or shader mode without constructing an invalid enum.
    pub const fn from_raw(value: u32) -> Option<Self> {
        match value {
            0 => Some(Self::None),
            1 => Some(Self::Crt),
            2 => Some(Self::Lcd),
            3 => Some(Self::WarmPaper),
            _ => None,
        }
    }
}

/// Optional display passes, both disabled by default.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct DisplayEffects {
    /// Resolve alternating color pairs before scaling.
    pub dedither: bool,
    /// Apply a screen-space treatment after scaling.
    pub style: DisplayStyle,
}

/// A compute pass in the display pipeline.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DisplayShader {
    /// Compare consecutive frames and mark changed input tiles.
    TileDiff,
    /// Collect active tiles around changed regions for the selected filter.
    TileExpand,
    /// Convert the active tile count to indirect dispatch dimensions.
    TileFinalizeIndirect,
    /// Upscale with FSR 1.0 edge-adaptive spatial upsampling.
    Fsr1Easu,
    /// Sharpen the FSR 1.0 output with robust contrast-adaptive sharpening.
    Fsr1Rcas,
    /// Compute luminance and Sobel gradients for Anime4K Fast.
    Anime4kFastLuma,
    /// Upscale with Anime4K Fast using the luminance gradients.
    Anime4kFastUpscale,
    /// Resolve checkerboard patterns in the raw input.
    Dedither,
    /// Apply a screen-space treatment to freshly rendered tiles.
    DisplayStyle,
    /// Outline active tiles on the output image for diagnostics.
    DamageOverlay,
}

impl DisplayShader {
    /// Return the SPIR-V module as 32-bit words for Vulkan shader creation.
    #[must_use]
    pub const fn spirv_words(self) -> &'static [u32] {
        match self {
            Self::TileDiff => shaders_spv::TILE_DIFF_SPV,
            Self::TileExpand => shaders_spv::TILE_EXPAND_SPV,
            Self::TileFinalizeIndirect => shaders_spv::TILE_FINALIZE_INDIRECT_SPV,
            Self::Fsr1Easu => shaders_spv::FSR1_EASU_SPV,
            Self::Fsr1Rcas => shaders_spv::FSR1_RCAS_SPV,
            Self::Anime4kFastLuma => shaders_spv::ANIME4K_FAST_LUMA_SPV,
            Self::Anime4kFastUpscale => shaders_spv::ANIME4K_FAST_UPSCALE_SPV,
            Self::Dedither => shaders_spv::DEDITHER_SPV,
            Self::DisplayStyle => shaders_spv::DISPLAY_STYLE_SPV,
            Self::DamageOverlay => shaders_spv::DAMAGE_OVERLAY_SPV,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::DisplayShader;

    #[test]
    fn every_shader_has_spirv_magic() {
        for shader in [
            DisplayShader::TileDiff,
            DisplayShader::TileExpand,
            DisplayShader::TileFinalizeIndirect,
            DisplayShader::Fsr1Easu,
            DisplayShader::Fsr1Rcas,
            DisplayShader::Anime4kFastLuma,
            DisplayShader::Anime4kFastUpscale,
            DisplayShader::Dedither,
            DisplayShader::DisplayStyle,
            DisplayShader::DamageOverlay,
        ] {
            assert_eq!(
                shader.spirv_words().first(),
                Some(&0x0723_0203),
                "{shader:?}"
            );
        }
    }
}
