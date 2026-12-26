//! Verifies `include/umeshu_media.h` compiles as strict C11 and matches Rust `#[repr(C)]` layouts.

use std::mem::{MaybeUninit, align_of, offset_of, size_of};
use std::path::PathBuf;
use std::process::Command;
use umeshu_media::abi::{
    AudioSampleFormat, MediaCodec, PixelFormat, UMESHU_DECODER_FLAG_ZERO_COPY_AHB,
    UMESHU_MEDIA_ABI_VERSION, UMESHU_MEDIA_CAP_ZERO_COPY_AHB, UmeshuAudioConvertDesc,
    UmeshuDecoderCreateDesc, UmeshuMediaAhbFrame, UmeshuMediaCaps, UmeshuMediaFrame,
    UmeshuMediaPacket, UmeshuVideoConvertDesc,
};
use umeshu_media::{
    UmeshuMediaAudioPtsTracker, umeshu_media_audio_pts_correct, umeshu_media_audio_pts_flush,
    umeshu_media_audio_pts_push,
};

#[test]
fn c11_header_matches_rust_abi() {
    let manifest_dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let include_dir = manifest_dir.join("include");
    let c_src = manifest_dir.join("tests/c_abi_check.c");
    let out_bin =
        std::env::temp_dir().join(format!("umeshu_media_c_abi_check_{}", std::process::id()));

    let compile = Command::new("cc")
        .args(["-std=c11", "-Wall", "-Wextra", "-Werror", "-I"])
        .arg(&include_dir)
        .arg(&c_src)
        .arg("-o")
        .arg(&out_bin)
        .output()
        .expect("invoke C compiler");
    assert!(
        compile.status.success(),
        "C11 compile failed:\n{}",
        String::from_utf8_lossy(&compile.stderr)
    );

    let run = Command::new(&out_bin).output().expect("run c_abi_check");
    let _ = std::fs::remove_file(&out_bin);
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );

    let stdout = String::from_utf8(run.stdout).expect("utf-8 output");
    let expected = format!(
        concat!(
            "tracker={},{}\n",
            "abi={}\n",
            "caps={},{}\n",
            "convert={},{},{},{}\n",
            "create={},{},{},{}\n",
            "packet={},{},{}\n",
            "frame={},{},{}\n",
            "ahb={},{},{},{},{},{}\n",
            "create_flags={},{},{}\n"
        ),
        size_of::<UmeshuMediaAudioPtsTracker>(),
        align_of::<UmeshuMediaAudioPtsTracker>(),
        UMESHU_MEDIA_ABI_VERSION,
        size_of::<UmeshuMediaCaps>(),
        offset_of!(UmeshuMediaCaps, supported_codec_mask),
        size_of::<UmeshuVideoConvertDesc>(),
        offset_of!(UmeshuVideoConvertDesc, src_y),
        offset_of!(UmeshuVideoConvertDesc, dst),
        offset_of!(UmeshuVideoConvertDesc, dst_size),
        size_of::<UmeshuDecoderCreateDesc>(),
        offset_of!(UmeshuDecoderCreateDesc, input_format),
        offset_of!(UmeshuDecoderCreateDesc, output_format),
        offset_of!(UmeshuDecoderCreateDesc, codec_data),
        size_of::<UmeshuMediaPacket>(),
        offset_of!(UmeshuMediaPacket, flags),
        offset_of!(UmeshuMediaPacket, pts_100ns),
        size_of::<UmeshuMediaFrame>(),
        offset_of!(UmeshuMediaFrame, size),
        offset_of!(UmeshuMediaFrame, pts_100ns),
        size_of::<UmeshuMediaAhbFrame>(),
        offset_of!(UmeshuMediaAhbFrame, release_token),
        offset_of!(UmeshuMediaAhbFrame, acquire_fence_fd),
        offset_of!(UmeshuMediaAhbFrame, hal_format),
        offset_of!(UmeshuMediaAhbFrame, pts_100ns),
        offset_of!(UmeshuMediaAhbFrame, duration_100ns),
        offset_of!(UmeshuDecoderCreateDesc, flags),
        UMESHU_MEDIA_CAP_ZERO_COPY_AHB,
        UMESHU_DECODER_FLAG_ZERO_COPY_AHB,
    );
    assert_eq!(stdout, expected);
}

