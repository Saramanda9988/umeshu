//! Zero-allocation integer fixed-point video pixel format converter.
//!
//! Supports NV12, I420, YV12, YUY2, UYVY, BGRA, BGRX, and RGBA conversions
//! with ITU-R BT.601 limited, BT.709 limited, and BT.601 full-range matrices,
//! custom row strides, and Windows bottom-up DIB orientation (`height < 0`).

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

#[inline]
fn write_rgb32(dst: &mut [u8], format: PixelFormat, r: u8, g: u8, b: u8, a: u8) {
    match format {
        PixelFormat::Bgra => {
            dst[0] = b;
            dst[1] = g;
            dst[2] = r;
            dst[3] = a;
        }
        PixelFormat::Bgrx => {
            dst[0] = b;
            dst[1] = g;
            dst[2] = r;
            dst[3] = 0xff;
        }
        PixelFormat::Rgba => {
            dst[0] = r;
            dst[1] = g;
            dst[2] = b;
            dst[3] = a;
        }
        _ => {}
    }
}

/// Compute the required tight destination buffer size in bytes for `format`, `width`, `height`, and optional `dst_stride`.
#[must_use]
pub fn required_frame_bytes(
    format: PixelFormat,
    width: u32,
    height: u32,
    dst_stride: u32,
) -> Option<usize> {
    if width == 0 || height == 0 {
        return None;
    }
    let w = usize::try_from(width).ok()?;
    let h = usize::try_from(height).ok()?;
    let stride = usize::try_from(dst_stride).ok()?;
    match format {
        PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba => {
            let min_stride = w.checked_mul(4)?;
            let row = if stride == 0 { min_stride } else { stride };
            if row < min_stride {
                return None;
            }
            row.checked_mul(h)
        }
        PixelFormat::Yuy2 | PixelFormat::Uyvy => {
            let min_stride = w.checked_mul(2)?;
            let row = if stride == 0 { min_stride } else { stride };
            if row < min_stride {
                return None;
            }
            row.checked_mul(h)
        }
        PixelFormat::Nv12 | PixelFormat::I420 | PixelFormat::Yv12 => {
            let row = if stride == 0 { w } else { stride };
            if row < w {
                return None;
            }
            let y_bytes = row.checked_mul(h)?;
            let uv_h = h.div_ceil(2);
            let uv_row = if matches!(format, PixelFormat::Nv12) {
                row.max(w.div_ceil(2).checked_mul(2)?)
            } else {
                row.div_ceil(2)
            };
            let uv_bytes = if matches!(format, PixelFormat::Nv12) {
                uv_row.checked_mul(uv_h)?
            } else {
                uv_row.checked_mul(uv_h)?.checked_mul(2)?
            };
            y_bytes.checked_add(uv_bytes)
        }
        PixelFormat::Unknown => None,
    }
}

/// Check whether `(src_format, dst_format)` conversion is supported.
#[must_use]
pub const fn is_conversion_supported(src: PixelFormat, dst: PixelFormat) -> bool {
    matches!(
        (src, dst),
        (
            PixelFormat::Nv12
                | PixelFormat::I420
                | PixelFormat::Yv12
                | PixelFormat::Yuy2
                | PixelFormat::Uyvy
                | PixelFormat::Bgra
                | PixelFormat::Bgrx
                | PixelFormat::Rgba,
            PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba,
        ) | (PixelFormat::Nv12, PixelFormat::Nv12 | PixelFormat::I420)
            | (PixelFormat::I420, PixelFormat::I420 | PixelFormat::Nv12)
    )
}

