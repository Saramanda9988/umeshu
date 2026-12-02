//! Allocation-free conversion of planar or interleaved PCM to interleaved PCM.

use core::mem::MaybeUninit;
use core::slice;

use crate::abi::{
    AudioSampleFormat, MediaStatus, UMESHU_MEDIA_ABI_VERSION, UmeshuAudioConvertDesc,
};

#[derive(Clone, Copy)]
enum Pcm {
    U8,
    S16,
    S24,
    S32,
    F32,
    F64,
}

impl Pcm {
    fn layout(id: u32) -> Option<(Self, bool)> {
        use AudioSampleFormat as F;
        Some(match F::from_u32(id)? {
            F::U8 => (Self::U8, false),
            F::S16 => (Self::S16, false),
            F::S24 => (Self::S24, false),
            F::S32 => (Self::S32, false),
            F::F32 => (Self::F32, false),
            F::F64 => (Self::F64, false),
            F::U8p => (Self::U8, true),
            F::S16p => (Self::S16, true),
            F::S32p => (Self::S32, true),
            F::F32p => (Self::F32, true),
            F::F64p => (Self::F64, true),
            F::Unknown => return None,
        })
    }

    const fn bytes(self) -> usize {
        match self {
            Self::U8 => 1,
            Self::S16 => 2,
            Self::S24 => 3,
            Self::S32 | Self::F32 => 4,
            Self::F64 => 8,
        }
    }

    fn read(self, bytes: &[u8]) -> f64 {
        // Input is exactly one sample. f64 represents every signed 32-bit code exactly.
        match self {
            Self::U8 => (f64::from(bytes[0]) - 128.0) / 128.0,
            Self::S16 => f64::from(i16::from_le_bytes(bytes.try_into().unwrap())) / 32768.0,
            Self::S24 => {
                let shifted = i32::from_le_bytes([0, bytes[0], bytes[1], bytes[2]]);
                f64::from(shifted) / 2147483648.0
            }
            Self::S32 => f64::from(i32::from_le_bytes(bytes.try_into().unwrap())) / 2147483648.0,
            Self::F32 => f64::from(f32::from_le_bytes(bytes.try_into().unwrap())),
            Self::F64 => f64::from_le_bytes(bytes.try_into().unwrap()),
        }
    }

    fn write(self, dst: &mut [MaybeUninit<u8>], sample: f64) {
        match self {
            Self::U8 => {
                dst[0].write((quantize(sample, 128) + 128) as u8);
            }
            Self::S16 => {
                dst.write_copy_of_slice(&(quantize(sample, 32768) as i16).to_le_bytes());
            }
            Self::S24 => {
                dst.write_copy_of_slice(&quantize(sample, 8388608).to_le_bytes()[..3]);
            }
            Self::S32 => {
                dst.write_copy_of_slice(&quantize(sample, 2147483648).to_le_bytes());
            }
            Self::F32 => {
                dst.write_copy_of_slice(&(sample as f32).to_le_bytes());
            }
            Self::F64 => {
                dst.write_copy_of_slice(&sample.to_le_bytes());
            }
        }
    }
}

// The signed range is asymmetric. Round to the nearest code and saturate the
// positive endpoint. Rust's float-to-integer cast converts NaN to digital silence.
fn quantize(sample: f64, scale: i64) -> i32 {
    let code = (sample.clamp(-1.0, 1.0) * scale as f64).round() as i64;
    code.min(scale - 1) as i32
}

fn map_channels(samples: &mut [f64; 8], src: usize, dst: usize) {
    // The first src slots hold the input frame, and the remaining slots hold silence.
    match (src, dst) {
        (1, 2..=8) => samples[1] = samples[0],
        (2..=8, 1) => samples[0] = samples[0] * 0.5 + samples[1] * 0.5,
        (3..=8, 2) => {
            let center = samples[2] * f64::from(core::f32::consts::FRAC_1_SQRT_2);
            for sample in &mut samples[..2] {
                *sample = (*sample + center).clamp(-1.0, 1.0);
            }
        }
        _ => {}
    }
}

/// Convert a decoded PCM frame using at most eight channels of stack storage.
///
/// # Safety
/// For a nonempty conversion, each used source plane must contain the declared samples.
/// The destination must be exclusively writable for the required byte count and
/// disjoint from the source planes. Sample addresses may be unaligned.
pub unsafe fn convert_audio_raw(desc: &UmeshuAudioConvertDesc) -> MediaStatus {
    let Some((src, planar)) = Pcm::layout(desc.src_format) else {
        return MediaStatus::ErrInvalid;
    };
    let Some((dst, false)) = Pcm::layout(desc.dst_format) else {
        return MediaStatus::ErrInvalid;
    };
    if desc.abi_version != UMESHU_MEDIA_ABI_VERSION
        || !(1..=8).contains(&desc.src_channels)
        || desc.dst_channels > 8
    {
        return MediaStatus::ErrInvalid;
    }
    if desc.frames == 0 {
        return MediaStatus::Ok;
    }

    let src_channels = desc.src_channels as usize;
    let dst_channels = if desc.dst_channels == 0 {
        src_channels
    } else {
        desc.dst_channels as usize
    };
    let plane_count = if planar { src_channels } else { 1 };
    let addresses = &desc.src_planes[..plane_count];
    if addresses.contains(&0) || desc.dst == 0 {
        return MediaStatus::ErrInvalid;
    }

    let dst_frame_bytes = dst_channels * dst.bytes();
    let required = u64::from(desc.frames) * dst_frame_bytes as u64;
    if required > u64::from(desc.dst_size) {
        return MediaStatus::ErrBufferTooSmall;
    }
    let src_frame_bytes = if planar {
        src.bytes()
    } else {
        src_channels * src.bytes()
    };
    let plane_bytes = u64::from(desc.frames) * src_frame_bytes as u64;
    if plane_bytes > isize::MAX as u64 || required > isize::MAX as u64 {
        return MediaStatus::ErrInvalid;
    }

    let mut planes: [&[u8]; 8] = [&[]; 8];
    for (slot, &address) in planes.iter_mut().zip(addresses) {
        let Ok(address) = usize::try_from(address) else {
            return MediaStatus::ErrInvalid;
        };
        // SAFETY: Caller supplies readable planes of the validated size.
        *slot = unsafe { slice::from_raw_parts(address as *const u8, plane_bytes as usize) };
    }
    let Ok(address) = usize::try_from(desc.dst) else {
        return MediaStatus::ErrInvalid;
    };
    // SAFETY: Caller supplies disjoint writable storage. Its initial contents may be uninitialized.
    let output =
        unsafe { slice::from_raw_parts_mut(address as *mut MaybeUninit<u8>, required as usize) };
    for (frame, out_frame) in output.chunks_exact_mut(dst_frame_bytes).enumerate() {
        let mut samples = [0.0; 8];
        for (channel, sample) in samples[..src_channels].iter_mut().enumerate() {
            let (plane, offset) = if planar {
                (planes[channel], frame * src_frame_bytes)
            } else {
                (planes[0], frame * src_frame_bytes + channel * src.bytes())
            };
            *sample = src.read(&plane[offset..offset + src.bytes()]);
        }
        map_channels(&mut samples, src_channels, dst_channels);
        for (output, sample) in out_frame.chunks_exact_mut(dst.bytes()).zip(samples) {
            dst.write(output, sample);
        }
    }
    MediaStatus::Ok
}

#[cfg(test)]
mod tests;
