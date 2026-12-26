//! Zero-allocation integer fixed-point video pixel format converter.
//!
//! Supports NV12, I420, YV12, YUY2, UYVY, BGRA, BGRX, and RGBA conversions
//! to packed RGB (including BGR24, RGB565, and RGB555)
//! with ITU-R BT.601 limited, BT.709 limited, and BT.601 full-range matrices,
//! custom row strides, and Windows bottom-up DIB orientation (`height < 0`).

use core::mem::MaybeUninit;

use crate::abi::{
    ColorMatrix, MediaStatus, PixelFormat, UMESHU_MEDIA_ABI_VERSION, UmeshuVideoConvertDesc,
};

#[inline]
const fn clamp_u8(v: i32) -> u8 {
    if v < 0 {
        0
    } else if v > 255 {
        255
    } else {
        v as u8
    }
}

/// Convert a single `(y, u, v)` triple to `(r, g, b)` using 10-bit fixed-point math.
#[inline]
fn yuv_to_rgb(y: u8, u: u8, v: u8, matrix: ColorMatrix) -> (u8, u8, u8) {
    let d = i32::from(u) - 128;
    let e = i32::from(v) - 128;
    match matrix {
        ColorMatrix::Bt601Limited => {
            // R = 1.16438*(Y-16) + 1.59603*(V-128)
            // G = 1.16438*(Y-16) - 0.39176*(U-128) - 0.81297*(V-128)
            // B = 1.16438*(Y-16) + 2.01723*(U-128)
            let c = (i32::from(y) - 16).max(0) * 1192;
            let r = (c + 1634 * e + 512) >> 10;
            let g = (c - 401 * d - 832 * e + 512) >> 10;
            let b = (c + 2066 * d + 512) >> 10;
            (clamp_u8(r), clamp_u8(g), clamp_u8(b))
        }
        ColorMatrix::Bt709Limited => {
            // R = 1.16438*(Y-16) + 1.79274*(V-128)
            // G = 1.16438*(Y-16) - 0.21325*(U-128) - 0.53291*(V-128)
            // B = 1.16438*(Y-16) + 2.11240*(U-128)
            let c = (i32::from(y) - 16).max(0) * 1192;
            let r = (c + 1836 * e + 512) >> 10;
            let g = (c - 218 * d - 546 * e + 512) >> 10;
            let b = (c + 2163 * d + 512) >> 10;
            (clamp_u8(r), clamp_u8(g), clamp_u8(b))
        }
        ColorMatrix::Bt601Full => {
            // R = Y + 1.402*(V-128)
            // G = Y - 0.34414*(U-128) - 0.71414*(V-128)
            // B = Y + 1.772*(U-128)
            let c = i32::from(y) * 1024;
            let r = (c + 1436 * e + 512) >> 10;
            let g = (c - 352 * d - 731 * e + 512) >> 10;
            let b = (c + 1815 * d + 512) >> 10;
            (clamp_u8(r), clamp_u8(g), clamp_u8(b))
        }
    }
}

const fn rgb_bytes_per_pixel(format: PixelFormat) -> Option<usize> {
    match format {
        PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba => Some(4),
        PixelFormat::Bgr24 => Some(3),
        PixelFormat::Rgb565 | PixelFormat::Rgb555 => Some(2),
        _ => None,
    }
}

#[inline]
fn write_rgb(dst: &mut [MaybeUninit<u8>], format: PixelFormat, r: u8, g: u8, b: u8, a: u8) {
    match format {
        PixelFormat::Bgra => dst.write_copy_of_slice(&[b, g, r, a]),
        PixelFormat::Bgrx => dst.write_copy_of_slice(&[b, g, r, 0xff]),
        PixelFormat::Rgba => dst.write_copy_of_slice(&[r, g, b, a]),
        PixelFormat::Bgr24 => dst.write_copy_of_slice(&[b, g, r]),
        PixelFormat::Rgb565 | PixelFormat::Rgb555 => {
            let red = u16::from(r >> 3);
            let blue = u16::from(b >> 3);
            let word = if format == PixelFormat::Rgb565 {
                (red << 11) | (u16::from(g >> 2) << 5) | blue
            } else {
                (red << 10) | (u16::from(g >> 3) << 5) | blue
            };
            dst.write_copy_of_slice(&word.to_le_bytes())
        }
        _ => unreachable!("destination was validated as packed RGB"),
    };
}

