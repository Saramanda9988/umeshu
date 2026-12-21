//! Standard desktop OpenGL pixel format catalog and WGL `ChoosePixelFormat` matcher.

use crate::abi::{UMESHU_GL_PF_FLAG_DOUBLEBUFFER, UMESHU_GL_PF_FLAG_SRGB, UmeshuGlPixelFormat};

/// Static catalog of desktop RGBA8 pixel formats exposed to Wine's WGL layer.
pub const PIXEL_FORMATS: &[UmeshuGlPixelFormat] = &[
    // 1: RGBA8, D24S8, double-buffered (most common desktop default)
    UmeshuGlPixelFormat {
        format_id: 1,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 24,
        stencil_bits: 8,
        samples: 0,
        flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
        _pad0: 0,
    },
    // 2: RGBA8, D24S8, double-buffered, sRGB
    UmeshuGlPixelFormat {
        format_id: 2,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 24,
        stencil_bits: 8,
        samples: 0,
        flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER | UMESHU_GL_PF_FLAG_SRGB,
        _pad0: 0,
    },
    // 3: RGBA8, D32, double-buffered
    UmeshuGlPixelFormat {
        format_id: 3,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 32,
        stencil_bits: 0,
        samples: 0,
        flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
        _pad0: 0,
    },
    // 4: RGBA8, D16, double-buffered
    UmeshuGlPixelFormat {
        format_id: 4,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 16,
        stencil_bits: 0,
        samples: 0,
        flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
        _pad0: 0,
    },
    // 5: RGBA8, no depth/stencil, double-buffered
    UmeshuGlPixelFormat {
        format_id: 5,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 0,
        stencil_bits: 0,
        samples: 0,
        flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
        _pad0: 0,
    },
    // 6: RGBA8, D24S8, single-buffered
    UmeshuGlPixelFormat {
        format_id: 6,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 24,
        stencil_bits: 8,
        samples: 0,
        flags: 0,
        _pad0: 0,
    },
    // 7: RGBA8, D24S8, double-buffered, 2x MSAA
    UmeshuGlPixelFormat {
        format_id: 7,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 24,
        stencil_bits: 8,
        samples: 2,
        flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
        _pad0: 0,
    },
    // 8: RGBA8, D24S8, double-buffered, 4x MSAA
    UmeshuGlPixelFormat {
        format_id: 8,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 24,
        stencil_bits: 8,
        samples: 4,
        flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
        _pad0: 0,
    },
    // 9: RGBA8, D24S8, double-buffered, 4x MSAA, sRGB
    UmeshuGlPixelFormat {
        format_id: 9,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 24,
        stencil_bits: 8,
        samples: 4,
        flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER | UMESHU_GL_PF_FLAG_SRGB,
        _pad0: 0,
    },
    // 10: RGBA8, D24S8, double-buffered, 8x MSAA
    UmeshuGlPixelFormat {
        format_id: 10,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 24,
        stencil_bits: 8,
        samples: 8,
        flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
        _pad0: 0,
    },
    // 11: RGBA8, D24S8, single-buffered, sRGB
    UmeshuGlPixelFormat {
        format_id: 11,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 8,
        depth_bits: 24,
        stencil_bits: 8,
        samples: 0,
        flags: UMESHU_GL_PF_FLAG_SRGB,
        _pad0: 0,
    },
    // 12: RGB8 (no alpha), D24S8, double-buffered
    UmeshuGlPixelFormat {
        format_id: 12,
        red_bits: 8,
        green_bits: 8,
        blue_bits: 8,
        alpha_bits: 0,
        depth_bits: 24,
        stencil_bits: 8,
        samples: 0,
        flags: UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
        _pad0: 0,
    },
];

/// Return the catalog of available pixel formats.
#[must_use]
pub const fn all_pixel_formats() -> &'static [UmeshuGlPixelFormat] {
    PIXEL_FORMATS
}

/// Look up a pixel format by its 1-based WGL format ID.
#[must_use]
pub fn find_pixel_format(format_id: u32) -> Option<&'static UmeshuGlPixelFormat> {
    let id = i32::try_from(format_id).ok()?;
    PIXEL_FORMATS.iter().find(|pf| pf.format_id == id)
}

/// Score a candidate pixel format against a desired descriptor (lower is better).
#[must_use]
pub fn score_pixel_format(candidate: &UmeshuGlPixelFormat, desired: &UmeshuGlPixelFormat) -> i64 {
    let mut penalty: i64 = 0;

    let want_db = (desired.flags & UMESHU_GL_PF_FLAG_DOUBLEBUFFER) != 0;
    let have_db = (candidate.flags & UMESHU_GL_PF_FLAG_DOUBLEBUFFER) != 0;
    if want_db != have_db {
        penalty += 100_000;
    }

    let want_srgb = (desired.flags & UMESHU_GL_PF_FLAG_SRGB) != 0;
    let have_srgb = (candidate.flags & UMESHU_GL_PF_FLAG_SRGB) != 0;
    if want_srgb && !have_srgb {
        penalty += 10_000;
    } else if !want_srgb && have_srgb {
        penalty += 50;
    }

    // Color channel matching: heavily penalize shortfall, slightly penalize excess.
    for (have, want) in [
        (candidate.red_bits, desired.red_bits),
        (candidate.green_bits, desired.green_bits),
        (candidate.blue_bits, desired.blue_bits),
        (candidate.alpha_bits, desired.alpha_bits),
    ] {
        if want > 0 && have < want {
            penalty += i64::from(want - have) * 1_000;
        } else if have > want {
            penalty += i64::from(have - want) * 2;
        }
    }

    // Depth & stencil matching.
    if desired.depth_bits > 0 && candidate.depth_bits < desired.depth_bits {
        penalty += i64::from(desired.depth_bits - candidate.depth_bits) * 500;
    } else if candidate.depth_bits > desired.depth_bits {
        penalty += i64::from(candidate.depth_bits - desired.depth_bits) * 3;
    }

    if desired.stencil_bits > 0 && candidate.stencil_bits < desired.stencil_bits {
        penalty += i64::from(desired.stencil_bits - candidate.stencil_bits) * 400;
    } else if candidate.stencil_bits > desired.stencil_bits {
        penalty += i64::from(candidate.stencil_bits - desired.stencil_bits) * 4;
    }

    // MSAA sample count matching (treat 0 and 1 identically as single-sampled).
    let want_samples = desired.samples.max(1);
    let have_samples = candidate.samples.max(1);
    if want_samples == 1 && have_samples > 1 {
        penalty += i64::from(have_samples - 1) * 500;
    } else if want_samples > have_samples {
        penalty += i64::from(want_samples - have_samples) * 300;
    } else if have_samples > want_samples {
        penalty += i64::from(have_samples - want_samples) * 100;
    }

    penalty
}

/// Choose the best matching 1-based pixel format ID for `desired`.
#[must_use]
pub fn choose_pixel_format(desired: &UmeshuGlPixelFormat) -> i32 {
    PIXEL_FORMATS
        .iter()
        .min_by_key(|pf| (score_pixel_format(pf, desired), pf.format_id))
        .map_or(1, |pf| pf.format_id)
}
