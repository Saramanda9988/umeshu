//! Native DirectSound audio mixer, polyphase resampler, and normalizer (`libumeshu_audio.so`).
//!
//! Designed to be loaded via `dlopen()` inside the Wine game process on ARM64
//! Android, Linux, and macOS hosts:
//! - Zero external crate dependencies.
//! - Zero heap allocations on the mixing, resampling, and normalization hot paths.
//! - Zero signal handlers, zero background threads, and zero panic paths across FFI.

use core::ffi::c_void;
use core::mem::{align_of, size_of};

mod mix;
mod norm;
mod resample;
mod resample_tables;

/// Current C ABI version exposed by [`umeshu_audio_abi_version`].
pub const UMESHU_AUDIO_ABI_VERSION: u32 = 1;

/// Operation succeeded.
pub const UMESHU_AUDIO_OK: i32 = 0;
/// One or more arguments failed defensive validation.
pub const UMESHU_AUDIO_ERR_INVALID_ARG: i32 = -1;
/// Valid arguments requested an unsupported format or channel conversion.
pub const UMESHU_AUDIO_ERR_UNSUPPORTED: i32 = -2;
/// Descriptor `abi_version` did not match [`UMESHU_AUDIO_ABI_VERSION`].
pub const UMESHU_AUDIO_ERR_ABI_MISMATCH: i32 = -3;

/// Unsigned 8-bit PCM sample format (`[0, 255]`, silence at `128`).
pub const UMESHU_AUDIO_FMT_U8: u32 = 0;
/// Signed 16-bit little-endian PCM sample format.
pub const UMESHU_AUDIO_FMT_S16: u32 = 1;
/// Signed 24-bit little-endian packed PCM sample format.
pub const UMESHU_AUDIO_FMT_S24: u32 = 2;
/// Signed 32-bit little-endian PCM sample format.
pub const UMESHU_AUDIO_FMT_S32: u32 = 3;
/// IEEE-754 32-bit little-endian floating-point sample format.
pub const UMESHU_AUDIO_FMT_F32: u32 = 4;

/// Buffer wraps around `main_len` instead of stopping with silence.
pub const UMESHU_AUDIO_FLAG_LOOPING: u32 = 1 << 0;
/// Read leading frames from `committed_buf` before transitioning to `main_buf`.
pub const UMESHU_AUDIO_FLAG_USE_COMMITTED: u32 = 1 << 1;
/// Multiply each output channel `c` by `vols[c]` before accumulating into `dst_buf`.
pub const UMESHU_AUDIO_FLAG_APPLY_VOLUME: u32 = 1 << 2;
/// Buffer is audible; when clear, only `out_adv_samples` and `freq_acc_num` are updated.
pub const UMESHU_AUDIO_FLAG_AUDIBLE: u32 = 1 << 3;

/// Fixed-layout C11 descriptor for [`umeshu_audio_mix_buffer`].
///
/// Uses only fixed-width types and explicit padding so 32-bit WoW64 and 64-bit
/// ARM64 layouts are identical (136 bytes, 8-byte aligned).
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct UmeshuAudioMixDesc {
    /// Must equal [`UMESHU_AUDIO_ABI_VERSION`].
    pub abi_version: u32,
    /// Bitmask of `UMESHU_AUDIO_FLAG_*` flags.
    pub flags: u32,
    /// Input sample format (`UMESHU_AUDIO_FMT_*`).
    pub src_format: u32,
    /// Input channel count (`1..=8`).
    pub src_channels: u32,
    /// Byte stride between consecutive input frames (`>= src_channels * bytes_per_sample`).
    pub src_block_align: u32,
    /// Output channel count (`1..=8`).
    pub dst_channels: u32,
    /// Number of output frames to mix.
    pub frames: u32,
    /// Length in bytes of `committed_buf`.
    pub committed_len: u32,
    /// Starting byte offset in `committed_buf`.
    pub committed_mixpos: u32,
    /// Length in bytes of `main_buf`.
    pub main_len: u32,
    /// Starting byte offset in `main_buf`.
    pub sec_mixpos: u32,
    /// Explicit padding to keep 8-byte alignment for `committed_buf`.
    pub _pad0: u32,
    /// Pointer to committed source buffer (as `u64` for 32/64-bit ABI parity).
    pub committed_buf: u64,
    /// Pointer to main source buffer (as `u64` for 32/64-bit ABI parity).
    pub main_buf: u64,
    /// Pointer to interleaved `f32` destination accumulation buffer (4-byte aligned).
    pub dst_buf: u64,
    /// Resampling ratio numerator (secondary buffer sample rate, `> 0`).
    pub freq_adjust_num: i64,
    /// Resampling ratio denominator (primary buffer sample rate, `> 0`).
    pub freq_adjust_den: i64,
    /// In/out fractional phase accumulator numerator (`>= 0`).
    pub freq_acc_num: i64,
    /// Per-output-channel linear volume multipliers (used when `APPLY_VOLUME` is set).
    pub vols: [f32; 8],
    /// Output: number of source frames consumed by this mix call.
    pub out_adv_samples: u32,
    /// Explicit trailing padding to make struct size a multiple of 8 bytes.
    pub _pad1: u32,
}

const _: () = assert!(size_of::<UmeshuAudioMixDesc>() == 136);
const _: () = assert!(align_of::<UmeshuAudioMixDesc>() == 8);

/// Internal strongly-typed sample format.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum SampleFormat {
    U8,
    S16,
    S24,
    S32,
    F32,
}

impl SampleFormat {
    #[inline]
    pub(crate) const fn from_u32(value: u32) -> Option<Self> {
        match value {
            UMESHU_AUDIO_FMT_U8 => Some(Self::U8),
            UMESHU_AUDIO_FMT_S16 => Some(Self::S16),
            UMESHU_AUDIO_FMT_S24 => Some(Self::S24),
            UMESHU_AUDIO_FMT_S32 => Some(Self::S32),
            UMESHU_AUDIO_FMT_F32 => Some(Self::F32),
            _ => None,
        }
    }

    #[inline]
    pub(crate) const fn bytes_per_sample(self) -> usize {
        match self {
            Self::U8 => 1,
            Self::S16 => 2,
            Self::S24 => 3,
            Self::S32 | Self::F32 => 4,
        }
    }
}