#[cfg(target_arch = "aarch64")]
#[inline]
unsafe fn convert_yuv420_row_to_rgba32_neon(
    y_row: &[u8],
    u_ptr: *const u8,
    v_ptr: *const u8,
    nv12: bool,
    dst_row: &mut [MaybeUninit<u8>],
    dst_fmt: PixelFormat,
    matrix: ColorMatrix,
) -> usize {
    use core::arch::aarch64::{
        int32x4_t, uint8x8_t, uint8x8x4_t, vaddq_s32, vcombine_s16, vdup_n_u32, vdup_n_u8,
        vdupq_n_s16, vdupq_n_s32, vget_high_s16, vget_low_s16, vld1_u8, vmlal_s16, vmovl_u8,
        vmull_s16, vqmovun_s16, vqshrn_n_s32, vqsub_u8, vreinterpret_u8_u32, vreinterpretq_s16_u16,
        vset_lane_u32, vst4_u8, vsubq_s16, vuzp1_u8, vuzp2_u8, vzip1_u8,
    };

    let (y_bias, c_y, c_rv, c_gu, c_gv, c_bu): (u8, i16, i16, i16, i16, i16) = match matrix {
        ColorMatrix::Bt601Limited => (16, 1192, 1634, -401, -832, 2066),
        ColorMatrix::Bt709Limited => (16, 1192, 1836, -218, -546, 2163),
        ColorMatrix::Bt601Full => (0, 1024, 1436, -352, -731, 1815),
    };

    let width = y_row.len();
    let mut x = 0usize;
    let dst_base = dst_row.as_mut_ptr().cast::<u8>();

    // SAFETY: Every pointer load/store stays strictly within `x + 8 <= width` (and `(x / 2) + 4`
    // chroma samples for 4:2:0) and `dst_row` has length `width * 4`.
    unsafe {
        let v_y_bias = vdup_n_u8(y_bias);
        let v_128 = vdupq_n_s16(128);
        let v_512 = vdupq_n_s32(512);
        let v_cy = vget_low_s16(vdupq_n_s16(c_y));
        let v_rv = vget_low_s16(vdupq_n_s16(c_rv));
        let v_gu = vget_low_s16(vdupq_n_s16(c_gu));
        let v_gv = vget_low_s16(vdupq_n_s16(c_gv));
        let v_bu = vget_low_s16(vdupq_n_s16(c_bu));
        let v_alpha = vdup_n_u8(0xff);
        let v_zero32 = vdup_n_u32(0);
        let is_rgba = dst_fmt == PixelFormat::Rgba;

        #[inline(always)]
        unsafe fn shift_pack_u8(lo: int32x4_t, hi: int32x4_t) -> uint8x8_t {
            // `vqshrn_n_s32::<10>` computes arithmetic right shift by 10 with signed 16-bit
            // saturation; `vqmovun_s16` saturates to [0, 255] identically to `clamp_u8(v >> 10)`.
            // SAFETY: Pure NEON register arithmetic.
            unsafe { vqmovun_s16(vcombine_s16(vqshrn_n_s32::<10>(lo), vqshrn_n_s32::<10>(hi))) }
        }

        while x + 8 <= width {
            let y8 = vld1_u8(y_row.as_ptr().add(x));
            let y_sub = if y_bias != 0 { vqsub_u8(y8, v_y_bias) } else { y8 };
            let y16 = vreinterpretq_s16_u16(vmovl_u8(y_sub));

            let (u4, v4) = if nv12 {
                let uv8 = vld1_u8(u_ptr.add(x));
                (vuzp1_u8(uv8, uv8), vuzp2_u8(uv8, uv8))
            } else {
                let cx = x / 2;
                let u_word = core::ptr::read_unaligned(u_ptr.add(cx).cast::<u32>());
                let v_word = core::ptr::read_unaligned(v_ptr.add(cx).cast::<u32>());
                (
                    vreinterpret_u8_u32(vset_lane_u32::<0>(u_word, v_zero32)),
                    vreinterpret_u8_u32(vset_lane_u32::<0>(v_word, v_zero32)),
                )
            };

            let u8_dup = vzip1_u8(u4, u4);
            let v8_dup = vzip1_u8(v4, v4);
            let d16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(u8_dup)), v_128);
            let e16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(v8_dup)), v_128);

            let y_lo = vget_low_s16(y16);
            let y_hi = vget_high_s16(y16);
            let d_lo = vget_low_s16(d16);
            let d_hi = vget_high_s16(d16);
            let e_lo = vget_low_s16(e16);
            let e_hi = vget_high_s16(e16);

            let c_lo = vaddq_s32(vmull_s16(y_lo, v_cy), v_512);
            let c_hi = vaddq_s32(vmull_s16(y_hi, v_cy), v_512);

            let r_lo = vmlal_s16(c_lo, e_lo, v_rv);
            let r_hi = vmlal_s16(c_hi, e_hi, v_rv);

            let g_lo = vmlal_s16(vmlal_s16(c_lo, d_lo, v_gu), e_lo, v_gv);
            let g_hi = vmlal_s16(vmlal_s16(c_hi, d_hi, v_gu), e_hi, v_gv);

            let b_lo = vmlal_s16(c_lo, d_lo, v_bu);
            let b_hi = vmlal_s16(c_hi, d_hi, v_bu);

            let r8 = shift_pack_u8(r_lo, r_hi);
            let g8 = shift_pack_u8(g_lo, g_hi);
            let b8 = shift_pack_u8(b_lo, b_hi);

            let out = if is_rgba {
                uint8x8x4_t(r8, g8, b8, v_alpha)
            } else {
                uint8x8x4_t(b8, g8, r8, v_alpha)
            };
            vst4_u8(dst_base.add(x * 4), out);
            x += 8;
        }
    }

    x
}

