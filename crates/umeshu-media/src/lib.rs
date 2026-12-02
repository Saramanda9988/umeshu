//! Native ARM64 media decoding, PCM conversion, and video pixel-conversion library for Umeshu.
//!
//! Loaded via `dlopen("libumeshu_media.so")` inside Wine's `winegstreamer.so` Unix library.
//! Installs no signal handlers and brings no async runtime dependencies.

pub mod abi;
pub mod android_mediacodec;
pub mod audio;
pub mod bitstream;
pub mod color;
pub mod decoder;

use crate::abi::{
    MediaCodec, MediaStatus, UMESHU_MEDIA_ABI_VERSION, UmeshuAudioConvertDesc, UmeshuDecoderCreateDesc,
    UmeshuMediaCaps, UmeshuMediaFormat, UmeshuMediaFrame, UmeshuMediaPacket, UmeshuVideoConvertDesc,
};
use crate::android_mediacodec::{has_mediacodec, mediacodec_codec_mask};
use crate::color::convert_video_raw;
pub use crate::decoder::UmeshuMediaDecoder;

/// Return the C ABI version implemented by `libumeshu_media.so`.
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_media_abi_version() -> u32 {
    UMESHU_MEDIA_ABI_VERSION
}

/// Populate runtime decoder capability flags in `out_caps`.
///
/// # Safety
/// `out_caps` must be either null (returns `UMESHU_MEDIA_ERR_INVALID`) or a valid aligned
/// writable pointer to [`UmeshuMediaCaps`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_probe_caps(out_caps: *mut UmeshuMediaCaps) -> i32 {
    if out_caps.is_null() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    let caps = UmeshuMediaCaps {
        abi_version: UMESHU_MEDIA_ABI_VERSION,
        has_mediacodec: u32::from(has_mediacodec()),
        supported_codec_mask: MediaCodec::RawVideo.capability_mask_bit() | mediacodec_codec_mask(),
        flags: 0,
    };
    // SAFETY: Caller guarantees `out_caps` is valid and writable.
    unsafe { out_caps.write(caps) };
    MediaStatus::Ok.as_i32()
}

/// Convert a single video frame from `desc.src_*` into `desc.dst`.
///
/// # Safety
/// `desc` must be non-null and point to a valid [`UmeshuVideoConvertDesc`] whose source and
/// destination buffers are disjoint and satisfy the declared dimensions, format, and strides.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_convert_video(desc: *const UmeshuVideoConvertDesc) -> i32 {
    if desc.is_null() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Caller guarantees `desc` is readable; unaligned read tolerates 32-bit WoW64 stacks.
    let copy = unsafe { desc.read_unaligned() };
    // SAFETY: Buffer validity preconditions are forwarded from caller.
    unsafe { convert_video_raw(&copy) }.as_i32()
}

/// Convert planar or interleaved PCM into the requested interleaved output format.
///
/// # Safety
/// A non-null `desc` must point to a readable descriptor (alignment is optional).
/// Its sample buffers must satisfy [`audio::convert_audio_raw`]'s requirements.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_convert_audio(desc: *const UmeshuAudioConvertDesc) -> i32 {
    if desc.is_null() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Caller supplies a readable descriptor, possibly on a WoW64 stack.
    let copy = unsafe { desc.read_unaligned() };
    // SAFETY: The caller provides the declared source and destination buffers.
    unsafe { audio::convert_audio_raw(&copy) }.as_i32()
}

/// Create a stateful decoder or video color-conversion transform.
///
/// # Safety
/// `desc` and `out_decoder` must be valid pointers; if `desc.codec_data_len > 0`, `desc.codec_data`
/// must point to readable memory of that length.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_decoder_create(
    desc: *const UmeshuDecoderCreateDesc,
    out_decoder: *mut *mut UmeshuMediaDecoder,
) -> i32 {
    if out_decoder.is_null() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: `out_decoder` is non-null; initialize to null on error paths.
    unsafe { out_decoder.write(core::ptr::null_mut()) };
    if desc.is_null() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Unaligned read tolerates 32-bit WoW64 stacks.
    let copy = unsafe { desc.read_unaligned() };
    // SAFETY: Caller guarantees `codec_data` span validity.
    match unsafe { UmeshuMediaDecoder::create(&copy) } {
        Ok(dec) => {
            // SAFETY: Transfers ownership of boxed handle to caller.
            unsafe { out_decoder.write(Box::into_raw(Box::new(dec))) };
            MediaStatus::Ok.as_i32()
        }
        Err(status) => status.as_i32(),
    }
}

