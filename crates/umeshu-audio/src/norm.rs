//! Fast IEEE-754 `f32` to integer PCM normalization matching Wine's `dsound_convert.c`.
//!
//! All conversion routines operate strictly in-place on caller-provided slices
//! with zero heap allocations and no panicking paths.

use crate::SampleFormat;

/// Convert a single `f32` sample to unsigned 8-bit PCM matching Wine's `f_to_8`.
///
/// Maps `[-1.0, 127/128]` to `[0, 255]` with saturation and IEEE round-to-nearest-even.
#[inline]
pub(crate) fn f32_to_u8(value: f32) -> u8 {
    if value.is_nan() {
        return 0x80;
    }
    ((value + 1.0) * 128.0).clamp(0.0, 255.0).round_ties_even() as u8
}

/// Convert a single `f32` sample to signed 16-bit PCM matching Wine's `f_to_16`.
///
/// Maps `[-1.0, 32767/32768]` to `[-32768, 32767]` with saturation and IEEE
/// round-to-nearest-even.
#[inline]
pub(crate) fn f32_to_s16(value: f32) -> i16 {
    (value * 32_768.0)
        .clamp(-32_768.0, 32_767.0)
        .round_ties_even() as i16
}

/// Convert a single `f32` sample to signed 24-bit PCM matching Wine's `f_to_24`.
///
/// Maps `[-1.0, 8388607/8388608]` to `[-8388608, 8388607]` with saturation and
/// IEEE round-to-nearest-even. Returns the signed value in the low 24 bits of an `i32`.
#[inline]
pub(crate) fn f32_to_s24(value: f32) -> i32 {
    (value * 8_388_608.0)
        .clamp(-8_388_608.0, 8_388_607.0)
        .round_ties_even() as i32
}

/// Convert a single `f32` sample to signed 32-bit PCM matching Wine's `f_to_32`.
///
/// Maps `[-1.0, 1.0]` to `[i32::MIN, i32::MAX]` with saturation and IEEE
/// round-to-nearest-even.
#[inline]
pub(crate) fn f32_to_s32(value: f32) -> i32 {
    // 2^31 is exact in f32; Rust's float-to-int cast saturates >= 2^31 to i32::MAX,
    // <= -2^31 to i32::MIN, and NaN to 0 without UB.
    (value * 2_147_483_648.0).round_ties_even() as i32
}

/// Normalize `src` float samples into `dst` bytes in little-endian `format`.
///
/// Caller guarantees `dst.len() >= src.len() * format.bytes_per_sample()`.
pub(crate) fn norm_f32_to_bytes(src: &[f32], dst: &mut [u8], format: SampleFormat) {
    match format {
        SampleFormat::U8 => {
            for (&s, d) in src.iter().zip(dst.iter_mut()) {
                *d = f32_to_u8(s);
            }
        }
        SampleFormat::S16 => {
            for (&s, chunk) in src.iter().zip(dst.chunks_exact_mut(2)) {
                let bytes = f32_to_s16(s).to_le_bytes();
                chunk[0] = bytes[0];
                chunk[1] = bytes[1];
            }
        }
        SampleFormat::S24 => {
            for (&s, chunk) in src.iter().zip(dst.chunks_exact_mut(3)) {
                let bytes = f32_to_s24(s).to_le_bytes();
                chunk[0] = bytes[0];
                chunk[1] = bytes[1];
                chunk[2] = bytes[2];
            }
        }
        SampleFormat::S32 => {
            for (&s, chunk) in src.iter().zip(dst.chunks_exact_mut(4)) {
                let bytes = f32_to_s32(s).to_le_bytes();
                chunk[0] = bytes[0];
                chunk[1] = bytes[1];
                chunk[2] = bytes[2];
                chunk[3] = bytes[3];
            }
        }
        SampleFormat::F32 => {
            for (&s, chunk) in src.iter().zip(dst.chunks_exact_mut(4)) {
                let bytes = s.to_le_bytes();
                chunk[0] = bytes[0];
                chunk[1] = bytes[1];
                chunk[2] = bytes[2];
                chunk[3] = bytes[3];
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn u8_boundaries_and_clipping() {
        let src = [
            -2.0_f32,
            -1.0,
            -0.5,
            0.0,
            0.5,
            127.0 / 128.0,
            1.0,
            2.5,
            f32::NEG_INFINITY,
            f32::INFINITY,
            f32::NAN,
        ];
        let mut dst = [0u8; 11];
        norm_f32_to_bytes(&src, &mut dst, SampleFormat::U8);
        assert_eq!(dst, [0, 0, 64, 128, 192, 255, 255, 255, 0, 255, 128]);
    }

    #[test]
    fn s16_boundaries_and_clipping() {
        let src = [
            -2.0_f32,
            -1.0,
            -0.5,
            0.0,
            0.5,
            32_767.0 / 32_768.0,
            1.0,
            3.0,
            f32::NAN,
        ];
        let mut dst = [0u8; 18];
        norm_f32_to_bytes(&src, &mut dst, SampleFormat::S16);
        let decoded: Vec<i16> = dst
            .chunks_exact(2)
            .map(|c| i16::from_le_bytes([c[0], c[1]]))
            .collect();
        assert_eq!(
            decoded,
            vec![-32768, -32768, -16384, 0, 16384, 32767, 32767, 32767, 0]
        );
    }

    #[test]
    fn s24_boundaries_and_clipping() {
        let src = [
            -2.0_f32,
            -1.0,
            -0.5,
            0.0,
            0.5,
            8_388_607.0 / 8_388_608.0,
            1.0,
            2.0,
        ];
        let mut dst = [0u8; 24];
        norm_f32_to_bytes(&src, &mut dst, SampleFormat::S24);
        let decoded: Vec<i32> = dst
            .chunks_exact(3)
            .map(|c| {
                let raw = ((c[0] as u32) << 8) | ((c[1] as u32) << 16) | ((c[2] as u32) << 24);
                (raw as i32) >> 8
            })
            .collect();
        assert_eq!(
            decoded,
            vec![
                -8_388_608, -8_388_608, -4_194_304, 0, 4_194_304, 8_388_607, 8_388_607, 8_388_607,
            ]
        );
    }

    #[test]
    fn s32_boundaries_and_clipping() {
        let src = [
            -2.0_f32,
            -1.0,
            -0.5,
            0.0,
            0.5,
            1.0,
            2.0,
            f32::NEG_INFINITY,
            f32::INFINITY,
            f32::NAN,
        ];
        let mut dst = [0u8; 40];
        norm_f32_to_bytes(&src, &mut dst, SampleFormat::S32);
        let decoded: Vec<i32> = dst
            .chunks_exact(4)
            .map(|c| i32::from_le_bytes([c[0], c[1], c[2], c[3]]))
            .collect();
        assert_eq!(
            decoded,
            vec![
                i32::MIN,
                i32::MIN,
                -(1 << 30),
                0,
                1 << 30,
                i32::MAX,
                i32::MAX,
                i32::MIN,
                i32::MAX,
                0,
            ]
        );
    }

    #[test]
    fn f32_passthrough_bytes() {
        let src = [-1.25_f32, 0.0, 0.75, 1.5];
        let mut dst = [0u8; 16];
        norm_f32_to_bytes(&src, &mut dst, SampleFormat::F32);
        let decoded: Vec<f32> = dst
            .chunks_exact(4)
            .map(|c| f32::from_le_bytes([c[0], c[1], c[2], c[3]]))
            .collect();
        assert_eq!(decoded, src);
    }
}