/// Tight row stride in bytes, measured on the Y plane for planar formats.
#[must_use]
pub fn default_stride(format: PixelFormat, width: u32) -> Option<usize> {
    if width == 0 {
        return None;
    }
    let bytes = match format {
        PixelFormat::Nv12 | PixelFormat::I420 | PixelFormat::Yv12 => 1,
        PixelFormat::Yuy2 | PixelFormat::Uyvy => 2,
        _ => rgb_bytes_per_pixel(format)?,
    };
    (width as usize).checked_mul(bytes)
}

// Return both the first-plane stride and the complete allocation size.
fn frame_layout(
    format: PixelFormat,
    width: u32,
    height: u32,
    dst_stride: u32,
) -> Option<(usize, usize)> {
    let tight = default_stride(format, width)?;
    let row = if dst_stride == 0 {
        tight
    } else {
        dst_stride as usize
    };
    if height == 0 || row < tight {
        return None;
    }
    let h = height as usize;
    let y_bytes = row.checked_mul(h)?;
    let uv_h = h.div_ceil(2);
    let uv_bytes = match format {
        PixelFormat::Nv12 => {
            let uv_row = row.max((width as usize).div_ceil(2).checked_mul(2)?);
            uv_row.checked_mul(uv_h)?
        }
        PixelFormat::I420 | PixelFormat::Yv12 => {
            row.div_ceil(2).checked_mul(uv_h)?.checked_mul(2)?
        }
        _ => 0,
    };
    Some((row, y_bytes.checked_add(uv_bytes)?))
}