/// Supported Wine DirectSound channel conversion topologies.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum ChannelMap {
    /// Direct 1:1 channel copy (`1..=8`).
    Identity(usize),
    /// Mono (`1`) broadcast to stereo (`2`).
    MonoToStereo,
    /// Mono (`1`) broadcast to quad (`4`).
    MonoToQuad,
    /// Mono (`1`) broadcast to 5.1 (`6`).
    MonoTo51,
    /// Multi-channel (`2..=8`) averaged to mono (`1`).
    DownmixMono(usize),
    /// Stereo (`2`) mapped to quad (`4`): L->(0,2), R->(1,3).
    StereoToQuad,
    /// Stereo (`2`) mapped to 5.1 (`6`): L->(0,4), R->(1,5), C/LFE muted.
    StereoTo51,
    /// Quad (`4`) downmixed to stereo (`2`): L=0.9*FL+0.1*BL, R=0.9*FR+0.1*BR.
    QuadToStereo,
    /// 5.1 (`6`) downmixed to stereo (`2`): L=FL+0.7*C+0.24*SL, R=FR+0.7*C+0.24*SR.
    Surround51ToStereo,
    /// 7.1 (`8`) downmixed to stereo (`2`): L=FL+0.7*C+0.24*SL+0.24*BL, R=FR+0.7*C+0.24*SR+0.24*BR.
    Surround71ToStereo,
}

impl ChannelMap {
    #[inline]
    pub(crate) const fn from_pair(src_channels: usize, dst_channels: usize) -> Option<Self> {
        if src_channels == dst_channels && src_channels >= 1 && src_channels <= 8 {
            return Some(Self::Identity(src_channels));
        }
        match (src_channels, dst_channels) {
            (1, 2) => Some(Self::MonoToStereo),
            (1, 4) => Some(Self::MonoToQuad),
            (1, 6) => Some(Self::MonoTo51),
            (2..=8, 1) => Some(Self::DownmixMono(src_channels)),
            (2, 4) => Some(Self::StereoToQuad),
            (2, 6) => Some(Self::StereoTo51),
            (4, 2) => Some(Self::QuadToStereo),
            (6, 2) => Some(Self::Surround51ToStereo),
            (8, 2) => Some(Self::Surround71ToStereo),
            _ => None,
        }
    }

    /// Map decoded source channels into `dst_frame`, applying per-channel `vols`
    /// when `apply_volume` is true, and accumulate (`+=`) into `dst_frame`.
    #[inline]
    pub(crate) fn mix_frame(
        self,
        src: &[f32; 8],
        dst: &mut [f32],
        apply_volume: bool,
        vols: &[f32; 8],
    ) {
        if apply_volume {
            match self {
                Self::Identity(n) => {
                    for c in 0..n {
                        dst[c] += src[c] * vols[c];
                    }
                }
                Self::MonoToStereo => {
                    let m = src[0];
                    dst[0] += m * vols[0];
                    dst[1] += m * vols[1];
                }
                Self::MonoToQuad => {
                    let m = src[0];
                    dst[0] += m * vols[0];
                    dst[1] += m * vols[1];
                    dst[2] += m * vols[2];
                    dst[3] += m * vols[3];
                }
                Self::MonoTo51 => {
                    let m = src[0];
                    for c in 0..6 {
                        dst[c] += m * vols[c];
                    }
                }
                Self::DownmixMono(src_n) => {
                    let mut sum = 0.0_f32;
                    for &s in &src[..src_n] {
                        sum += s;
                    }
                    dst[0] += (sum / (src_n as f32)) * vols[0];
                }
                Self::StereoToQuad => {
                    let l = src[0];
                    let r = src[1];
                    dst[0] += l * vols[0];
                    dst[1] += r * vols[1];
                    dst[2] += l * vols[2];
                    dst[3] += r * vols[3];
                }
                Self::StereoTo51 => {
                    let l = src[0];
                    let r = src[1];
                    dst[0] += l * vols[0];
                    dst[1] += r * vols[1];
                    dst[4] += l * vols[4];
                    dst[5] += r * vols[5];
                }
                Self::QuadToStereo => {
                    let l = 0.9 * src[0] + 0.1 * src[2];
                    let r = 0.9 * src[1] + 0.1 * src[3];
                    dst[0] += l * vols[0];
                    dst[1] += r * vols[1];
                }
                Self::Surround51ToStereo => {
                    let c = 0.7 * src[2];
                    let l = src[0] + c + 0.24 * src[4];
                    let r = src[1] + c + 0.24 * src[5];
                    dst[0] += l * vols[0];
                    dst[1] += r * vols[1];
                }
                Self::Surround71ToStereo => {
                    let c = 0.7 * src[2];
                    let l = src[0] + c + 0.24 * src[4] + 0.24 * src[6];
                    let r = src[1] + c + 0.24 * src[5] + 0.24 * src[7];
                    dst[0] += l * vols[0];
                    dst[1] += r * vols[1];
                }
            }
        } else {
            match self {
                Self::Identity(n) => {
                    for c in 0..n {
                        dst[c] += src[c];
                    }
                }
                Self::MonoToStereo => {
                    let m = src[0];
                    dst[0] += m;
                    dst[1] += m;
                }
                Self::MonoToQuad => {
                    let m = src[0];
                    dst[0] += m;
                    dst[1] += m;
                    dst[2] += m;
                    dst[3] += m;
                }
                Self::MonoTo51 => {
                    let m = src[0];
                    for slot in &mut dst[..6] {
                        *slot += m;
                    }
                }
                Self::DownmixMono(src_n) => {
                    let mut sum = 0.0_f32;
                    for &s in &src[..src_n] {
                        sum += s;
                    }
                    dst[0] += sum / (src_n as f32);
                }
                Self::StereoToQuad => {
                    let l = src[0];
                    let r = src[1];
                    dst[0] += l;
                    dst[1] += r;
                    dst[2] += l;
                    dst[3] += r;
                }
                Self::StereoTo51 => {
                    let l = src[0];
                    let r = src[1];
                    dst[0] += l;
                    dst[1] += r;
                    dst[4] += l;
                    dst[5] += r;
                }
                Self::QuadToStereo => {
                    dst[0] += 0.9 * src[0] + 0.1 * src[2];
                    dst[1] += 0.9 * src[1] + 0.1 * src[3];
                }
                Self::Surround51ToStereo => {
                    let c = 0.7 * src[2];
                    dst[0] += src[0] + c + 0.24 * src[4];
                    dst[1] += src[1] + c + 0.24 * src[5];
                }
                Self::Surround71ToStereo => {
                    let c = 0.7 * src[2];
                    dst[0] += src[0] + c + 0.24 * src[4] + 0.24 * src[6];
                    dst[1] += src[1] + c + 0.24 * src[5] + 0.24 * src[7];
                }
            }
        }
    }
}

