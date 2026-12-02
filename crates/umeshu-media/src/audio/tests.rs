use crate::abi::{
    AudioSampleFormat as F, MediaStatus, UMESHU_MEDIA_ABI_VERSION, UmeshuAudioConvertDesc,
};
use crate::umeshu_media_convert_audio;

const PACKED: [F; 6] = [F::U8, F::S16, F::S24, F::S32, F::F32, F::F64];

// Two stereo frames with levels [-1, 1/2] and [-1/4, 0], in interleaved order.
fn fixture(format: F) -> Vec<u8> {
    match format {
        F::U8 | F::U8p => vec![0, 192, 96, 128],
        F::S16 | F::S16p => [-32768i16, 16384, -8192, 0].map(i16::to_le_bytes).concat(),
        F::S24 => vec![0, 0, 0x80, 0, 0, 0x40, 0, 0, 0xe0, 0, 0, 0],
        F::S32 | F::S32p => [i32::MIN, 1 << 30, -(1 << 29), 0]
            .map(i32::to_le_bytes)
            .concat(),
        F::F32 | F::F32p => [-1.0f32, 0.5, -0.25, 0.0].map(f32::to_le_bytes).concat(),
        F::F64 | F::F64p => [-1.0f64, 0.5, -0.25, 0.0].map(f64::to_le_bytes).concat(),
        F::Unknown => unreachable!(),
    }
}

fn descriptor(src: F, dst: F, channels: u32, frames: u32) -> UmeshuAudioConvertDesc {
    UmeshuAudioConvertDesc {
        abi_version: UMESHU_MEDIA_ABI_VERSION,
        src_format: src as u32,
        dst_format: dst as u32,
        src_channels: channels,
        frames,
        ..Default::default()
    }
}

#[test]
fn all_66_format_pairs_preserve_channel_and_frame_order() {
    for src in PACKED
        .into_iter()
        .chain([F::U8p, F::S16p, F::S32p, F::F32p, F::F64p])
    {
        let packed = fixture(src);
        let sample = packed.len() / 4;
        let left = [&packed[..sample], &packed[2 * sample..3 * sample]].concat();
        let right = [&packed[sample..2 * sample], &packed[3 * sample..]].concat();
        for dst in PACKED {
            let mut desc = descriptor(src, dst, 2, 2);
            if matches!(src, F::U8p | F::S16p | F::S32p | F::F32p | F::F64p) {
                desc.src_planes[..2]
                    .copy_from_slice(&[left.as_ptr() as u64, right.as_ptr() as u64]);
            } else {
                desc.src_planes[0] = packed.as_ptr() as u64;
            }
            // An extra byte on either side also exercises unaligned output.
            let expected = fixture(dst);
            let mut out = vec![0xa5; expected.len() + 2];
            desc.dst = out[1..].as_mut_ptr() as u64;
            desc.dst_size = expected.len() as u32;
            // SAFETY: Input and output are disjoint and sized for two stereo frames.
            let rc = unsafe { umeshu_media_convert_audio(&desc) };
            assert_eq!(rc, MediaStatus::Ok.as_i32(), "{src:?} -> {dst:?}");
            assert_eq!(&out[1..out.len() - 1], expected, "{src:?} -> {dst:?}");
            assert_eq!((out[0], out[out.len() - 1]), (0xa5, 0xa5));
        }
    }
}

#[test]
fn integer_endpoints_and_nan_quantize_to_pcm_codes() {
    let input = [
        f64::NEG_INFINITY,
        -1.5,
        -1.0,
        f64::NAN,
        1.0,
        1.5,
        f64::INFINITY,
    ];
    let bytes = input.map(f64::to_le_bytes).concat();
    for (dst, min, silence, max) in [
        (F::U8, &[0][..], &[128][..], &[255][..]),
        (F::S16, &[0, 128], &[0, 0], &[255, 127]),
        (F::S24, &[0, 0, 128], &[0, 0, 0], &[255, 255, 127]),
        (
            F::S32,
            &[0, 0, 0, 128],
            &[0, 0, 0, 0],
            &[255, 255, 255, 127],
        ),
    ] {
        let expected = [min, min, min, silence, max, max, max].concat();
        let mut out = vec![0x5au8; expected.len()];
        let mut desc = descriptor(F::F64, dst, 1, input.len() as u32);
        desc.src_planes[0] = bytes.as_ptr() as u64;
        desc.dst = out.as_mut_ptr() as u64;
        desc.dst_size = out.len() as u32;
        // SAFETY: The mono buffers cover all input samples.
        let rc = unsafe { umeshu_media_convert_audio(&desc) };
        assert_eq!(rc, MediaStatus::Ok.as_i32());
        assert_eq!(out, expected, "{dst:?}");
    }
}

#[test]
fn s24_and_s32_retain_the_low_bits() {
    for (format, input) in [
        (F::S24, vec![0xff, 0xff, 0x7f, 1, 0, 0x80, 0xff, 0xff, 0xff]),
        (
            F::S32,
            [i32::MAX, i32::MIN + 1, -1].map(i32::to_le_bytes).concat(),
        ),
    ] {
        let mut out = vec![0; input.len()];
        let mut desc = descriptor(format, format, 1, 3);
        desc.src_planes[0] = input.as_ptr() as u64;
        desc.dst = out.as_mut_ptr() as u64;
        desc.dst_size = out.len() as u32;
        // SAFETY: Both buffers hold three samples in the selected format.
        let rc = unsafe { umeshu_media_convert_audio(&desc) };
        assert_eq!(rc, MediaStatus::Ok.as_i32());
        assert_eq!(out, input);
    }
}