/// Compute the minimum buffer capacity for a whole frame, including row padding.
#[must_use]
pub fn min_buffer_size(
    format: PixelFormat,
    width: u32,
    height: u32,
    dst_stride: u32,
) -> Option<usize> {
    frame_layout(format, width, height, dst_stride).map(|(_, bytes)| bytes)
}

/// Required destination size for the frame and stride.
pub use min_buffer_size as required_frame_bytes;

/// Check whether `(src_format, dst_format)` conversion is supported.
#[must_use]
pub const fn is_conversion_supported(src: PixelFormat, dst: PixelFormat) -> bool {
    (rgb_bytes_per_pixel(dst).is_some()
        && matches!(
            src,
            PixelFormat::Nv12
                | PixelFormat::I420
                | PixelFormat::Yv12
                | PixelFormat::Yuy2
                | PixelFormat::Uyvy
                | PixelFormat::Bgra
                | PixelFormat::Bgrx
                | PixelFormat::Rgba
        ))
        || matches!(
            (src, dst),
            (
                PixelFormat::Nv12 | PixelFormat::I420,
                PixelFormat::Nv12 | PixelFormat::I420
            )
        )
}

/// Execute video pixel conversion described by [`UmeshuVideoConvertDesc`].
///
/// # Safety
/// The caller must ensure `desc.src_y`, optional `desc.src_u` / `desc.src_v`, and `desc.dst`
/// point to valid readable/writable buffers large enough for the declared format, dimensions,
/// and strides. The writable destination must be disjoint from the source.
pub unsafe fn convert_video_raw(desc: &UmeshuVideoConvertDesc) -> MediaStatus {
    if desc.abi_version != UMESHU_MEDIA_ABI_VERSION {
        return MediaStatus::ErrInvalid;
    }
    let Some(src_fmt) = PixelFormat::from_u32(desc.src_format) else {
        return MediaStatus::ErrUnsupported;
    };
    let Some(dst_fmt) = PixelFormat::from_u32(desc.dst_format) else {
        return MediaStatus::ErrUnsupported;
    };
    let Some(matrix) = ColorMatrix::from_u32(desc.color_matrix) else {
        return MediaStatus::ErrInvalid;
    };
    if !is_conversion_supported(src_fmt, dst_fmt) {
        return MediaStatus::ErrUnsupported;
    }
    if desc.width == 0 || desc.height == 0 || desc.height == i32::MIN {
        return MediaStatus::ErrInvalid;
    }
    if desc.src_y == 0 || desc.dst == 0 {
        return MediaStatus::ErrInvalid;
    }

    let bottom_up = desc.height < 0;
    let width = desc.width as usize;
    let height = desc.height.unsigned_abs() as usize;
    let Some((dst_stride, req_dst)) =
        frame_layout(dst_fmt, desc.width, height as u32, desc.dst_stride)
    else {
        return MediaStatus::ErrInvalid;
    };
    if (desc.dst_size as usize) < req_dst {
        return MediaStatus::ErrBufferTooSmall;
    }

    if req_dst > isize::MAX as usize {
        return MediaStatus::ErrInvalid;
    }
    // SAFETY: Caller guarantees disjoint writable storage; output and padding may be uninitialized.
    let dst = unsafe { core::slice::from_raw_parts_mut(desc.dst as *mut MaybeUninit<u8>, req_dst) };

    match (src_fmt, rgb_bytes_per_pixel(dst_fmt)) {
        (PixelFormat::Nv12, Some(bpp)) => {
            let y_stride = if desc.src_stride_y == 0 {
                width
            } else {
                desc.src_stride_y as usize
            };
            let uv_w_bytes = width.div_ceil(2) * 2;
            let uv_stride = if desc.src_stride_uv == 0 {
                y_stride.max(uv_w_bytes)
            } else {
                desc.src_stride_uv as usize
            };
            if y_stride < width || uv_stride < uv_w_bytes {
                return MediaStatus::ErrInvalid;
            }
            let uv_h = height.div_ceil(2);
            let y_ptr = desc.src_y as *const u8;
            let uv_ptr = if desc.src_u != 0 {
                desc.src_u as *const u8
            } else {
                // SAFETY: Contiguous NV12 layout places UV immediately after `y_stride * height`.
                unsafe { y_ptr.add(y_stride * height) }
            };
            // SAFETY: Caller guarantees Y and UV planes cover declared strides and heights.
            let y_plane = unsafe { core::slice::from_raw_parts(y_ptr, y_stride * height) };
            // SAFETY: Caller guarantees UV plane covers `uv_stride * uv_h`.
            let uv_plane = unsafe { core::slice::from_raw_parts(uv_ptr, uv_stride * uv_h) };

            for row in 0..height {
                let dst_row_idx = if bottom_up { height - 1 - row } else { row };
                let y_row = &y_plane[row * y_stride..row * y_stride + width];
                let uv_row = &uv_plane[(row / 2) * uv_stride..(row / 2) * uv_stride + uv_w_bytes];
                let dst_row =
                    &mut dst[dst_row_idx * dst_stride..dst_row_idx * dst_stride + width * bpp];
                #[allow(unused_mut)]
                let mut start_x = 0usize;
                #[cfg(target_arch = "aarch64")]
                if matches!(dst_fmt, PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba) {
                    // SAFETY: `y_row`, `uv_row`, and `dst_row` cover `width` pixels with 4 bpp.
                    start_x = unsafe {
                        convert_yuv420_row_to_rgba32_neon(
                            y_row,
                            uv_row.as_ptr(),
                            core::ptr::null(),
                            true,
                            dst_row,
                            dst_fmt,
                            matrix,
                        )
                    };
                }
                for x in start_x..width {
                    let uv_idx = (x / 2) * 2;
                    let (r, g, b) =
                        yuv_to_rgb(y_row[x], uv_row[uv_idx], uv_row[uv_idx + 1], matrix);
                    write_rgb(&mut dst_row[x * bpp..(x + 1) * bpp], dst_fmt, r, g, b, 0xff);
                }
            }
            MediaStatus::Ok
        }
        (PixelFormat::I420 | PixelFormat::Yv12, Some(bpp)) => {
            let y_stride = if desc.src_stride_y == 0 {
                width
            } else {
                desc.src_stride_y as usize
            };
            let uv_w = width.div_ceil(2);
            let uv_h = height.div_ceil(2);
            let uv_stride = if desc.src_stride_uv == 0 {
                y_stride.div_ceil(2).max(uv_w)
            } else {
                desc.src_stride_uv as usize
            };
            if y_stride < width || uv_stride < uv_w {
                return MediaStatus::ErrInvalid;
            }
            let y_ptr = desc.src_y as *const u8;
            let p1_ptr = if desc.src_u != 0 {
                desc.src_u as *const u8
            } else {
                // SAFETY: Contiguous planar 4:2:0 places second plane right after Y.
                unsafe { y_ptr.add(y_stride * height) }
            };
            let p2_ptr = if desc.src_v != 0 {
                desc.src_v as *const u8
            } else {
                // SAFETY: Contiguous planar 4:2:0 places third plane right after second plane.
                unsafe { p1_ptr.add(uv_stride * uv_h) }
            };
            let (u_ptr, v_ptr) = if src_fmt == PixelFormat::I420 {
                (p1_ptr, p2_ptr)
            } else {
                // YV12 stores V then U in contiguous memory; explicit src_u/src_v still carry U/V if both given.
                if desc.src_u != 0 && desc.src_v != 0 {
                    (desc.src_u as *const u8, desc.src_v as *const u8)
                } else {
                    (p2_ptr, p1_ptr)
                }
            };
            // SAFETY: Caller guarantees planar Y, U, V buffers cover declared strides and heights.
            let y_plane = unsafe { core::slice::from_raw_parts(y_ptr, y_stride * height) };
            // SAFETY: Caller guarantees U plane covers `uv_stride * uv_h`.
            let u_plane = unsafe { core::slice::from_raw_parts(u_ptr, uv_stride * uv_h) };
            // SAFETY: Caller guarantees V plane covers `uv_stride * uv_h`.
            let v_plane = unsafe { core::slice::from_raw_parts(v_ptr, uv_stride * uv_h) };

            for row in 0..height {
                let dst_row_idx = if bottom_up { height - 1 - row } else { row };
                let y_row = &y_plane[row * y_stride..row * y_stride + width];
                let u_row = &u_plane[(row / 2) * uv_stride..(row / 2) * uv_stride + uv_w];
                let v_row = &v_plane[(row / 2) * uv_stride..(row / 2) * uv_stride + uv_w];
                let dst_row =
                    &mut dst[dst_row_idx * dst_stride..dst_row_idx * dst_stride + width * bpp];
                #[allow(unused_mut)]
                let mut start_x = 0usize;
                #[cfg(target_arch = "aarch64")]
                if matches!(dst_fmt, PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba) {
                    // SAFETY: `y_row`, `u_row`, `v_row`, and `dst_row` cover `width` pixels with 4 bpp.
                    start_x = unsafe {
                        convert_yuv420_row_to_rgba32_neon(
                            y_row,
                            u_row.as_ptr(),
                            v_row.as_ptr(),
                            false,
                            dst_row,
                            dst_fmt,
                            matrix,
                        )
                    };
                }
                for x in start_x..width {
                    let cx = x / 2;
                    let (r, g, b) = yuv_to_rgb(y_row[x], u_row[cx], v_row[cx], matrix);
                    write_rgb(&mut dst_row[x * bpp..(x + 1) * bpp], dst_fmt, r, g, b, 0xff);
                }
            }
            MediaStatus::Ok
        }
        (PixelFormat::Yuy2 | PixelFormat::Uyvy, Some(bpp)) => {
            if !width.is_multiple_of(2) {
                return MediaStatus::ErrInvalid;
            }
            let src_stride = if desc.src_stride_y == 0 {
                width * 2
            } else {
                desc.src_stride_y as usize
            };
            if src_stride < width * 2 {
                return MediaStatus::ErrInvalid;
            }
            // SAFETY: Caller guarantees packed 4:2:2 source covers `src_stride * height`.
            let src = unsafe {
                core::slice::from_raw_parts(desc.src_y as *const u8, src_stride * height)
            };
            for row in 0..height {
                let dst_row_idx = if bottom_up { height - 1 - row } else { row };
                let srow = &src[row * src_stride..row * src_stride + width * 2];
                let drow =
                    &mut dst[dst_row_idx * dst_stride..dst_row_idx * dst_stride + width * bpp];
                for pair in 0..(width / 2) {
                    let s = pair * 4;
                    let (y0, u, y1, v) = if src_fmt == PixelFormat::Yuy2 {
                        (srow[s], srow[s + 1], srow[s + 2], srow[s + 3])
                    } else {
                        (srow[s + 1], srow[s], srow[s + 3], srow[s + 2])
                    };
                    let (r0, g0, b0) = yuv_to_rgb(y0, u, v, matrix);
                    let (r1, g1, b1) = yuv_to_rgb(y1, u, v, matrix);
                    let d0 = pair * 2 * bpp;
                    write_rgb(&mut drow[d0..d0 + bpp], dst_fmt, r0, g0, b0, 0xff);
                    write_rgb(&mut drow[d0 + bpp..d0 + 2 * bpp], dst_fmt, r1, g1, b1, 0xff);
                }
            }
            MediaStatus::Ok
        }
        (PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba, Some(bpp)) => {
            let src_stride = if desc.src_stride_y == 0 {
                width * 4
            } else {
                desc.src_stride_y as usize
            };
            if src_stride < width * 4 {
                return MediaStatus::ErrInvalid;
            }
            // SAFETY: Caller guarantees RGBA/BGRA source covers `src_stride * height`.
            let src = unsafe {
                core::slice::from_raw_parts(desc.src_y as *const u8, src_stride * height)
            };
            for row in 0..height {
                let dst_row_idx = if bottom_up { height - 1 - row } else { row };
                let srow = &src[row * src_stride..row * src_stride + width * 4];
                let drow =
                    &mut dst[dst_row_idx * dst_stride..dst_row_idx * dst_stride + width * bpp];
                if src_fmt == dst_fmt && dst_fmt != PixelFormat::Bgrx {
                    drow.write_copy_of_slice(srow);
                } else {
                    for x in 0..width {
                        let p = x * 4;
                        let (r, g, b, a) = match src_fmt {
                            PixelFormat::Bgra => (srow[p + 2], srow[p + 1], srow[p], srow[p + 3]),
                            PixelFormat::Bgrx => (srow[p + 2], srow[p + 1], srow[p], 0xff),
                            PixelFormat::Rgba => (srow[p], srow[p + 1], srow[p + 2], srow[p + 3]),
                            _ => unreachable!(),
                        };
                        write_rgb(&mut drow[x * bpp..(x + 1) * bpp], dst_fmt, r, g, b, a);
                    }
                }
            }
            MediaStatus::Ok
        }
        (PixelFormat::Nv12, None) => {
            let y_stride = if desc.src_stride_y == 0 {
                width
            } else {
                desc.src_stride_y as usize
            };
            let uv_w = width.div_ceil(2);
            let uv_h = height.div_ceil(2);
            let uv_stride = if desc.src_stride_uv == 0 {
                y_stride.max(uv_w * 2)
            } else {
                desc.src_stride_uv as usize
            };
            if y_stride < width || uv_stride < uv_w * 2 {
                return MediaStatus::ErrInvalid;
            }
            let y_ptr = desc.src_y as *const u8;
            let uv_ptr = if desc.src_u != 0 {
                desc.src_u as *const u8
            } else {
                // SAFETY: Contiguous NV12 UV follows Y plane.
                unsafe { y_ptr.add(y_stride * height) }
            };
            // SAFETY: Caller guarantees Y and UV planes cover declared dimensions.
            let y_plane = unsafe { core::slice::from_raw_parts(y_ptr, y_stride * height) };
            // SAFETY: Caller guarantees UV plane covers `uv_stride * uv_h`.
            let uv_plane = unsafe { core::slice::from_raw_parts(uv_ptr, uv_stride * uv_h) };

            for row in 0..height {
                let dst_row_idx = if bottom_up { height - 1 - row } else { row };
                dst[dst_row_idx * dst_stride..dst_row_idx * dst_stride + width]
                    .write_copy_of_slice(&y_plane[row * y_stride..row * y_stride + width]);
            }
            let y_dst_bytes = dst_stride * height;
            if dst_fmt == PixelFormat::Nv12 {
                let dst_uv_stride = dst_stride.max(uv_w * 2);
                for row in 0..uv_h {
                    let dst_row_idx = if bottom_up { uv_h - 1 - row } else { row };
                    let s = &uv_plane[row * uv_stride..row * uv_stride + uv_w * 2];
                    let d = &mut dst[y_dst_bytes + dst_row_idx * dst_uv_stride
                        ..y_dst_bytes + dst_row_idx * dst_uv_stride + uv_w * 2];
                    d.write_copy_of_slice(s);
                }
            } else {
                let dst_uv_stride = dst_stride.div_ceil(2);
                let u_off = y_dst_bytes;
                let v_off = y_dst_bytes + dst_uv_stride * uv_h;
                for row in 0..uv_h {
                    let dst_row_idx = if bottom_up { uv_h - 1 - row } else { row };
                    let s = &uv_plane[row * uv_stride..row * uv_stride + uv_w * 2];
                    let u_base = u_off + dst_row_idx * dst_uv_stride;
                    let v_base = v_off + dst_row_idx * dst_uv_stride;
                    for x in 0..uv_w {
                        dst[u_base + x].write(s[x * 2]);
                        dst[v_base + x].write(s[x * 2 + 1]);
                    }
                }
            }
            MediaStatus::Ok
        }
        (PixelFormat::I420, None) => {
            let y_stride = if desc.src_stride_y == 0 {
                width
            } else {
                desc.src_stride_y as usize
            };
            let uv_w = width.div_ceil(2);
            let uv_h = height.div_ceil(2);
            let uv_stride = if desc.src_stride_uv == 0 {
                y_stride.div_ceil(2).max(uv_w)
            } else {
                desc.src_stride_uv as usize
            };
            if y_stride < width || uv_stride < uv_w {
                return MediaStatus::ErrInvalid;
            }
            let y_ptr = desc.src_y as *const u8;
            let u_ptr = if desc.src_u != 0 {
                desc.src_u as *const u8
            } else {
                // SAFETY: Contiguous I420 U follows Y plane.
                unsafe { y_ptr.add(y_stride * height) }
            };
            let v_ptr = if desc.src_v != 0 {
                desc.src_v as *const u8
            } else {
                // SAFETY: Contiguous I420 V follows U plane.
                unsafe { u_ptr.add(uv_stride * uv_h) }
            };
            // SAFETY: Caller guarantees planar Y, U, V buffers cover declared dimensions.
            let y_plane = unsafe { core::slice::from_raw_parts(y_ptr, y_stride * height) };
            // SAFETY: Caller guarantees U plane covers `uv_stride * uv_h`.
            let u_plane = unsafe { core::slice::from_raw_parts(u_ptr, uv_stride * uv_h) };
            // SAFETY: Caller guarantees V plane covers `uv_stride * uv_h`.
            let v_plane = unsafe { core::slice::from_raw_parts(v_ptr, uv_stride * uv_h) };

            for row in 0..height {
                let dst_row_idx = if bottom_up { height - 1 - row } else { row };
                dst[dst_row_idx * dst_stride..dst_row_idx * dst_stride + width]
                    .write_copy_of_slice(&y_plane[row * y_stride..row * y_stride + width]);
            }
            let y_dst_bytes = dst_stride * height;
            if dst_fmt == PixelFormat::I420 {
                let dst_uv_stride = dst_stride.div_ceil(2);
                let u_off = y_dst_bytes;
                let v_off = y_dst_bytes + dst_uv_stride * uv_h;
                for row in 0..uv_h {
                    let dst_row_idx = if bottom_up { uv_h - 1 - row } else { row };
                    dst[u_off + dst_row_idx * dst_uv_stride
                        ..u_off + dst_row_idx * dst_uv_stride + uv_w]
                        .write_copy_of_slice(&u_plane[row * uv_stride..row * uv_stride + uv_w]);
                    dst[v_off + dst_row_idx * dst_uv_stride
                        ..v_off + dst_row_idx * dst_uv_stride + uv_w]
                        .write_copy_of_slice(&v_plane[row * uv_stride..row * uv_stride + uv_w]);
                }
            } else {
                let dst_uv_stride = dst_stride.max(uv_w * 2);
                for row in 0..uv_h {
                    let dst_row_idx = if bottom_up { uv_h - 1 - row } else { row };
                    let u_row = &u_plane[row * uv_stride..row * uv_stride + uv_w];
                    let v_row = &v_plane[row * uv_stride..row * uv_stride + uv_w];
                    let d_base = y_dst_bytes + dst_row_idx * dst_uv_stride;
                    for x in 0..uv_w {
                        dst[d_base + x * 2].write(u_row[x]);
                        dst[d_base + x * 2 + 1].write(v_row[x]);
                    }
                }
            }
            MediaStatus::Ok
        }
        _ => MediaStatus::ErrUnsupported,
    }
}

#[cfg(test)]
mod tests;