/// Validated internal view over caller-provided buffers for a single mix call.
pub(crate) struct MixParams<'a> {
    pub(crate) committed: Option<&'a [u8]>,
    pub(crate) committed_mixpos: usize,
    pub(crate) main: &'a [u8],
    pub(crate) sec_mixpos: usize,
    pub(crate) dst: &'a mut [f32],
    pub(crate) frames: usize,
    pub(crate) format: SampleFormat,
    pub(crate) channel_map: ChannelMap,
    pub(crate) src_channels: usize,
    pub(crate) dst_channels: usize,
    pub(crate) src_block_align: usize,
    pub(crate) looping: bool,
    pub(crate) apply_volume: bool,
    pub(crate) vols: [f32; 8],
}

/// Decode `src_channels` interleaved samples from `frame` matching Wine's `dsound_convert.c`.
///
/// Caller guarantees `frame.len() >= src_channels * format.bytes_per_sample()` and `src_channels <= 8`.
#[inline]
pub(crate) fn decode_frame(format: SampleFormat, src_channels: usize, frame: &[u8]) -> [f32; 8] {
    let mut out = [0.0_f32; 8];
    match format {
        SampleFormat::U8 => {
            for (slot, &byte) in out.iter_mut().zip(frame.iter()).take(src_channels) {
                *slot = ((byte as i32) - 128) as f32 * (1.0 / 128.0);
            }
        }
        SampleFormat::S16 => {
            for (slot, chunk) in out.iter_mut().zip(frame.chunks_exact(2)).take(src_channels) {
                *slot = i16::from_le_bytes([chunk[0], chunk[1]]) as f32 * (1.0 / 32_768.0);
            }
        }
        SampleFormat::S24 => {
            for (slot, chunk) in out.iter_mut().zip(frame.chunks_exact(3)).take(src_channels) {
                let raw = ((chunk[0] as u32) << 8)
                    | ((chunk[1] as u32) << 16)
                    | ((chunk[2] as u32) << 24);
                *slot = (raw as i32) as f32 * (1.0 / 2_147_483_648.0);
            }
        }
        SampleFormat::S32 => {
            for (slot, chunk) in out.iter_mut().zip(frame.chunks_exact(4)).take(src_channels) {
                *slot = i32::from_le_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]) as f32
                    * (1.0 / 2_147_483_648.0);
            }
        }
        SampleFormat::F32 => {
            for (slot, chunk) in out.iter_mut().zip(frame.chunks_exact(4)).take(src_channels) {
                *slot = f32::from_le_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]);
            }
        }
    }
    out
}

/// Convert a `u64` C address to `usize`, returning `None` if zero or out of range.
#[inline]
fn addr_to_usize(addr: u64) -> Option<usize> {
    if addr == 0 {
        return None;
    }
    usize::try_from(addr).ok()
}

/// Return the C ABI version implemented by this shared library.
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_audio_abi_version() -> u32 {
    UMESHU_AUDIO_ABI_VERSION
}

/// Mix (and optionally resample) a DirectSound secondary buffer into an interleaved `f32` buffer.
///
/// # Safety
/// - `desc` must either be null (returns [`UMESHU_AUDIO_ERR_INVALID_ARG`]) or point
///   to a valid, properly aligned, writable [`UmeshuAudioMixDesc`].
/// - When `desc.frames > 0` and [`UMESHU_AUDIO_FLAG_AUDIBLE`] is set:
///   - `desc.main_buf` must point to at least `desc.main_len` readable bytes.
///   - `desc.dst_buf` must be 4-byte aligned and point to at least
///     `desc.frames * desc.dst_channels` writable `f32` elements, non-overlapping
///     with `main_buf` and `committed_buf`.
///   - If [`UMESHU_AUDIO_FLAG_USE_COMMITTED`] is set, `desc.committed_buf` must
///     point to at least `desc.committed_len` readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_audio_mix_buffer(desc: *mut UmeshuAudioMixDesc) -> i32 {
    if desc.is_null() || !(desc as usize).is_multiple_of(align_of::<UmeshuAudioMixDesc>()) {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    }

    // SAFETY: Caller guarantees `desc` points to a valid, aligned `UmeshuAudioMixDesc`.
    let desc = unsafe { &mut *desc };

    if desc.abi_version != UMESHU_AUDIO_ABI_VERSION {
        return UMESHU_AUDIO_ERR_ABI_MISMATCH;
    }

    let Some(format) = SampleFormat::from_u32(desc.src_format) else {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    };

    let src_channels = desc.src_channels as usize;
    let dst_channels = desc.dst_channels as usize;
    if !(1..=8).contains(&src_channels) || !(1..=8).contains(&dst_channels) {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    }

    let min_block_align = src_channels * format.bytes_per_sample();
    let src_block_align = desc.src_block_align as usize;
    if src_block_align < min_block_align {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    }

    let Some(channel_map) = ChannelMap::from_pair(src_channels, dst_channels) else {
        return UMESHU_AUDIO_ERR_UNSUPPORTED;
    };

    if desc.freq_adjust_num <= 0 || desc.freq_adjust_den <= 0 || desc.freq_acc_num < 0 {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    }

    let use_committed = (desc.flags & UMESHU_AUDIO_FLAG_USE_COMMITTED) != 0;
    let looping = (desc.flags & UMESHU_AUDIO_FLAG_LOOPING) != 0;
    let apply_volume = (desc.flags & UMESHU_AUDIO_FLAG_APPLY_VOLUME) != 0;
    let audible = (desc.flags & UMESHU_AUDIO_FLAG_AUDIBLE) != 0;

    let Some(main_addr) = addr_to_usize(desc.main_buf) else {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    };
    let Some(dst_addr) = addr_to_usize(desc.dst_buf) else {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    };
    if !dst_addr.is_multiple_of(align_of::<f32>()) {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    }

    let committed_addr = if use_committed {
        if desc.committed_len == 0 {
            return UMESHU_AUDIO_ERR_INVALID_ARG;
        }
        let Some(addr) = addr_to_usize(desc.committed_buf) else {
            return UMESHU_AUDIO_ERR_INVALID_ARG;
        };
        Some(addr)
    } else {
        None
    };

    if desc.frames == 0 {
        desc.out_adv_samples = 0;
        return UMESHU_AUDIO_OK;
    }

    if desc.main_len == 0 {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    }

    // Exact Wine sample-advance and accumulator computation.
    let (adv, new_freq_acc_num) = if desc.freq_adjust_num == desc.freq_adjust_den {
        (desc.frames, desc.freq_acc_num)
    } else {
        let den = desc.freq_adjust_den as i128;
        let end = (desc.freq_acc_num as i128)
            + (desc.frames as i128) * (desc.freq_adjust_num as i128);
        let Ok(adv_u32) = u32::try_from(end / den) else {
            return UMESHU_AUDIO_ERR_INVALID_ARG;
        };
        (adv_u32, (end % den) as i64)
    };

    // Silent fast path: advance cursors without touching any sample buffers.
    if !audible {
        desc.out_adv_samples = adv;
        desc.freq_acc_num = new_freq_acc_num;
        return UMESHU_AUDIO_OK;
    }

    let frames = desc.frames as usize;
    let main_len = desc.main_len as usize;
    if main_len > isize::MAX as usize {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    }
    let Some(dst_samples) = frames.checked_mul(dst_channels) else {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    };
    let Some(dst_bytes) = dst_samples.checked_mul(size_of::<f32>()) else {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    };
    if dst_bytes > isize::MAX as usize {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    }

    let committed_slice = if let Some(addr) = committed_addr {
        let committed_len = desc.committed_len as usize;
        if committed_len > isize::MAX as usize {
            return UMESHU_AUDIO_ERR_INVALID_ARG;
        }
        // SAFETY: Caller guarantees `committed_buf` is valid for `committed_len` readable bytes.
        Some(unsafe { core::slice::from_raw_parts(addr as *const u8, committed_len) })
    } else {
        None
    };

    // SAFETY: Caller guarantees `main_buf` is valid for `main_len` readable bytes.
    let main_slice = unsafe { core::slice::from_raw_parts(main_addr as *const u8, main_len) };
    // SAFETY: Caller guarantees `dst_buf` is 4-byte aligned, non-overlapping, and valid
    // for `dst_samples` writable `f32` elements.
    let dst_slice = unsafe { core::slice::from_raw_parts_mut(dst_addr as *mut f32, dst_samples) };

    let vols = if apply_volume { desc.vols } else { [1.0; 8] };

    let mut params = MixParams {
        committed: committed_slice,
        committed_mixpos: desc.committed_mixpos as usize,
        main: main_slice,
        sec_mixpos: desc.sec_mixpos as usize,
        dst: dst_slice,
        frames,
        format,
        channel_map,
        src_channels,
        dst_channels,
        src_block_align,
        looping,
        apply_volume,
        vols,
    };

    if desc.freq_adjust_num == desc.freq_adjust_den {
        mix::mix_noresample(&mut params);
    } else {
        resample::mix_resample(
            &mut params,
            desc.freq_adjust_num,
            desc.freq_adjust_den,
            desc.freq_acc_num,
        );
    }

    desc.out_adv_samples = adv;
    desc.freq_acc_num = new_freq_acc_num;
    UMESHU_AUDIO_OK
}