/// Destroy a decoder handle previously returned by [`umeshu_media_decoder_create`].
///
/// # Safety
/// `decoder` must be null or a unique live pointer from [`umeshu_media_decoder_create`].
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_decoder_destroy(decoder: *mut UmeshuMediaDecoder) {
    if !decoder.is_null() {
        // SAFETY: Reclaims unique ownership of the handle created via `Box::into_raw`.
        drop(unsafe { Box::from_raw(decoder) });
    }
}

/// Queue an input packet into `decoder`.
///
/// # Safety
/// `decoder` must be a live exclusive handle and `packet` must be readable (along with its
/// `data` payload if `size > 0`).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_decoder_push_packet(
    decoder: *mut UmeshuMediaDecoder,
    packet: *const UmeshuMediaPacket,
) -> i32 {
    if decoder.is_null() || packet.is_null() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Caller guarantees exclusive access to live `decoder`.
    let dec = unsafe { &mut *decoder };
    // SAFETY: Unaligned read tolerates 32-bit WoW64 stacks.
    let pkt = unsafe { packet.read_unaligned() };
    // SAFETY: Caller guarantees packet payload readability.
    unsafe { dec.push_packet(&pkt) }.as_i32()
}

/// Read one decoded or converted output frame from `decoder`.
///
/// # Safety
/// `decoder` must be a live exclusive handle and `out_frame` must point to writable memory
/// with `out_frame.data` writable for `out_frame.capacity` bytes when non-null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_decoder_read_frame(
    decoder: *mut UmeshuMediaDecoder,
    out_frame: *mut UmeshuMediaFrame,
) -> i32 {
    if decoder.is_null() || out_frame.is_null() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Caller guarantees exclusive access to live `decoder`.
    let dec = unsafe { &mut *decoder };
    // SAFETY: Unaligned read/write tolerates 32-bit WoW64 stacks.
    let mut frame = unsafe { out_frame.read_unaligned() };
    let status = dec.read_frame(&mut frame);
    // SAFETY: `out_frame` is valid and writable.
    unsafe { out_frame.write_unaligned(frame) };
    status.as_i32()
}

/// Flush all queued state in `decoder`.
///
/// # Safety
/// `decoder` must be a live exclusive handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_decoder_flush(decoder: *mut UmeshuMediaDecoder) -> i32 {
    if decoder.is_null() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Caller guarantees exclusive access to live `decoder`.
    unsafe { (&mut *decoder).flush() }.as_i32()
}

/// Signal end-of-stream so buffered frames can be drained.
///
/// # Safety
/// `decoder` must be a live exclusive handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_decoder_drain(decoder: *mut UmeshuMediaDecoder) -> i32 {
    if decoder.is_null() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Caller guarantees exclusive access to live `decoder`.
    unsafe { (&mut *decoder).drain() }.as_i32()
}