/// Execute video pixel conversion described by [`UmeshuVideoConvertDesc`].
///
/// # Safety
/// The caller must ensure `desc.src_y`, optional `desc.src_u` / `desc.src_v`, and `desc.dst`
/// point to valid readable/writable buffers large enough for the declared format, dimensions,
/// and strides.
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
    let Some(req_dst) = required_frame_bytes(dst_fmt, desc.width, height as u32, desc.dst_stride)
    else {
        return MediaStatus::ErrInvalid;
    };
    if (desc.dst_size as usize) < req_dst {
        return MediaStatus::ErrBufferTooSmall;
    }

    // SAFETY: Caller guarantees `desc.dst` is writable for `desc.dst_size >= req_dst` bytes.
    let dst = unsafe { core::slice::from_raw_parts_mut(desc.dst as *mut u8, req_dst) };

    match (src_fmt, dst_fmt) {
        (PixelFormat::Nv12, PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba) => {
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
            let dst_stride = if desc.dst_stride == 0 {
                width * 4
            } else {
                desc.dst_stride as usize
            };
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
                let dst_row = &mut dst[dst_row_idx * dst_stride..dst_row_idx * dst_stride + width * 4];
                for x in 0..width {
                    let uv_idx = (x / 2) * 2;
                    let (r, g, b) = yuv_to_rgb(y_row[x], uv_row[uv_idx], uv_row[uv_idx + 1], matrix);
                    write_rgb32(&mut dst_row[x * 4..x * 4 + 4], dst_fmt, r, g, b, 0xff);
                }
            }
            MediaStatus::Ok
        }
        (
            PixelFormat::I420 | PixelFormat::Yv12,
            PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba,
        ) => {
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
            let dst_stride = if desc.dst_stride == 0 {
                width * 4
            } else {
                desc.dst_stride as usize
            };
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
                let dst_row = &mut dst[dst_row_idx * dst_stride..dst_row_idx * dst_stride + width * 4];
                for x in 0..width {
                    let cx = x / 2;
                    let (r, g, b) = yuv_to_rgb(y_row[x], u_row[cx], v_row[cx], matrix);
                    write_rgb32(&mut dst_row[x * 4..x * 4 + 4], dst_fmt, r, g, b, 0xff);
                }
            }
            MediaStatus::Ok
        }
        (
            PixelFormat::Yuy2 | PixelFormat::Uyvy,
            PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba,
        ) => {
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
            let dst_stride = if desc.dst_stride == 0 {
                width * 4
            } else {
                desc.dst_stride as usize
            };
            // SAFETY: Caller guarantees packed 4:2:2 source covers `src_stride * height`.
            let src = unsafe { core::slice::from_raw_parts(desc.src_y as *const u8, src_stride * height) };
            for row in 0..height {
                let dst_row_idx = if bottom_up { height - 1 - row } else { row };
                let srow = &src[row * src_stride..row * src_stride + width * 2];
                let drow = &mut dst[dst_row_idx * dst_stride..dst_row_idx * dst_stride + width * 4];
                for pair in 0..(width / 2) {
                    let s = pair * 4;
                    let (y0, u, y1, v) = if src_fmt == PixelFormat::Yuy2 {
                        (srow[s], srow[s + 1], srow[s + 2], srow[s + 3])
                    } else {
                        (srow[s + 1], srow[s], srow[s + 3], srow[s + 2])
                    };
                    let (r0, g0, b0) = yuv_to_rgb(y0, u, v, matrix);
                    let (r1, g1, b1) = yuv_to_rgb(y1, u, v, matrix);
                    let d0 = pair * 8;
                    write_rgb32(&mut drow[d0..d0 + 4], dst_fmt, r0, g0, b0, 0xff);
                    write_rgb32(&mut drow[d0 + 4..d0 + 8], dst_fmt, r1, g1, b1, 0xff);
                }
            }
            MediaStatus::Ok
        }
        (
            PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba,
            PixelFormat::Bgra | PixelFormat::Bgrx | PixelFormat::Rgba,
        ) => {
            let src_stride = if desc.src_stride_y == 0 {
                width * 4
            } else {
                desc.src_stride_y as usize
            };
            if src_stride < width * 4 {
                return MediaStatus::ErrInvalid;
            }
            let dst_stride = if desc.dst_stride == 0 {
                width * 4
            } else {
                desc.dst_stride as usize
            };
            // SAFETY: Caller guarantees RGBA/BGRA source covers `src_stride * height`.
            let src = unsafe { core::slice::from_raw_parts(desc.src_y as *const u8, src_stride * height) };
            for row in 0..height {
                let dst_row_idx = if bottom_up { height - 1 - row } else { row };
                let srow = &src[row * src_stride..row * src_stride + width * 4];
                let drow = &mut dst[dst_row_idx * dst_stride..dst_row_idx * dst_stride + width * 4];
                if src_fmt == dst_fmt && dst_fmt != PixelFormat::Bgrx {
                    drow.copy_from_slice(srow);
                } else {
                    for x in 0..width {
                        let p = x * 4;
                        let (r, g, b, a) = match src_fmt {
                            PixelFormat::Bgra => (srow[p + 2], srow[p + 1], srow[p], srow[p + 3]),
                            PixelFormat::Bgrx => (srow[p + 2], srow[p + 1], srow[p], 0xff),
                            PixelFormat::Rgba => (srow[p], srow[p + 1], srow[p + 2], srow[p + 3]),
                            _ => unreachable!(),
                        };
                        write_rgb32(&mut drow[p..p + 4], dst_fmt, r, g, b, a);
                    }
                }
            }
            MediaStatus::Ok
        }
        (PixelFormat::Nv12, PixelFormat::I420 | PixelFormat::Nv12) => {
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
            let dst_y_stride = if desc.dst_stride == 0 {
                width
            } else {
                desc.dst_stride as usize
            };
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
                dst[dst_row_idx * dst_y_stride..dst_row_idx * dst_y_stride + width]
                    .copy_from_slice(&y_plane[row * y_stride..row * y_stride + width]);
            }
            let y_dst_bytes = dst_y_stride * height;
            if dst_fmt == PixelFormat::Nv12 {
                let dst_uv_stride = dst_y_stride.max(uv_w * 2);
                for row in 0..uv_h {
                    let dst_row_idx = if bottom_up { uv_h - 1 - row } else { row };
                    let s = &uv_plane[row * uv_stride..row * uv_stride + uv_w * 2];
                    let d = &mut dst[y_dst_bytes + dst_row_idx * dst_uv_stride
                        ..y_dst_bytes + dst_row_idx * dst_uv_stride + uv_w * 2];
                    d.copy_from_slice(s);
                }
            } else {
                let dst_uv_stride = dst_y_stride.div_ceil(2);
                let u_off = y_dst_bytes;
                let v_off = y_dst_bytes + dst_uv_stride * uv_h;
                for row in 0..uv_h {
                    let dst_row_idx = if bottom_up { uv_h - 1 - row } else { row };
                    let s = &uv_plane[row * uv_stride..row * uv_stride + uv_w * 2];
                    let u_base = u_off + dst_row_idx * dst_uv_stride;
                    let v_base = v_off + dst_row_idx * dst_uv_stride;
                    for x in 0..uv_w {
                        dst[u_base + x] = s[x * 2];
                        dst[v_base + x] = s[x * 2 + 1];
                    }
                }
            }
            MediaStatus::Ok
        }
        (PixelFormat::I420, PixelFormat::I420 | PixelFormat::Nv12) => {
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
            let dst_y_stride = if desc.dst_stride == 0 {
                width
            } else {
                desc.dst_stride as usize
            };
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
                dst[dst_row_idx * dst_y_stride..dst_row_idx * dst_y_stride + width]
                    .copy_from_slice(&y_plane[row * y_stride..row * y_stride + width]);
            }
            let y_dst_bytes = dst_y_stride * height;
            if dst_fmt == PixelFormat::I420 {
                let dst_uv_stride = dst_y_stride.div_ceil(2);
                let u_off = y_dst_bytes;
                let v_off = y_dst_bytes + dst_uv_stride * uv_h;
                for row in 0..uv_h {
                    let dst_row_idx = if bottom_up { uv_h - 1 - row } else { row };
                    dst[u_off + dst_row_idx * dst_uv_stride..u_off + dst_row_idx * dst_uv_stride + uv_w]
                        .copy_from_slice(&u_plane[row * uv_stride..row * uv_stride + uv_w]);
                    dst[v_off + dst_row_idx * dst_uv_stride..v_off + dst_row_idx * dst_uv_stride + uv_w]
                        .copy_from_slice(&v_plane[row * uv_stride..row * uv_stride + uv_w]);
                }
            } else {
                let dst_uv_stride = dst_y_stride.max(uv_w * 2);
                for row in 0..uv_h {
                    let dst_row_idx = if bottom_up { uv_h - 1 - row } else { row };
                    let u_row = &u_plane[row * uv_stride..row * uv_stride + uv_w];
                    let v_row = &v_plane[row * uv_stride..row * uv_stride + uv_w];
                    let d_base = y_dst_bytes + dst_row_idx * dst_uv_stride;
                    for x in 0..uv_w {
                        dst[d_base + x * 2] = u_row[x];
                        dst[d_base + x * 2 + 1] = v_row[x];
                    }
                }
            }
            MediaStatus::Ok
        }
        _ => MediaStatus::ErrUnsupported,
    }
}
