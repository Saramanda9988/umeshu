//! Verifies `include/umeshu_media.h` compiles as strict C11 and matches Rust `#[repr(C)]` layouts.

use std::mem::{offset_of, size_of};
use std::path::PathBuf;
use std::process::Command;
use umeshu_media::abi::{
    AudioSampleFormat, MediaCodec, PixelFormat, UMESHU_MEDIA_ABI_VERSION, UmeshuAudioConvertDesc,
    UmeshuDecoderCreateDesc, UmeshuMediaCaps, UmeshuMediaFrame, UmeshuMediaPacket,
    UmeshuVideoConvertDesc,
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
            "abi={}\n",
            "caps={},{}\n",
            "convert={},{},{},{}\n",
            "create={},{},{},{}\n",
            "packet={},{},{}\n",
            "frame={},{},{}\n"
        ),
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