/// Query the current effective output format of `decoder`.
///
/// # Safety
/// `decoder` must be a live handle and `out_format` must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_media_decoder_get_output_format(
    decoder: *const UmeshuMediaDecoder,
    out_format: *mut UmeshuMediaFormat,
) -> i32 {
    if decoder.is_null() || out_format.is_null() {
        return MediaStatus::ErrInvalid.as_i32();
    }
    // SAFETY: Caller guarantees `decoder` is live and `out_format` is writable.
    let fmt = unsafe { (&*decoder).output_format() };
    // SAFETY: Unaligned write tolerates 32-bit WoW64 stacks.
    unsafe { out_format.write_unaligned(fmt) };
    MediaStatus::Ok.as_i32()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::abi::{ColorMatrix, PixelFormat, UMESHU_PKT_EOS, UMESHU_PKT_KEYFRAME};
    use crate::bitstream::{length_prefixed_to_annex_b, parse_avcc, parse_hvcc};

    fn assert_near(actual: u8, expected: u8, tol: u8) {
        assert!(
            actual.abs_diff(expected) <= tol,
            "expected {expected} ± {tol}, got {actual}"
        );
    }

    #[test]
    fn probe_caps_reports_abi_and_raw_video() {
        let mut caps = UmeshuMediaCaps::default();
        // SAFETY: `caps` is a valid local struct.
        let rc = unsafe { umeshu_media_probe_caps(&mut caps) };
        assert_eq!(rc, MediaStatus::Ok.as_i32());
        assert_eq!(caps.abi_version, UMESHU_MEDIA_ABI_VERSION);
        assert_ne!(caps.supported_codec_mask & MediaCodec::RawVideo.capability_mask_bit(), 0);
        // SAFETY: Null pointer must be rejected cleanly.
        assert_eq!(unsafe { umeshu_media_probe_caps(core::ptr::null_mut()) }, MediaStatus::ErrInvalid.as_i32());
    }

    #[test]
    fn nv12_to_bgra_bt601_and_bt709_accuracy() {
        // 2x2 frame: neutral white (Y=235, U=128, V=128) and black (Y=16, U=128, V=128)
        let nv12 = [
            235u8, 16, 235, 16, // Y (2x2)
            128, 128, // UV (1x1 pair)
        ];
        let mut dst = [0u8; 2 * 2 * 4];
        for matrix in [ColorMatrix::Bt601Limited, ColorMatrix::Bt709Limited] {
            let desc = UmeshuVideoConvertDesc {
                abi_version: UMESHU_MEDIA_ABI_VERSION,
                src_format: PixelFormat::Nv12 as u32,
                dst_format: PixelFormat::Bgra as u32,
                color_matrix: matrix as u32,
                width: 2,
                height: 2,
                src_y: nv12.as_ptr() as u64,
                dst: dst.as_mut_ptr() as u64,
                dst_size: dst.len() as u32,
                ..Default::default()
            };
            // SAFETY: Local buffers match descriptor dimensions.
            assert_eq!(unsafe { umeshu_media_convert_video(&desc) }, MediaStatus::Ok.as_i32());
            // Pixel (0,0) = white BGRA
            assert_near(dst[0], 255, 2);
            assert_near(dst[1], 255, 2);
            assert_near(dst[2], 255, 2);
            assert_eq!(dst[3], 255);
            // Pixel (1,0) = black BGRA
            assert_near(dst[4], 0, 2);
            assert_near(dst[5], 0, 2);
            assert_near(dst[6], 0, 2);
            assert_eq!(dst[7], 255);
        }
    }

    #[test]
    fn i420_yv12_yuy2_uyvy_and_bottom_up_flip() {
        // Red in BT.601 limited: Y=81, U=90, V=240
        let i420 = [81u8, 81, 16, 16, 90, 240];
        let mut bgra = [0u8; 16];
        let desc = UmeshuVideoConvertDesc {
            abi_version: UMESHU_MEDIA_ABI_VERSION,
            src_format: PixelFormat::I420 as u32,
            dst_format: PixelFormat::Bgra as u32,
            color_matrix: ColorMatrix::Bt601Limited as u32,
            width: 2,
            height: -2, // bottom-up Windows DIB!
            src_y: i420.as_ptr() as u64,
            dst: bgra.as_mut_ptr() as u64,
            dst_size: bgra.len() as u32,
            ..Default::default()
        };
        // SAFETY: Local buffers match descriptor dimensions.
        assert_eq!(unsafe { umeshu_media_convert_video(&desc) }, MediaStatus::Ok.as_i32());
        // Row 0 of bottom-up output corresponds to source row 1 (Y=16 -> dark)
        assert_near(bgra[2], 170, 10); // V=240 pushes R slightly on dark chroma; check row 1 is bright red
        assert_near(bgra[8 + 2], 255, 4); // R in row 1 (top source row)
        assert_near(bgra[8 + 1], 0, 6); // G
        assert_near(bgra[8], 0, 6); // B

        // YV12 stores V then U
        let yv12 = [81u8, 81, 81, 81, 240, 90];
        let mut rgba = [0u8; 16];
        let desc_yv12 = UmeshuVideoConvertDesc {
            abi_version: UMESHU_MEDIA_ABI_VERSION,
            src_format: PixelFormat::Yv12 as u32,
            dst_format: PixelFormat::Rgba as u32,
            color_matrix: ColorMatrix::Bt601Limited as u32,
            width: 2,
            height: 2,
            src_y: yv12.as_ptr() as u64,
            dst: rgba.as_mut_ptr() as u64,
            dst_size: rgba.len() as u32,
            ..Default::default()
        };
        // SAFETY: Local buffers match descriptor dimensions.
        assert_eq!(unsafe { umeshu_media_convert_video(&desc_yv12) }, MediaStatus::Ok.as_i32());
        assert_near(rgba[0], 255, 4);
        assert_near(rgba[1], 0, 6);
        assert_near(rgba[2], 0, 6);

        // YUY2 & UYVY white pixel test
        let yuy2 = [235u8, 128, 235, 128];
        let uyvy = [128u8, 235, 128, 235];
        let mut out = [0u8; 8];
        for (fmt, src) in [(PixelFormat::Yuy2, &yuy2), (PixelFormat::Uyvy, &uyvy)] {
            let d = UmeshuVideoConvertDesc {
                abi_version: UMESHU_MEDIA_ABI_VERSION,
                src_format: fmt as u32,
                dst_format: PixelFormat::Bgrx as u32,
                color_matrix: ColorMatrix::Bt601Limited as u32,
                width: 2,
                height: 1,
                src_y: src.as_ptr() as u64,
                dst: out.as_mut_ptr() as u64,
                dst_size: out.len() as u32,
                ..Default::default()
            };
            // SAFETY: Local buffers match descriptor dimensions.
            assert_eq!(unsafe { umeshu_media_convert_video(&d) }, MediaStatus::Ok.as_i32());
            assert_near(out[0], 255, 2);
            assert_near(out[1], 255, 2);
            assert_near(out[2], 255, 2);
            assert_eq!(out[3], 255);
        }
    }

    #[test]
    fn nv12_i420_roundtrip_and_buffer_too_small() {
        let nv12 = [10u8, 20, 30, 40, 100, 200];
        let mut i420 = [0u8; 6];
        let mut back = [0u8; 6];
        let d1 = UmeshuVideoConvertDesc {
            abi_version: UMESHU_MEDIA_ABI_VERSION,
            src_format: PixelFormat::Nv12 as u32,
            dst_format: PixelFormat::I420 as u32,
            width: 2,
            height: 2,
            src_y: nv12.as_ptr() as u64,
            dst: i420.as_mut_ptr() as u64,
            dst_size: 4, // intentionally too small
            ..Default::default()
        };
        // SAFETY: Rejects undersized output before touching buffer.
        assert_eq!(unsafe { umeshu_media_convert_video(&d1) }, MediaStatus::ErrBufferTooSmall.as_i32());

        let d1_ok = UmeshuVideoConvertDesc { dst_size: 6, ..d1 };
        // SAFETY: Buffers are 6 bytes.
        assert_eq!(unsafe { umeshu_media_convert_video(&d1_ok) }, MediaStatus::Ok.as_i32());
        assert_eq!(i420, [10, 20, 30, 40, 100, 200]);

        let d2 = UmeshuVideoConvertDesc {
            abi_version: UMESHU_MEDIA_ABI_VERSION,
            src_format: PixelFormat::I420 as u32,
            dst_format: PixelFormat::Nv12 as u32,
            width: 2,
            height: 2,
            src_y: i420.as_ptr() as u64,
            dst: back.as_mut_ptr() as u64,
            dst_size: 6,
            ..Default::default()
        };
        // SAFETY: Buffers are 6 bytes.
        assert_eq!(unsafe { umeshu_media_convert_video(&d2) }, MediaStatus::Ok.as_i32());
        assert_eq!(back, nv12);
    }

    #[test]
    fn avcc_and_hvcc_bitstream_parsing() {
        let avcc = [
            1u8, 0x64, 0x00, 0x1f, 0xff, // length_size = 4
            0xe1, 0x00, 0x03, 0x67, 0x64, 0x00, // 1 SPS
            0x01, 0x00, 0x02, 0x68, 0xee, // 1 PPS
        ];
        let cfg = parse_avcc(&avcc).expect("valid avcC");
        assert_eq!(cfg.nal_length_size, 4);
        assert_eq!(cfg.sps_annex_b, vec![0, 0, 0, 1, 0x67, 0x64, 0x00]);
        assert_eq!(cfg.pps_annex_b, vec![0, 0, 0, 1, 0x68, 0xee]);

        let pkt = [0, 0, 0, 3, 0x65, 0x88, 0x99, 0, 0, 0, 2, 0x41, 0xaa];
        let mut out = Vec::new();
        assert!(length_prefixed_to_annex_b(&pkt, 4, &mut out));
        assert_eq!(out, vec![0, 0, 0, 1, 0x65, 0x88, 0x99, 0, 0, 0, 1, 0x41, 0xaa]);

        // Already Annex-B passes through unchanged
        let annex_b = [0, 0, 0, 1, 0x65, 0xaa];
        assert!(length_prefixed_to_annex_b(&annex_b, 4, &mut out));
        assert_eq!(out, annex_b);

        // Minimal hvcC with 1 array, 1 NALU
        let mut hvcc = vec![0u8; 23];
        hvcc[0] = 1;
        hvcc[21] = 0xff; // 4-byte length
        hvcc[22] = 1; // 1 array
        hvcc.extend_from_slice(&[0x20, 0x00, 0x01, 0x00, 0x02, 0x40, 0x01]);
        let h = parse_hvcc(&hvcc).expect("valid hvcC");
        assert_eq!(h.nal_length_size, 4);
        assert_eq!(h.csd_annex_b, vec![0, 0, 0, 1, 0x40, 0x01]);
    }

    #[test]
    fn raw_video_decoder_lifecycle() {
        let desc = UmeshuDecoderCreateDesc {
            abi_version: UMESHU_MEDIA_ABI_VERSION,
            color_matrix: ColorMatrix::Bt601Limited as u32,
            input_format: UmeshuMediaFormat {
                codec: MediaCodec::RawVideo as u32,
                pixel_format: PixelFormat::Nv12 as u32,
                width: 2,
                height: 2,
                ..Default::default()
            },
            output_format: UmeshuMediaFormat {
                codec: MediaCodec::RawVideo as u32,
                pixel_format: PixelFormat::Bgra as u32,
                width: 2,
                height: 2,
                ..Default::default()
            },
            ..Default::default()
        };
        let mut dec: *mut UmeshuMediaDecoder = core::ptr::null_mut();
        // SAFETY: Valid local descriptor & handle output.
        assert_eq!(unsafe { umeshu_media_decoder_create(&desc, &mut dec) }, MediaStatus::Ok.as_i32());
        assert!(!dec.is_null());

        let mut out_fmt = UmeshuMediaFormat::default();
        assert_eq!(
            // SAFETY: Valid live decoder and writable out_fmt.
            unsafe { umeshu_media_decoder_get_output_format(dec, &mut out_fmt) },
            MediaStatus::Ok.as_i32()
        );
        assert_eq!(out_fmt.pixel_format, PixelFormat::Bgra as u32);

        let nv12 = [235u8, 235, 235, 235, 128, 128];
        let pkt = UmeshuMediaPacket {
            data: nv12.as_ptr() as u64,
            size: nv12.len() as u32,
            flags: UMESHU_PKT_KEYFRAME,
            pts_100ns: 333_333,
            duration_100ns: 333_333,
        };
        // SAFETY: Live decoder and readable packet.
        assert_eq!(unsafe { umeshu_media_decoder_push_packet(dec, &pkt) }, MediaStatus::Ok.as_i32());

        // Too small buffer reports required size
        let mut small_frame = UmeshuMediaFrame {
            data: 0,
            capacity: 4,
            ..Default::default()
        };
        assert_eq!(
            // SAFETY: Live decoder and writable frame metadata.
            unsafe { umeshu_media_decoder_read_frame(dec, &mut small_frame) },
            MediaStatus::ErrBufferTooSmall.as_i32()
        );
        assert_eq!(small_frame.size, 16);

        // Full buffer reads white BGRA frame
        let mut bgra = [0u8; 16];
        let mut frame = UmeshuMediaFrame {
            data: bgra.as_mut_ptr() as u64,
            capacity: bgra.len() as u32,
            ..Default::default()
        };
        // SAFETY: Live decoder and 16-byte writable buffer.
        assert_eq!(unsafe { umeshu_media_decoder_read_frame(dec, &mut frame) }, MediaStatus::Ok.as_i32());
        assert_eq!(frame.size, 16);
        assert_eq!(frame.pts_100ns, 333_333);
        assert_near(bgra[0], 255, 2);

        // Empty queue returns TRY_AGAIN, then drain -> EOS, flush -> TRY_AGAIN
        // SAFETY: Live decoder.
        assert_eq!(unsafe { umeshu_media_decoder_read_frame(dec, &mut frame) }, MediaStatus::TryAgain.as_i32());
        // SAFETY: Live decoder.
        assert_eq!(unsafe { umeshu_media_decoder_drain(dec) }, MediaStatus::Ok.as_i32());
        // SAFETY: Live decoder.
        assert_eq!(unsafe { umeshu_media_decoder_read_frame(dec, &mut frame) }, MediaStatus::Eos.as_i32());
        assert_eq!(frame.flags, UMESHU_PKT_EOS);
        // SAFETY: Live decoder.
        assert_eq!(unsafe { umeshu_media_decoder_flush(dec) }, MediaStatus::Ok.as_i32());
        // SAFETY: Live decoder.
        assert_eq!(unsafe { umeshu_media_decoder_read_frame(dec, &mut frame) }, MediaStatus::TryAgain.as_i32());
        // SAFETY: Destroys live decoder once.
        unsafe { umeshu_media_decoder_destroy(dec) };
    }
}