/// Normalize `samples` IEEE-754 `f32` samples from `src` into `dst` in `dst_format`.
///
/// # Safety
/// - `src` must be non-null, 4-byte aligned, and readable for `samples` `f32` values
///   when `samples > 0`.
/// - `dst` must be non-null, non-overlapping with `src`, and writable for
///   `samples * bytes_per_sample(dst_format)` bytes when `samples > 0`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_audio_norm_f32(
    src: *const f32,
    dst: *mut c_void,
    samples: u32,
    dst_format: u32,
) -> i32 {
    let Some(format) = SampleFormat::from_u32(dst_format) else {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    };
    if src.is_null() || dst.is_null() || !(src as usize).is_multiple_of(align_of::<f32>()) {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    }
    if samples == 0 {
        return UMESHU_AUDIO_OK;
    }

    let count = samples as usize;
    let Some(src_bytes) = count.checked_mul(size_of::<f32>()) else {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    };
    let Some(dst_bytes) = count.checked_mul(format.bytes_per_sample()) else {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    };
    if src_bytes > isize::MAX as usize || dst_bytes > isize::MAX as usize {
        return UMESHU_AUDIO_ERR_INVALID_ARG;
    }

    // SAFETY: Caller guarantees `src` is 4-byte aligned and valid for `count` readable floats.
    let src_slice = unsafe { core::slice::from_raw_parts(src, count) };
    // SAFETY: Caller guarantees `dst` is non-overlapping and valid for `dst_bytes` writable bytes.
    let dst_slice = unsafe { core::slice::from_raw_parts_mut(dst.cast::<u8>(), dst_bytes) };

    norm::norm_f32_to_bytes(src_slice, dst_slice, format);
    UMESHU_AUDIO_OK
}

#[cfg(test)]
mod tests {
    use super::*;

    fn make_desc(
        src: &[u8],
        dst: &mut [f32],
        src_format: u32,
        src_channels: u32,
        dst_channels: u32,
        frames: u32,
    ) -> UmeshuAudioMixDesc {
        let bps = SampleFormat::from_u32(src_format)
            .map(SampleFormat::bytes_per_sample)
            .unwrap_or(2) as u32;
        UmeshuAudioMixDesc {
            abi_version: UMESHU_AUDIO_ABI_VERSION,
            flags: UMESHU_AUDIO_FLAG_AUDIBLE,
            src_format,
            src_channels,
            src_block_align: src_channels * bps,
            dst_channels,
            frames,
            committed_len: 0,
            committed_mixpos: 0,
            main_len: src.len() as u32,
            sec_mixpos: 0,
            _pad0: 0,
            committed_buf: 0,
            main_buf: src.as_ptr() as u64,
            dst_buf: dst.as_mut_ptr() as u64,
            freq_adjust_num: 48_000,
            freq_adjust_den: 48_000,
            freq_acc_num: 0,
            vols: [1.0; 8],
            out_adv_samples: 0,
            _pad1: 0,
        }
    }

    fn call_mix(desc: &mut UmeshuAudioMixDesc) -> i32 {
        // SAFETY: `desc` points to a valid local descriptor with valid backing slices.
        unsafe { umeshu_audio_mix_buffer(desc as *mut UmeshuAudioMixDesc) }
    }

    #[test]
    fn abi_version_returns_v1() {
        assert_eq!(umeshu_audio_abi_version(), 1);
    }

    #[test]
    fn decodes_all_five_sample_formats_matching_wine() {
        // U8: 0 -> -1.0, 128 -> 0.0, 255 -> 127/128
        let u8_buf = [0u8, 128, 255];
        let mut dst = [0.0_f32; 3];
        let mut desc = make_desc(&u8_buf, &mut dst, UMESHU_AUDIO_FMT_U8, 1, 1, 3);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(desc.out_adv_samples, 3);
        assert_eq!(dst, [-1.0, 0.0, 127.0 / 128.0]);

        // S16: -32768 -> -1.0, 0 -> 0.0, 32767 -> 32767/32768
        let mut s16_buf = Vec::new();
        for v in [i16::MIN, 0, i16::MAX] {
            s16_buf.extend_from_slice(&v.to_le_bytes());
        }
        let mut dst = [0.0_f32; 3];
        let mut desc = make_desc(&s16_buf, &mut dst, UMESHU_AUDIO_FMT_S16, 1, 1, 3);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [-1.0, 0.0, 32_767.0 / 32_768.0]);

