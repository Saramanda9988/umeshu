use super::*;
use crate::umeshu_media_convert_video;
use PixelFormat as F;

// Two rows of two pixels, each with distinct luma and non-neutral chroma.
// The golden bytes distinguish matrix choice, channel order, green bit depth,
// and the unused high bit of RGB555.
const BGR_601: [u8; 12] = [0, 32, 191, 44, 77, 236, 0, 0, 115, 178, 211, 255];
const BGR_709: [u8; 12] = [0, 45, 205, 41, 91, 250, 0, 0, 129, 175, 225, 255];
const BGR_FULL: [u8; 12] = [14, 43, 182, 53, 82, 221, 0, 0, 117, 168, 197, 255];

fn check_rows(src: F, bytes: &[u8], matrix: ColorMatrix, dst: F, expected: &[u8]) {
    let tight = expected.len() / 2;
    assert!(is_conversion_supported(src, dst));
    assert_eq!(default_stride(dst, 2), Some(tight));
    for stride in [0, 8] {
        let row = if stride == 0 { tight } else { stride };
        assert_eq!(min_buffer_size(dst, 2, 2, stride as u32), Some(2 * row));
        for height in [2, -2] {
            let mut output = [0xa5; 17];
            let desc = UmeshuVideoConvertDesc {
                abi_version: UMESHU_MEDIA_ABI_VERSION,
                src_format: src as u32,
                dst_format: dst as u32,
                width: 2,
                height,
                color_matrix: matrix as u32,
                dst_stride: stride as u32,
                src_y: bytes.as_ptr() as u64,
                dst: output.as_mut_ptr() as u64,
                dst_size: (2 * row) as u32,
                ..Default::default()
            };
            // SAFETY: The source contains the complete 2x2 image, and output covers both rows.
            let rc = unsafe { umeshu_media_convert_video(&desc) };
            assert_eq!(rc, MediaStatus::Ok.as_i32(), "{src:?} -> {dst:?}");
            let mut golden = [0xa5; 17];
            for y in 0..2 {
                let pos = if height > 0 { y * row } else { (1 - y) * row };
                golden[pos..pos + tight].copy_from_slice(&expected[y * tight..(y + 1) * tight]);
            }
            assert_eq!(
                output, golden,
                "{src:?} -> {dst:?}, {matrix:?}, stride {stride}, height {height}"
            );
        }
    }
}

#[test]
fn yuv_to_legacy_rgb_in_all_matrices_and_row_layouts() {
    for (matrix, bgr, words565, words555) in [
        (
            ColorMatrix::Bt601Limited,
            BGR_601,
            [0xb900, 0xea65, 0x7000, 0xfe96],
            [0x5c80, 0x7525, 0x3800, 0x7f56],
        ),
        (
            ColorMatrix::Bt709Limited,
            BGR_709,
            [0xc960, 0xfac5, 0x8000, 0xff15],
            [0x64a0, 0x7d65, 0x4000, 0x7f95],
        ),
        (
            ColorMatrix::Bt601Full,
            BGR_FULL,
            [0xb141, 0xda86, 0x7000, 0xfe35],
            [0x58a1, 0x6d46, 0x3800, 0x7f15],
        ),
    ] {
        for (src, bytes) in [
            (F::Nv12, &[81, 120, 16, 235, 90, 200][..]),
            (F::I420, &[81, 120, 16, 235, 90, 200]),
            (F::Yv12, &[81, 120, 16, 235, 200, 90]),
            (F::Yuy2, &[81, 90, 120, 200, 16, 90, 235, 200]),
            (F::Uyvy, &[90, 81, 200, 120, 90, 16, 200, 235]),
        ] {
            check_rows(src, bytes, matrix, F::Bgr24, &bgr);
            check_rows(
                src,
                bytes,
                matrix,
                F::Rgb565,
                &words565.map(u16::to_le_bytes).concat(),
            );
            check_rows(
                src,
                bytes,
                matrix,
                F::Rgb555,
                &words555.map(u16::to_le_bytes).concat(),
            );
        }
    }
}

#[test]
fn rgb32_to_legacy_rgb_ignores_alpha_and_preserves_padding() {
    for src in [F::Rgba, F::Bgra, F::Bgrx] {
        let mut bytes = Vec::new();
        for pixel in BGR_601.chunks_exact(3) {
            let (b, g, r) = (pixel[0], pixel[1], pixel[2]);
            bytes.extend(if src == F::Rgba {
                [r, g, b, 42]
            } else {
                [b, g, r, 42]
            });
        }
        for (dst, expected) in [
            (F::Bgr24, &BGR_601[..]),
            (F::Rgb565, &[0x00, 0xb9, 0x65, 0xea, 0x00, 0x70, 0x96, 0xfe]),
            (F::Rgb555, &[0x80, 0x5c, 0x25, 0x75, 0x00, 0x38, 0x56, 0x7f]),
        ] {
            check_rows(src, &bytes, ColorMatrix::Bt601Limited, dst, expected);
        }
    }
}

#[test]
fn rejects_short_legacy_rgb_stride_and_capacity() {
    let source = [0u8; 8];
    for (dst, tight) in [(F::Bgr24, 6), (F::Rgb565, 4), (F::Rgb555, 4)] {
        let mut output = [0xa5u8; 8];
        assert_eq!(min_buffer_size(dst, 2, 1, tight - 1), None);
        for (stride, cap, status) in [
            (tight - 1, 8, MediaStatus::ErrInvalid),
            (0, tight - 1, MediaStatus::ErrBufferTooSmall),
            (8, 7, MediaStatus::ErrBufferTooSmall),
        ] {
            let desc = UmeshuVideoConvertDesc {
                abi_version: UMESHU_MEDIA_ABI_VERSION,
                src_format: F::Bgra as u32,
                dst_format: dst as u32,
                width: 2,
                height: 1,
                src_y: source.as_ptr() as u64,
                dst: output.as_mut_ptr() as u64,
                dst_stride: stride,
                dst_size: cap,
                ..Default::default()
            };
            // SAFETY: Live buffers cover their declared capacities; validation rejects the layout.
            let rc = unsafe { umeshu_media_convert_video(&desc) };
            assert_eq!(rc, status.as_i32());
            assert_eq!(output, [0xa5; 8]);
        }
    }
}