#[test]
fn rust_audio_descriptor_and_format_ids_match_v1() {
    assert_eq!(size_of::<UmeshuAudioConvertDesc>(), 104);
    assert_eq!(offset_of!(UmeshuAudioConvertDesc, abi_version), 0);
    assert_eq!(offset_of!(UmeshuAudioConvertDesc, src_format), 4);
    assert_eq!(offset_of!(UmeshuAudioConvertDesc, dst_format), 8);
    assert_eq!(offset_of!(UmeshuAudioConvertDesc, src_channels), 12);
    assert_eq!(offset_of!(UmeshuAudioConvertDesc, dst_channels), 16);
    assert_eq!(offset_of!(UmeshuAudioConvertDesc, frames), 20);
    assert_eq!(offset_of!(UmeshuAudioConvertDesc, src_planes), 24);
    assert_eq!(offset_of!(UmeshuAudioConvertDesc, dst), 88);
    assert_eq!(offset_of!(UmeshuAudioConvertDesc, dst_size), 96);
    assert_eq!(offset_of!(UmeshuAudioConvertDesc, _pad0), 100);
    assert_eq!(size_of::<UmeshuMediaAhbFrame>(), 80);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, ahb_handle), 0);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, release_token), 8);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, acquire_fence_fd), 16);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, width), 20);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, height), 24);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, stride), 28);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, hal_format), 32);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, crop_left), 36);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, crop_top), 40);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, crop_right), 44);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, crop_bottom), 48);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, color_matrix), 52);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, flags), 56);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, _pad0), 60);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, pts_100ns), 64);
    assert_eq!(offset_of!(UmeshuMediaAhbFrame, duration_100ns), 72);
    assert_eq!(offset_of!(UmeshuDecoderCreateDesc, flags), 84);
    for (format, id) in [
        (MediaCodec::Wmv1, 7),
        (MediaCodec::Wmv2, 8),
        (MediaCodec::Wmv3, 9),
        (MediaCodec::Vc1, 10),
        (MediaCodec::Mpeg1, 11),
        (MediaCodec::Mpeg2, 12),
        (MediaCodec::Theora, 13),
        (MediaCodec::Cinepak, 14),
        (MediaCodec::Indeo, 15),
        (MediaCodec::Av1, 16),
        (MediaCodec::Vp6, 17),
        (MediaCodec::MsVideo1, 18),
        (MediaCodec::MsRle, 19),
        (MediaCodec::Huffyuv, 20),
        (MediaCodec::UtVideo, 21),
        (MediaCodec::Bink, 22),
        (MediaCodec::Smacker, 23),
        (MediaCodec::TrueMotion, 24),
        (MediaCodec::Flv1, 25),
        (MediaCodec::Wma, 104),
        (MediaCodec::Mp2, 105),
        (MediaCodec::Opus, 106),
        (MediaCodec::Flac, 107),
    ] {
        assert_eq!(format as u32, id);
        assert_eq!(MediaCodec::from_u32(id), Some(format));
    }
    for (codec, mask_bit) in [
        (MediaCodec::Av1, 1u32 << 22),
        (MediaCodec::Vp6, 1u32 << 23),
        (MediaCodec::MsVideo1, 1u32 << 24),
        (MediaCodec::MsRle, 1u32 << 25),
        (MediaCodec::Huffyuv, 1u32 << 26),
        (MediaCodec::UtVideo, 1u32 << 27),
        (MediaCodec::Bink, 1u32 << 28),
        (MediaCodec::Smacker, 1u32 << 29),
        (MediaCodec::TrueMotion, 0),
        (MediaCodec::Flv1, 0),
        (MediaCodec::Opus, 1u32 << 30),
        (MediaCodec::Flac, 1u32 << 31),
    ] {
        assert_eq!(codec.capability_mask_bit(), mask_bit);
    }
    for video in [
        MediaCodec::Av1,
        MediaCodec::Vp6,
        MediaCodec::MsVideo1,
        MediaCodec::MsRle,
        MediaCodec::Huffyuv,
        MediaCodec::UtVideo,
        MediaCodec::Bink,
        MediaCodec::Smacker,
        MediaCodec::TrueMotion,
        MediaCodec::Flv1,
    ] {
        assert!(video.is_video());
        assert!(!video.is_audio());
    }
    for audio in [MediaCodec::Opus, MediaCodec::Flac] {
        assert!(audio.is_audio());
        assert!(!audio.is_video());
    }
    for (format, id) in [
        (PixelFormat::Bgr24, 9),
        (PixelFormat::Rgb565, 10),
        (PixelFormat::Rgb555, 11),
    ] {
        assert_eq!(format as u32, id);
        assert_eq!(PixelFormat::from_u32(id), Some(format));
    }
    for (format, id) in [
        (AudioSampleFormat::Unknown, 0),
        (AudioSampleFormat::U8, 1),
        (AudioSampleFormat::S16, 2),
        (AudioSampleFormat::S24, 3),
        (AudioSampleFormat::S32, 4),
        (AudioSampleFormat::F32, 5),
        (AudioSampleFormat::F64, 6),
        (AudioSampleFormat::U8p, 11),
        (AudioSampleFormat::S16p, 12),
        (AudioSampleFormat::S32p, 13),
        (AudioSampleFormat::F32p, 14),
        (AudioSampleFormat::F64p, 15),
    ] {
        assert_eq!(format as u32, id);
        assert_eq!(AudioSampleFormat::from_u32(id), Some(format));
    }
}