        // S24: -8388608 -> -1.0, 0 -> 0.0, 8388607 -> 8388607/8388608
        let s24_buf = [0x00u8, 0x00, 0x80, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x7F];
        let mut dst = [0.0_f32; 3];
        let mut desc = make_desc(&s24_buf, &mut dst, UMESHU_AUDIO_FMT_S24, 1, 1, 3);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [-1.0, 0.0, 8_388_607.0 / 8_388_608.0]);

        // S32: i32::MIN -> -1.0, 0 -> 0.0, 1<<30 -> 0.5
        let mut s32_buf = Vec::new();
        for v in [i32::MIN, 0, 1i32 << 30] {
            s32_buf.extend_from_slice(&v.to_le_bytes());
        }
        let mut dst = [0.0_f32; 3];
        let mut desc = make_desc(&s32_buf, &mut dst, UMESHU_AUDIO_FMT_S32, 1, 1, 3);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [-1.0, 0.0, 0.5]);

        // F32: exact passthrough + accumulation
        let mut f32_buf = Vec::new();
        for v in [-0.75_f32, 0.25, 1.5] {
            f32_buf.extend_from_slice(&v.to_le_bytes());
        }
        let mut dst = [0.5_f32, -0.25, 0.0];
        let mut desc = make_desc(&f32_buf, &mut dst, UMESHU_AUDIO_FMT_F32, 1, 1, 3);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [-0.25, 0.0, 1.5]);
    }

    #[test]
    fn fast_paths_s16_and_f32_with_and_without_volume() {
        // S16 2->2 with volume
        let mut s16_stereo = Vec::new();
        for v in [16_384i16, -16_384, 8_192, -8_192] {
            s16_stereo.extend_from_slice(&v.to_le_bytes());
        }
        let mut dst = [0.1_f32, 0.2, 0.3, 0.4];
        let mut desc = make_desc(&s16_stereo, &mut dst, UMESHU_AUDIO_FMT_S16, 2, 2, 2);
        desc.flags |= UMESHU_AUDIO_FLAG_APPLY_VOLUME;
        desc.vols[0] = 0.5;
        desc.vols[1] = 0.25;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert!((dst[0] - (0.1 + 0.5 * 0.5)).abs() < 1e-6);
        assert!((dst[1] - (0.2 - 0.5 * 0.25)).abs() < 1e-6);
        assert!((dst[2] - (0.3 + 0.25 * 0.5)).abs() < 1e-6);
        assert!((dst[3] - (0.4 - 0.25 * 0.25)).abs() < 1e-6);

        // S16 1->2 without volume (must ignore desc.vols even if 0.0)
        let mut s16_mono = Vec::new();
        for v in [16_384i16, -8_192] {
            s16_mono.extend_from_slice(&v.to_le_bytes());
        }
        let mut dst = [0.0_f32; 4];
        let mut desc = make_desc(&s16_mono, &mut dst, UMESHU_AUDIO_FMT_S16, 1, 2, 2);
        desc.vols = [0.0; 8];
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [0.5, 0.5, -0.25, -0.25]);

        // F32 2->2 with and without volume
        let mut f32_stereo = Vec::new();
        for v in [0.5_f32, -0.4, 0.2, 0.8] {
            f32_stereo.extend_from_slice(&v.to_le_bytes());
        }
        let mut dst = [0.0_f32; 4];
        let mut desc = make_desc(&f32_stereo, &mut dst, UMESHU_AUDIO_FMT_F32, 2, 2, 2);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [0.5, -0.4, 0.2, 0.8]);

        desc.flags |= UMESHU_AUDIO_FLAG_APPLY_VOLUME;
        desc.vols[0] = 0.5;
        desc.vols[1] = 0.25;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert!((dst[0] - 0.75).abs() < 1e-6);
        assert!((dst[1] - -0.5).abs() < 1e-6);
        assert!((dst[2] - 0.3).abs() < 1e-6);
        assert!((dst[3] - 1.0).abs() < 1e-6);
    }

    #[test]
    fn all_wine_channel_mappings_match_exact_coefficients() {
        let f32_bytes = |vals: &[f32]| -> Vec<u8> {
            let mut out = Vec::with_capacity(vals.len() * 4);
            for v in vals {
                out.extend_from_slice(&v.to_le_bytes());
            }
            out
        };

        // 1 -> 2, 1 -> 4, 1 -> 6
        let mono = f32_bytes(&[0.5]);
        for dst_ch in [2u32, 4, 6] {
            let mut dst = vec![0.0_f32; dst_ch as usize];
            let mut desc = make_desc(&mono, &mut dst, UMESHU_AUDIO_FMT_F32, 1, dst_ch, 1);
            assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
            assert_eq!(dst, vec![0.5; dst_ch as usize]);
        }

        // N -> 1 (average)
        let quad = f32_bytes(&[0.2, 0.4, 0.6, 0.8]);
        let mut dst = [0.0_f32; 1];
        let mut desc = make_desc(&quad, &mut dst, UMESHU_AUDIO_FMT_F32, 4, 1, 1);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert!((dst[0] - 0.5).abs() < 1e-6);

        // 2 -> 4: L -> (0, 2), R -> (1, 3)
        let stereo = f32_bytes(&[0.25, -0.75]);
        let mut dst = [0.0_f32; 4];
        let mut desc = make_desc(&stereo, &mut dst, UMESHU_AUDIO_FMT_F32, 2, 4, 1);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [0.25, -0.75, 0.25, -0.75]);

        // 2 -> 6: L -> (0, 4), R -> (1, 5), ch 2/3 untouched (0 added)
        let mut dst = [0.0_f32, 0.0, 0.125, -0.125, 0.0, 0.0];
        let mut desc = make_desc(&stereo, &mut dst, UMESHU_AUDIO_FMT_F32, 2, 6, 1);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [0.25, -0.75, 0.125, -0.125, 0.25, -0.75]);

        // 4 -> 2 (quad): L = 0.9*FL + 0.1*BL, R = 0.9*FR + 0.1*BR
        let mut dst = [0.0_f32; 2];
        let mut desc = make_desc(&quad, &mut dst, UMESHU_AUDIO_FMT_F32, 4, 2, 1);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert!((dst[0] - (0.9 * 0.2 + 0.1 * 0.6)).abs() < 1e-6);
        assert!((dst[1] - (0.9 * 0.4 + 0.1 * 0.8)).abs() < 1e-6);

        // 6 -> 2 (5.1): L = FL + 0.7*C + 0.24*SL, R = FR + 0.7*C + 0.24*SR, LFE ignored
        let s51 = f32_bytes(&[0.1, 0.2, 0.3, 99.0, 0.5, 0.6]);
        let mut dst = [0.0_f32; 2];
        let mut desc = make_desc(&s51, &mut dst, UMESHU_AUDIO_FMT_F32, 6, 2, 1);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert!((dst[0] - (0.1 + 0.7 * 0.3 + 0.24 * 0.5)).abs() < 1e-6);
        assert!((dst[1] - (0.2 + 0.7 * 0.3 + 0.24 * 0.6)).abs() < 1e-6);

        // 8 -> 2 (7.1): L = FL + 0.7*C + 0.24*SL + 0.24*BL, R = FR + 0.7*C + 0.24*SR + 0.24*BR
        let s71 = f32_bytes(&[0.1, 0.2, 0.3, 99.0, 0.5, 0.6, 0.7, 0.8]);
        let mut dst = [0.0_f32; 2];
        let mut desc = make_desc(&s71, &mut dst, UMESHU_AUDIO_FMT_F32, 8, 2, 1);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert!((dst[0] - (0.1 + 0.7 * 0.3 + 0.24 * 0.5 + 0.24 * 0.7)).abs() < 1e-6);
        assert!((dst[1] - (0.2 + 0.7 * 0.3 + 0.24 * 0.6 + 0.24 * 0.8)).abs() < 1e-6);

        // Identity 6 -> 6
        let mut dst = [0.0_f32; 6];
        let mut desc = make_desc(&s51, &mut dst, UMESHU_AUDIO_FMT_F32, 6, 6, 1);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [0.1, 0.2, 0.3, 99.0, 0.5, 0.6]);

        // Unsupported channel pair (5 -> 3) returns -2
        let s5 = f32_bytes(&[0.0; 5]);
        let mut dst = [0.0_f32; 3];
        let mut desc = make_desc(&s5, &mut dst, UMESHU_AUDIO_FMT_F32, 5, 3, 1);
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_UNSUPPORTED);
    }

    #[test]
    fn looping_wraparound_and_non_looping_zero_tail() {
        let mut src = Vec::new();
        for v in [1.0_f32, 2.0, 3.0, 4.0] {
            src.extend_from_slice(&v.to_le_bytes());
        }

        // Looping: start at frame 2, mix 7 frames -> [3, 4, 1, 2, 3, 4, 1]
        let mut dst = [0.0_f32; 7];
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_F32, 1, 1, 7);
        desc.flags |= UMESHU_AUDIO_FLAG_LOOPING;
        desc.sec_mixpos = 8;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [3.0, 4.0, 1.0, 2.0, 3.0, 4.0, 1.0]);

        // Non-looping: start at frame 2, mix 5 frames -> [3, 4, 0, 0, 0] added to 0.5
        let mut dst = [0.5_f32; 5];
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_F32, 1, 1, 5);
        desc.sec_mixpos = 8;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [3.5, 4.5, 0.5, 0.5, 0.5]);
    }

    #[test]
    fn committed_buffer_transitions_seamlessly_to_main() {
        let mut committed = Vec::new();
        for v in [10.0_f32, 20.0, 30.0, 40.0] {
            committed.extend_from_slice(&v.to_le_bytes());
        }
        let mut main = Vec::new();
        for v in [1.0_f32, 2.0, 3.0, 4.0, 5.0, 6.0] {
            main.extend_from_slice(&v.to_le_bytes());
        }

        // Start at offset 8 (frame 2 of committed, frame 2 of main):
        // frames 0..2 come from committed[2..4] = [30, 40],
        // frames 2..4 come from main[2+2 .. 2+4] = main[4..6] = [5, 6] (Wine lockstep semantics!).
        let mut dst = [0.0_f32; 4];
        let mut desc = make_desc(&main, &mut dst, UMESHU_AUDIO_FMT_F32, 1, 1, 4);
        desc.flags |= UMESHU_AUDIO_FLAG_USE_COMMITTED;
        desc.committed_buf = committed.as_ptr() as u64;
        desc.committed_len = committed.len() as u32;
        desc.committed_mixpos = 8;
        desc.sec_mixpos = 8;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(dst, [30.0, 40.0, 5.0, 6.0]);
    }

    #[test]
    fn silent_fast_path_advances_without_touching_buffers() {
        let src = [0u8; 4];
        let mut dst = [1.25_f32; 16];
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_F32, 1, 1, 480);
        desc.flags = 0; // AUDIBLE cleared
        desc.freq_adjust_num = 44_100;
        desc.freq_adjust_den = 48_000;
        desc.freq_acc_num = 12_345;
        // Even with tiny dst (16 floats < 480 frames), silent path must not touch dst!
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        let expected_end = 12_345i128 + 480i128 * 44_100i128;
        assert_eq!(desc.out_adv_samples, (expected_end / 48_000) as u32);
        assert_eq!(desc.freq_acc_num, (expected_end % 48_000) as i64);
        assert_eq!(dst, [1.25_f32; 16]);
    }

    #[test]
    fn resample_dc_preservation_sine_fidelity_and_wine_accumulator() {
        let cases: &[(i64, i64, usize, f64)] = &[
            (44_100, 48_000, 480, 1000.0),
            (22_050, 48_000, 480, 800.0),
            (48_000, 44_100, 441, 1000.0),
            (96_000, 48_000, 480, 1000.0),
            (192_000, 48_000, 240, 440.0), // steep downsample fallback (num > 2 * den)
        ];

        for &(src_rate, dst_rate, out_frames, tone_hz) in cases {
            let src_frames = ((out_frames as i128 * src_rate as i128) / dst_rate as i128 + 64) as usize;

            // 1. DC preservation across entire output buffer
            let mut dc_src = Vec::with_capacity(src_frames * 8);
            for _ in 0..src_frames {
                dc_src.extend_from_slice(&0.5_f32.to_le_bytes());
                dc_src.extend_from_slice(&(-0.25_f32).to_le_bytes());
            }
            let mut dc_dst = vec![0.0_f32; out_frames * 2];
            let mut desc = make_desc(
                &dc_src,
                &mut dc_dst,
                UMESHU_AUDIO_FMT_F32,
                2,
                2,
                out_frames as u32,
            );
            desc.freq_adjust_num = src_rate;
            desc.freq_adjust_den = dst_rate;
            desc.freq_acc_num = 137;
            assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);

            // Exact Wine accumulator & advance check
            let expected_end = 137i128 + (out_frames as i128) * (src_rate as i128);
            assert_eq!(desc.out_adv_samples, (expected_end / (dst_rate as i128)) as u32);
            assert_eq!(desc.freq_acc_num, (expected_end % (dst_rate as i128)) as i64);

            for i in 0..out_frames {
                assert!(
                    (dc_dst[i * 2] - 0.5).abs() < 1e-5,
                    "DC L drift at {src_rate}->{dst_rate} frame {i}: {}",
                    dc_dst[i * 2]
                );
                assert!(
                    (dc_dst[i * 2 + 1] - (-0.25)).abs() < 1e-5,
                    "DC R drift at {src_rate}->{dst_rate} frame {i}: {}",
                    dc_dst[i * 2 + 1]
                );
            }

            // 2. Sine-wave fidelity check (interior away from start/end edges)
            let mut sine_src = Vec::with_capacity(src_frames * 4);
            for n in 0..src_frames {
                let sample =
                    (2.0 * std::f64::consts::PI * tone_hz * (n as f64) / (src_rate as f64)).sin()
                        as f32;
                sine_src.extend_from_slice(&sample.to_le_bytes());
            }
            let mut sine_dst = vec![0.0_f32; out_frames];
            let mut desc = make_desc(
                &sine_src,
                &mut sine_dst,
                UMESHU_AUDIO_FMT_F32,
                1,
                1,
                out_frames as u32,
            );
            desc.freq_adjust_num = src_rate;
            desc.freq_adjust_den = dst_rate;
            assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);

            let max_err_tol = if src_rate > 2 * dst_rate { 1e-3 } else { 3e-3 };
            let mut max_err = 0.0_f32;
            for (i, &actual) in sine_dst.iter().enumerate().take(out_frames - 16).skip(16) {
                let t = (i as f64) * (src_rate as f64) / (dst_rate as f64);
                let expected =
                    (2.0 * std::f64::consts::PI * tone_hz * t / (src_rate as f64)).sin() as f32;
                max_err = max_err.max((actual - expected).abs());
            }
            assert!(
                max_err < max_err_tol,
                "sine fidelity failed for {src_rate}->{dst_rate}: max_err={max_err} >= {max_err_tol}"
            );
        }
    }

    #[test]
    fn chunked_resampling_matches_single_shot() {
        let src_rate = 44_100i64;
        let dst_rate = 48_000i64;
        let total_out = 960usize;
        let src_frames = 1024usize;

        let mut src = Vec::with_capacity(src_frames * 4);
        for n in 0..src_frames {
            let s = (2.0 * std::f64::consts::PI * 660.0 * (n as f64) / (src_rate as f64)).sin()
                as f32;
            src.extend_from_slice(&s.to_le_bytes());
        }

        // Single shot
        let mut single_dst = vec![0.0_f32; total_out];
        let mut single_desc = make_desc(
            &src,
            &mut single_dst,
            UMESHU_AUDIO_FMT_F32,
            1,
            1,
            total_out as u32,
        );
        single_desc.freq_adjust_num = src_rate;
        single_desc.freq_adjust_den = dst_rate;
        assert_eq!(call_mix(&mut single_desc), UMESHU_AUDIO_OK);

        // Two chunks of 480 frames each
        let mut chunked_dst = vec![0.0_f32; total_out];
        let mut sec_mixpos = 0u32;
        let mut freq_acc = 0i64;
        for chunk in 0..2 {
            let slice = &mut chunked_dst[chunk * 480..(chunk + 1) * 480];
            let mut desc = make_desc(&src, slice, UMESHU_AUDIO_FMT_F32, 1, 1, 480);
            desc.freq_adjust_num = src_rate;
            desc.freq_adjust_den = dst_rate;
            desc.sec_mixpos = sec_mixpos;
            desc.freq_acc_num = freq_acc;
            assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
            sec_mixpos += desc.out_adv_samples * desc.src_block_align;
            freq_acc = desc.freq_acc_num;
        }
        assert_eq!(freq_acc, single_desc.freq_acc_num);

        for i in 0..total_out {
            assert!(
                (single_dst[i] - chunked_dst[i]).abs() < 1e-6,
                "chunk discontinuity at frame {i}: single={} chunked={}",
                single_dst[i],
                chunked_dst[i]
            );
        }
    }

    #[test]
    fn resample_looping_and_committed_boundary_safety() {
        // Looping sine wave whose period divides buffer length exactly
        let src_frames = 64usize;
        let mut main = Vec::with_capacity(src_frames * 4);
        for n in 0..src_frames {
            let s = (2.0 * std::f64::consts::PI * (n as f64) / (src_frames as f64)).sin() as f32;
            main.extend_from_slice(&s.to_le_bytes());
        }
        let mut dst = vec![0.0_f32; 200];
        let mut desc = make_desc(&main, &mut dst, UMESHU_AUDIO_FMT_F32, 1, 1, 200);
        desc.flags |= UMESHU_AUDIO_FLAG_LOOPING;
        desc.freq_adjust_num = 44_100;
        desc.freq_adjust_den = 48_000;
        desc.sec_mixpos = 60 * 4;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        for (i, &val) in dst.iter().enumerate() {
            let t = 60.0 + (i as f64) * 44_100.0 / 48_000.0;
            let expected = (2.0 * std::f64::consts::PI * t / (src_frames as f64)).sin() as f32;
            assert!(
                (val - expected).abs() < 1.5e-3,
                "looping resample error at frame {i}: got {val}, expected {expected}"
            );
        }

        // Committed buffer + resampling transition
        let mut committed = Vec::new();
        for _ in 0..8 {
            committed.extend_from_slice(&0.5_f32.to_le_bytes());
        }
        let mut main_dc = Vec::new();
        for _ in 0..32 {
            main_dc.extend_from_slice(&0.5_f32.to_le_bytes());
        }
        let mut dst = vec![0.0_f32; 20];
        let mut desc = make_desc(&main_dc, &mut dst, UMESHU_AUDIO_FMT_F32, 1, 1, 20);
        desc.flags |= UMESHU_AUDIO_FLAG_USE_COMMITTED;
        desc.committed_buf = committed.as_ptr() as u64;
        desc.committed_len = committed.len() as u32;
        desc.freq_adjust_num = 44_100;
        desc.freq_adjust_den = 48_000;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        for (i, &val) in dst.iter().enumerate() {
            assert!(
                (val - 0.5).abs() < 1e-5,
                "committed resample DC error at {i}: {val}"
            );
        }
    }

    #[test]
    fn invalid_arguments_fail_safely_without_panicking() {
        // Null desc
        assert_eq!(
            // SAFETY: Explicitly testing null pointer guard.
            unsafe { umeshu_audio_mix_buffer(core::ptr::null_mut()) },
            UMESHU_AUDIO_ERR_INVALID_ARG
        );

        let src = [0u8; 16];
        let mut dst = [0.0_f32; 16];

        // Wrong ABI version
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_S16, 2, 2, 4);
        desc.abi_version = 99;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_ABI_MISMATCH);

        // Invalid format
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_S16, 2, 2, 4);
        desc.src_format = 5;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);

        // Invalid channel counts
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_S16, 2, 2, 4);
        desc.src_channels = 0;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);
        desc.src_channels = 9;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);
        desc.src_channels = 2;
        desc.dst_channels = 0;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);

        // Block align too small
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_S16, 2, 2, 4);
        desc.src_block_align = 3;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);

        // Non-positive frequency ratio or negative accumulator
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_S16, 2, 2, 4);
        desc.freq_adjust_num = 0;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);
        desc.freq_adjust_num = 48_000;
        desc.freq_adjust_den = -1;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);
        desc.freq_adjust_den = 48_000;
        desc.freq_acc_num = -1;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);

        // Null buffers / missing committed buffer
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_S16, 2, 2, 4);
        desc.main_buf = 0;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);
        desc.main_buf = src.as_ptr() as u64;
        desc.dst_buf = 0;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);
        desc.dst_buf = dst.as_mut_ptr() as u64;
        desc.flags |= UMESHU_AUDIO_FLAG_USE_COMMITTED;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);

        // frames == 0 succeeds and sets out_adv_samples = 0 even if main_len == 0
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_S16, 2, 2, 0);
        desc.main_len = 0;
        desc.out_adv_samples = 123;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);
        assert_eq!(desc.out_adv_samples, 0);

        // main_len == 0 with frames > 0 fails
        desc.frames = 1;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_ERR_INVALID_ARG);

        // norm_f32 invalid arguments
        let samples = [0.0_f32; 4];
        let mut out_bytes = [0u8; 16];
        // SAFETY: Explicitly testing invalid arguments to FFI entry point.
        unsafe {
            assert_eq!(
                umeshu_audio_norm_f32(core::ptr::null(), out_bytes.as_mut_ptr().cast(), 4, 1),
                UMESHU_AUDIO_ERR_INVALID_ARG
            );
            assert_eq!(
                umeshu_audio_norm_f32(samples.as_ptr(), core::ptr::null_mut(), 4, 1),
                UMESHU_AUDIO_ERR_INVALID_ARG
            );
            assert_eq!(
                umeshu_audio_norm_f32(samples.as_ptr(), out_bytes.as_mut_ptr().cast(), 4, 99),
                UMESHU_AUDIO_ERR_INVALID_ARG
            );
            assert_eq!(
                umeshu_audio_norm_f32(samples.as_ptr(), out_bytes.as_mut_ptr().cast(), 0, 1),
                UMESHU_AUDIO_OK
            );
        }
        // norm_f32 FFI end-to-end check across U8/S16/S24/S32
        let norm_in = [-1.5_f32, -1.0, 0.0, 0.5, 1.5];
        let mut out_u8 = [0u8; 5];
        let mut out_s16 = [0u8; 10];
        let mut out_s24 = [0u8; 15];
        let mut out_s32 = [0u8; 20];
        // SAFETY: All pointers are valid, non-overlapping, and sized for 5 samples.
        unsafe {
            assert_eq!(
                umeshu_audio_norm_f32(norm_in.as_ptr(), out_u8.as_mut_ptr().cast(), 5, UMESHU_AUDIO_FMT_U8),
                UMESHU_AUDIO_OK
            );
            assert_eq!(
                umeshu_audio_norm_f32(norm_in.as_ptr(), out_s16.as_mut_ptr().cast(), 5, UMESHU_AUDIO_FMT_S16),
                UMESHU_AUDIO_OK
            );
            assert_eq!(
                umeshu_audio_norm_f32(norm_in.as_ptr(), out_s24.as_mut_ptr().cast(), 5, UMESHU_AUDIO_FMT_S24),
                UMESHU_AUDIO_OK
            );
            assert_eq!(
                umeshu_audio_norm_f32(norm_in.as_ptr(), out_s32.as_mut_ptr().cast(), 5, UMESHU_AUDIO_FMT_S32),
                UMESHU_AUDIO_OK
            );
        }
        assert_eq!(out_u8, [0, 0, 128, 192, 255]);
        assert_eq!(i16::from_le_bytes([out_s16[0], out_s16[1]]), i16::MIN);
        assert_eq!(i16::from_le_bytes([out_s16[6], out_s16[7]]), 16_384);
        assert_eq!(i16::from_le_bytes([out_s16[8], out_s16[9]]), i16::MAX);
        assert_eq!(&out_s24[0..3], &[0x00, 0x00, 0x80]);
        assert_eq!(&out_s24[12..15], &[0xFF, 0xFF, 0x7F]);
        assert_eq!(i32::from_le_bytes([out_s32[0], out_s32[1], out_s32[2], out_s32[3]]), i32::MIN);
        assert_eq!(i32::from_le_bytes([out_s32[16], out_s32[17], out_s32[18], out_s32[19]]), i32::MAX);
    }

    #[test]
    fn resample_volume_padded_stride_and_non_looping_zero_tail() {
        // Padded block_align = 8 for 1-channel F32 (4 bytes payload + 4 bytes padding)
        let mut src = Vec::new();
        for _ in 0..16 {
            src.extend_from_slice(&0.5_f32.to_le_bytes());
            src.extend_from_slice(&[0xAA, 0xBB, 0xCC, 0xDD]);
        }
        let mut dst = [0.25_f32; 64]; // 32 stereo frames
        let mut desc = make_desc(&src, &mut dst, UMESHU_AUDIO_FMT_F32, 1, 2, 32);
        desc.src_block_align = 8;
        desc.flags |= UMESHU_AUDIO_FLAG_APPLY_VOLUME;
        desc.vols[0] = 0.5;
        desc.vols[1] = 2.0;
        desc.freq_adjust_num = 44_100;
        desc.freq_adjust_den = 48_000;
        assert_eq!(call_mix(&mut desc), UMESHU_AUDIO_OK);

        // Interior frames (well before end of 16-frame source): L = 0.25 + 0.5*0.5 = 0.5, R = 0.25 + 0.5*2.0 = 1.25
        for i in 0..10 {
            assert!((dst[i * 2] - 0.5).abs() < 1e-5, "frame {i} L={}", dst[i * 2]);
            assert!((dst[i * 2 + 1] - 1.25).abs() < 1e-5, "frame {i} R={}", dst[i * 2 + 1]);
        }
        // Far tail frames (well past end of 16-frame non-looping source): zero-padded -> dst stays 0.25
        for i in 24..32 {
            assert!((dst[i * 2] - 0.25).abs() < 1e-6, "tail frame {i} L={}", dst[i * 2]);
            assert!((dst[i * 2 + 1] - 0.25).abs() < 1e-6, "tail frame {i} R={}", dst[i * 2 + 1]);
        }
    }
}