#[test]
fn channel_mapping_duplicates_averages_folds_and_pads() {
    for (src, dst, input, expected) in [
        (1, 2, &[0.5, -0.25][..], &[0.5, 0.5, -0.25, -0.25][..]),
        (
            1,
            4,
            &[1.0, 0.25],
            &[1.0, 1.0, 0.0, 0.0, 0.25, 0.25, 0.0, 0.0],
        ),
        (2, 1, &[1.0, -0.5, -0.75, -0.25], &[0.25, -0.5]),
        (4, 1, &[0.5, -0.25, 0.5, 1.0], &[0.125]),
        (
            3,
            2,
            &[0.5, 0.0, 1.0, 0.0, -0.5, -1.0],
            &[1.0, 0.70710677, -0.70710677, -1.0],
        ),
        (
            8,
            2,
            &[0.125, -0.25, 0.0, 1.0, 1.0, 1.0, 1.0, 1.0],
            &[0.125, -0.25],
        ),
        (2, 4, &[0.5, 0.25], &[0.5, 0.25, 0.0, 0.0]),
        (4, 3, &[0.5, 0.25, 0.75, 1.0], &[0.5, 0.25, 0.75]),
        (2, 0, &[1.5, -2.0], &[1.5, -2.0]),
    ] {
        let bytes: Vec<_> = input.iter().copied().flat_map(f32::to_le_bytes).collect();
        let expected: Vec<_> = expected
            .iter()
            .copied()
            .flat_map(f32::to_le_bytes)
            .collect();
        let mut out = vec![0xa5; expected.len()];
        let mut desc = descriptor(F::F32, F::F32, src, input.len() as u32 / src);
        desc.dst_channels = dst;
        desc.src_planes[0] = bytes.as_ptr() as u64;
        desc.dst = out.as_mut_ptr() as u64;
        desc.dst_size = out.len() as u32;
        // SAFETY: Input and expected output specify the complete frame layouts.
        let rc = unsafe { umeshu_media_convert_audio(&desc) };
        assert_eq!(rc, MediaStatus::Ok.as_i32(), "{src} -> {dst}");
        assert_eq!(out, expected, "{src} -> {dst}");
    }
}

#[test]
fn unaligned_descriptor_and_empty_buffers() {
    let desc = descriptor(F::S16p, F::S24, 8, 0);
    let mut words = [0u64; 14];
    let ptr = words
        .as_mut_ptr()
        .cast::<u8>()
        .wrapping_add(1)
        .cast::<UmeshuAudioConvertDesc>();
    // SAFETY: The allocation covers the misaligned descriptor. Empty audio has no sample buffers.
    unsafe {
        ptr.write_unaligned(desc);
        assert_eq!(umeshu_media_convert_audio(ptr), MediaStatus::Ok.as_i32());
    }
}

#[test]
fn invalid_arguments_leave_destination_untouched() {
    let input = [0u8; 2];
    let mut out = [0xa5u8; 2];
    let mut valid = descriptor(F::U8p, F::U8, 2, 1);
    valid.src_planes[..2].fill(input.as_ptr() as u64);
    valid.dst = out.as_mut_ptr() as u64;
    valid.dst_size = 2;
    let invalid = MediaStatus::ErrInvalid.as_i32();
    // SAFETY: Null descriptor is handled before dereferencing it.
    let rc = unsafe { umeshu_media_convert_audio(core::ptr::null()) };
    assert_eq!(rc, invalid);
    let mut missing_plane = valid;
    missing_plane.src_planes[1] = 0;
    for desc in [
        UmeshuAudioConvertDesc {
            abi_version: 2,
            ..valid
        },
        UmeshuAudioConvertDesc {
            src_format: 0,
            ..valid
        },
        UmeshuAudioConvertDesc {
            src_format: 10,
            ..valid
        },
        UmeshuAudioConvertDesc {
            dst_format: 0,
            ..valid
        },
        UmeshuAudioConvertDesc {
            dst_format: 255,
            ..valid
        },
        UmeshuAudioConvertDesc {
            src_channels: 0,
            ..valid
        },
        UmeshuAudioConvertDesc {
            src_channels: 9,
            ..valid
        },
        UmeshuAudioConvertDesc {
            dst_channels: 9,
            ..valid
        },
        UmeshuAudioConvertDesc {
            src_planes: [0; 8],
            ..valid
        },
        UmeshuAudioConvertDesc { dst: 0, ..valid },
        missing_plane,
    ]
    .into_iter()
    .chain(
        [F::U8p, F::S16p, F::S32p, F::F32p, F::F64p].map(|f| UmeshuAudioConvertDesc {
            dst_format: f as u32,
            ..valid
        }),
    ) {
        // SAFETY: Each descriptor has a rejected field; live buffers back the valid fields.
        let rc = unsafe { umeshu_media_convert_audio(&desc) };
        assert_eq!(rc, invalid, "{desc:?}");
        assert_eq!(out, [0xa5; 2]);
    }
    for desc in [
        UmeshuAudioConvertDesc {
            dst_size: 1,
            ..valid
        },
        UmeshuAudioConvertDesc {
            frames: u32::MAX,
            dst_format: F::F64 as u32,
            ..valid
        },
    ] {
        // SAFETY: Capacity is rejected before either sample buffer is accessed.
        let rc = unsafe { umeshu_media_convert_audio(&desc) };
        assert_eq!(rc, MediaStatus::ErrBufferTooSmall.as_i32());
        assert_eq!(out, [0xa5; 2]);
    }
}