#[test]
fn pts_ffi_validates_storage_and_resets_on_seek() {
    use std::ptr::null_mut;
    let mut storage = MaybeUninit::<UmeshuMediaAudioPtsTracker>::uninit();
    let tracker = storage.as_mut_ptr();
    let misaligned = tracker.cast::<u8>().wrapping_add(1).cast();
    let mut pts = 12_000_000;
    // SAFETY: Flush initializes the reserved storage. Valid calls use disjoint writable
    // slots; intentionally null or misaligned arguments must be rejected before access.
    unsafe {
        assert_eq!(umeshu_media_audio_pts_flush(null_mut()), -1);
        assert_eq!(umeshu_media_audio_pts_flush(misaligned), -1);
        assert_eq!(umeshu_media_audio_pts_push(null_mut(), 0), -1);
        assert_eq!(umeshu_media_audio_pts_push(misaligned, 0), -1);
        assert_eq!(umeshu_media_audio_pts_correct(null_mut(), &mut pts), -1);
        assert_eq!(umeshu_media_audio_pts_correct(misaligned, &mut pts), -1);
        assert_eq!(umeshu_media_audio_pts_flush(tracker), 0);
        assert_eq!(umeshu_media_audio_pts_push(tracker, 0), 0);
        assert_eq!(umeshu_media_audio_pts_push(tracker, pts), 0);
        assert_eq!(umeshu_media_audio_pts_correct(tracker, null_mut()), -1);
        assert_eq!(umeshu_media_audio_pts_correct(tracker, tracker.cast()), -1);
        assert_eq!(
            umeshu_media_audio_pts_correct(tracker, misaligned.cast()),
            -1
        );
        assert_eq!(umeshu_media_audio_pts_correct(tracker, &mut pts), 0);
        assert_eq!(pts, 0);
        assert_eq!(umeshu_media_audio_pts_flush(tracker), 0);
        assert_eq!(umeshu_media_audio_pts_push(tracker, 900), 0);
        pts = 900;
        assert_eq!(umeshu_media_audio_pts_correct(tracker, &mut pts), 0);
        assert_eq!(pts, 900);
        assert_eq!(umeshu_media_audio_pts_flush(tracker), 0);
        assert_eq!(umeshu_media_audio_pts_push(tracker, -500), 0);
        assert_eq!(umeshu_media_audio_pts_push(tracker, 1000), 0);
        pts = 1000;
        assert_eq!(umeshu_media_audio_pts_correct(tracker, &mut pts), 0);
        assert_eq!(pts, -500);
    }
}
