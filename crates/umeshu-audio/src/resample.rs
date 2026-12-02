//! Zero-allocation 8-tap Lanczos-4 polyphase resampler for DirectSound buffers.
//!
//! Combines two complementary L1-cache-resident polyphase paths with exact integer
//! sample-position tracking (`i64` / `u64`) so there is zero floating-point phase
//! drift over arbitrarily long buffers:
//! - Exact 160-phase table ([`LANCZOS4_160`], 5,120 bytes) for all rational rate
//!   pairs whose reduced denominator divides `160` (including `44100 -> 48000 Hz`
//!   at `147/160`, `24000 -> 48000 Hz`, `22050 -> 44100 Hz`, and `11025 -> 44100 Hz`),
//!   eliminating per-frame float phase math and weight interpolation.
//! - General 65-phase linearly interpolated table ([`LANCZOS4_64`], 2,080 bytes)
//!   for arbitrary pitch shifts and uncommon sample rates.
//!
//! On AArch64 hosts (Android ARM64, Apple Silicon, Linux ARM64), the dominant
//! contiguous interior paths (`S16` stereo/mono and `F32` stereo -> `F32` stereo)
//! execute with explicit NEON 8-tap FMA vector kernels (`vld2q_s16` / `vld1q_s16`
//! / `vld2q_f32` + `vfmaq_f32`).

use crate::resample_tables::{
    EXACT_POLYPHASE_PHASES, LANCZOS4_64, LANCZOS4_160, POLYPHASE_PHASES, POLYPHASE_TAPS,
};
use crate::{ChannelMap, MixParams, SampleFormat, decode_frame};

const S16_SCALE: f32 = 1.0 / 32_768.0;

/// Compute the greatest common divisor of two positive integers.
#[inline]
const fn gcd_u64(mut a: u64, mut b: u64) -> u64 {
    while b != 0 {
        let r = a % b;
        a = b;
        b = r;
    }
    a
}

/// Resample and mix `params.frames` output frames into `params.dst`.
///
/// Caller guarantees `freq_adjust_num > 0`, `freq_adjust_den > 0`, `freq_acc_start >= 0`,
/// and `freq_adjust_num != freq_adjust_den`.
pub(crate) fn mix_resample(
    params: &mut MixParams<'_>,
    freq_adjust_num: i64,
    freq_adjust_den: i64,
    freq_acc_start: i64,
) {
    let steep_downsample = (freq_adjust_num as i128) > 2 * (freq_adjust_den as i128);
    if steep_downsample {
        mix_resample_linear(params, freq_adjust_num, freq_adjust_den, freq_acc_start);
    } else {
        mix_resample_lanczos4(params, freq_adjust_num, freq_adjust_den, freq_acc_start);
    }
}

/// Phase-weight generator for the 8-tap Lanczos-4 resampler.
trait PhaseStepper {
    fn current_ipos(&self) -> i64;
    fn current_weights(&self) -> [f32; POLYPHASE_TAPS];
    fn advance(&mut self);
}

/// Exact integer phase stepper backed by [`LANCZOS4_160`] (zero float phase math).
struct Exact160Stepper {
    ipos: i64,
    phase: usize,
    step_int: i64,
    phase_step: usize,
}

impl PhaseStepper for Exact160Stepper {
    #[inline(always)]
    fn current_ipos(&self) -> i64 {
        self.ipos
    }

    #[inline(always)]
    fn current_weights(&self) -> [f32; POLYPHASE_TAPS] {
        LANCZOS4_160[self.phase]
    }

    #[inline(always)]
    fn advance(&mut self) {
        self.ipos += self.step_int;
        self.phase += self.phase_step;
        if self.phase >= EXACT_POLYPHASE_PHASES {
            self.phase -= EXACT_POLYPHASE_PHASES;
            self.ipos += 1;
        }
    }
}

/// General rational phase stepper with linear weight interpolation over [`LANCZOS4_64`].
struct Interp64Stepper {
    ipos: i64,
    rem_u: u64,
    den_u: u64,
    step_int: i64,
    step_rem_u: u64,
    inv_den_64: f64,
}

impl PhaseStepper for Interp64Stepper {
    #[inline(always)]
    fn current_ipos(&self) -> i64 {
        self.ipos
    }

    #[inline(always)]
    fn current_weights(&self) -> [f32; POLYPHASE_TAPS] {
        let phase_f = (self.rem_u as f64) * self.inv_den_64;
        let phase_idx = (phase_f as usize).min(POLYPHASE_PHASES - 1);
        let phase_rem = (phase_f - phase_idx as f64).clamp(0.0, 1.0) as f32;
        let one_minus = 1.0 - phase_rem;

        let row0 = &LANCZOS4_64[phase_idx];
        let row1 = &LANCZOS4_64[phase_idx + 1];
        let mut weights = [0.0_f32; POLYPHASE_TAPS];
        for k in 0..POLYPHASE_TAPS {
            weights[k] = row0[k] * one_minus + row1[k] * phase_rem;
        }
        weights
    }

    #[inline(always)]
    fn advance(&mut self) {
        self.ipos += self.step_int;
        self.rem_u += self.step_rem_u;
        if self.rem_u >= self.den_u {
            self.rem_u -= self.den_u;
            self.ipos += 1;
        }
    }
}

/// 8-tap Lanczos-4 polyphase resampler for upsampling and mild downsampling (`num <= 2 * den`).
fn mix_resample_lanczos4(
    params: &mut MixParams<'_>,
    freq_adjust_num: i64,
    freq_adjust_den: i64,
    freq_acc_start: i64,
) {
    let num_u = freq_adjust_num as u64;
    let den_u = freq_adjust_den as u64;
    let acc_u = freq_acc_start as u64;
    let g = gcd_u64(num_u, den_u);
    let red_den = den_u / g;

    if (EXACT_POLYPHASE_PHASES as u64).is_multiple_of(red_den) && acc_u.is_multiple_of(g) {
        let red_num = num_u / g;
        let scale = EXACT_POLYPHASE_PHASES / (red_den as usize);
        let stepper = Exact160Stepper {
            ipos: freq_acc_start / freq_adjust_den,
            phase: (((acc_u % den_u) / g) as usize) * scale,
            step_int: (red_num / red_den) as i64,
            phase_step: ((red_num % red_den) as usize) * scale,
        };
        mix_resample_lanczos4_with_stepper(params, stepper);
    } else {
        let stepper = Interp64Stepper {
            ipos: freq_acc_start / freq_adjust_den,
            rem_u: (freq_acc_start % freq_adjust_den) as u64,
            den_u,
            step_int: freq_adjust_num / freq_adjust_den,
            step_rem_u: (freq_adjust_num % freq_adjust_den) as u64,
            inv_den_64: (POLYPHASE_PHASES as f64) / (freq_adjust_den as f64),
        };
        mix_resample_lanczos4_with_stepper(params, stepper);
    }
}

/// Core 3-phase (leading boundary, hoisted interior fast path, trailing boundary)
/// Lanczos-4 loop monomorphized over the phase stepper.
fn mix_resample_lanczos4_with_stepper<S: PhaseStepper>(params: &mut MixParams<'_>, mut stepper: S) {
    let frames = params.frames;
    let src_channels = params.src_channels;
    let dst_channels = params.dst_channels;
    let block_align = params.src_block_align;
    let frame_bytes = src_channels * params.format.bytes_per_sample();
    let main_len = params.main.len();
    let sec_mixpos = params.sec_mixpos;

    let committed_samples: i64 = match params.committed {
        Some(c) if params.committed_mixpos < c.len() => {
            ((c.len() - params.committed_mixpos) / block_align) as i64
        }
        _ => 0,
    };

    let span_bytes = 7 * block_align + frame_bytes;
    let min_interior_ipos = committed_samples.saturating_add(3);
    let max_interior_ipos = match sec_mixpos.checked_add(span_bytes) {
        Some(min_end) if min_end <= main_len => {
            let max_first_idx = ((main_len - min_end) / block_align) as i64;
            max_first_idx.saturating_add(3)
        }
        _ => i64::MIN,
    };

    let mut i = 0usize;

    // Phase A: leading boundary frames before all 8 taps lie contiguously in `main`.
    while i < frames && stepper.current_ipos() < min_interior_ipos {
        let weights = stepper.current_weights();
        mix_boundary_frame(
            params,
            committed_samples,
            stepper.current_ipos() - 3,
            &weights,
            i,
        );
        stepper.advance();
        i += 1;
    }

    // Phase B: contiguous interior fast path with hoisted format/channel dispatch.
    if i < frames && stepper.current_ipos() <= max_interior_ipos {
        let main = params.main;
        let dst = &mut params.dst;

        if block_align == frame_bytes {
            match (params.format, params.channel_map) {
                (SampleFormat::S16, ChannelMap::Identity(2)) => {
                    let (vl, vr) = if params.apply_volume {
                        (params.vols[0] * S16_SCALE, params.vols[1] * S16_SCALE)
                    } else {
                        (S16_SCALE, S16_SCALE)
                    };
                    while i < frames && stepper.current_ipos() <= max_interior_ipos {
                        let weights = stepper.current_weights();
                        let base = sec_mixpos + ((stepper.current_ipos() - 3) as usize) * 4;
                        let (sum_l, sum_r) = dot8_s16_stereo(&main[base..base + 32], &weights);
                        let d = i * 2;
                        dst[d] += sum_l * vl;
                        dst[d + 1] += sum_r * vr;
                        stepper.advance();
                        i += 1;
                    }
                }
                (SampleFormat::S16, ChannelMap::MonoToStereo) => {
                    let (vl, vr) = if params.apply_volume {
                        (params.vols[0] * S16_SCALE, params.vols[1] * S16_SCALE)
                    } else {
                        (S16_SCALE, S16_SCALE)
                    };
                    while i < frames && stepper.current_ipos() <= max_interior_ipos {
                        let weights = stepper.current_weights();
                        let base = sec_mixpos + ((stepper.current_ipos() - 3) as usize) * 2;
                        let sum_m = dot8_s16_mono(&main[base..base + 16], &weights);
                        let d = i * 2;
                        dst[d] += sum_m * vl;
                        dst[d + 1] += sum_m * vr;
                        stepper.advance();
                        i += 1;
                    }
                }
                (SampleFormat::F32, ChannelMap::Identity(2)) => {
                    let (vl, vr) = if params.apply_volume {
                        (params.vols[0], params.vols[1])
                    } else {
                        (1.0_f32, 1.0_f32)
                    };
                    while i < frames && stepper.current_ipos() <= max_interior_ipos {
                        let weights = stepper.current_weights();
                        let base = sec_mixpos + ((stepper.current_ipos() - 3) as usize) * 8;
                        let (sum_l, sum_r) = dot8_f32_stereo(&main[base..base + 64], &weights);
                        let d = i * 2;
                        dst[d] += sum_l * vl;
                        dst[d + 1] += sum_r * vr;
                        stepper.advance();
                        i += 1;
                    }
                }
                _ => {
                    mix_interior_generic(
                        params,
                        &mut stepper,
                        &mut i,
                        max_interior_ipos,
                        frame_bytes,
                    );
                }
            }
        } else {
            mix_interior_generic(
                params,
                &mut stepper,
                &mut i,
                max_interior_ipos,
                frame_bytes,
            );
        }
    }

    // Phase C: trailing boundary frames (wraparound for looping, zero-pad for non-looping).
    while i < frames {
        let weights = stepper.current_weights();
        mix_boundary_frame(
            params,
            committed_samples,
            stepper.current_ipos() - 3,
            &weights,
            i,
        );
        stepper.advance();
        i += 1;
    }

    let _ = dst_channels;
}

/// Generic contiguous interior fallback for uncommon formats, channel topologies, or padded strides.
fn mix_interior_generic<S: PhaseStepper>(
    params: &mut MixParams<'_>,
    stepper: &mut S,
    i: &mut usize,
    max_interior_ipos: i64,
    frame_bytes: usize,
) {
    let frames = params.frames;
    let src_channels = params.src_channels;
    let dst_channels = params.dst_channels;
    let block_align = params.src_block_align;
    let sec_mixpos = params.sec_mixpos;
    let main = params.main;

    while *i < frames && stepper.current_ipos() <= max_interior_ipos {
        let weights = stepper.current_weights();
        let base = sec_mixpos + ((stepper.current_ipos() - 3) as usize) * block_align;
        let mut accum = [0.0_f32; 8];
        for (k, &w) in weights.iter().enumerate() {
            let off = base + k * block_align;
            let s = decode_frame(params.format, src_channels, &main[off..off + frame_bytes]);
            for ch in 0..src_channels {
                accum[ch] += s[ch] * w;
            }
        }
        let dst_frame = &mut params.dst[*i * dst_channels..(*i + 1) * dst_channels];
        params
            .channel_map
            .mix_frame(&accum, dst_frame, params.apply_volume, &params.vols);
        stepper.advance();
        *i += 1;
    }
}

/// General boundary path for a single output frame (committed prefix, negative indices,
/// looping wraparound, and non-looping zero-padding).
#[inline]
fn mix_boundary_frame(
    params: &mut MixParams<'_>,
    committed_samples: i64,
    first_idx: i64,
    weights: &[f32; POLYPHASE_TAPS],
    out_frame: usize,
) {
    let src_channels = params.src_channels;
    let dst_channels = params.dst_channels;
    let mut accum = [0.0_f32; 8];
    for (k, &w) in weights.iter().enumerate() {
        let s = read_source_frame(params, committed_samples, first_idx + k as i64);
        for ch in 0..src_channels {
            accum[ch] += s[ch] * w;
        }
    }
    let dst_frame = &mut params.dst[out_frame * dst_channels..(out_frame + 1) * dst_channels];
    params
        .channel_map
        .mix_frame(&accum, dst_frame, params.apply_volume, &params.vols);
}

/// Compute the 8-tap unscaled dot product `(sum_l, sum_r)` over 8 interleaved stereo `i16` frames.
#[inline(always)]
fn dot8_s16_stereo(src: &[u8], weights: &[f32; POLYPHASE_TAPS]) -> (f32, f32) {
    #[cfg(target_arch = "aarch64")]
    {
        dot8_s16_stereo_neon(src, weights)
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        dot8_s16_stereo_scalar(src, weights)
    }
}

/// Compute the 8-tap unscaled dot product `sum_m` over 8 mono `i16` frames.
#[inline(always)]
fn dot8_s16_mono(src: &[u8], weights: &[f32; POLYPHASE_TAPS]) -> f32 {
    #[cfg(target_arch = "aarch64")]
    {
        dot8_s16_mono_neon(src, weights)
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        dot8_s16_mono_scalar(src, weights)
    }
}

/// Compute the 8-tap dot product `(sum_l, sum_r)` over 8 interleaved stereo `f32` frames.
#[inline(always)]
fn dot8_f32_stereo(src: &[u8], weights: &[f32; POLYPHASE_TAPS]) -> (f32, f32) {
    #[cfg(target_arch = "aarch64")]
    {
        dot8_f32_stereo_neon(src, weights)
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        dot8_f32_stereo_scalar(src, weights)
    }
}

#[cfg(target_arch = "aarch64")]
#[inline(always)]
fn dot8_s16_stereo_neon(src: &[u8], weights: &[f32; POLYPHASE_TAPS]) -> (f32, f32) {
    debug_assert!(src.len() >= 32);
    // Copy into an aligned stack array so `vld2q_s16` has guaranteed 2-byte alignment
    // even if the caller passed an unaligned buffer; LLVM folds this into a single `ld2`.
    let mut tmp = [0i16; 16];
    // SAFETY: `src` has at least 32 readable bytes and `tmp` is 32 writable non-overlapping bytes.
    unsafe {
        core::ptr::copy_nonoverlapping(src.as_ptr(), tmp.as_mut_ptr().cast::<u8>(), 32);
        use core::arch::aarch64::{
            vaddvq_f32, vcvtq_f32_s32, vfmaq_f32, vget_low_s16, vld1q_f32, vld2q_s16,
            vmovl_high_s16, vmovl_s16, vmulq_f32,
        };
        let lr = vld2q_s16(tmp.as_ptr());
        let w_lo = vld1q_f32(weights.as_ptr());
        let w_hi = vld1q_f32(weights.as_ptr().add(4));

        let l_lo = vcvtq_f32_s32(vmovl_s16(vget_low_s16(lr.0)));
        let l_hi = vcvtq_f32_s32(vmovl_high_s16(lr.0));
        let r_lo = vcvtq_f32_s32(vmovl_s16(vget_low_s16(lr.1)));
        let r_hi = vcvtq_f32_s32(vmovl_high_s16(lr.1));

        let acc_l = vfmaq_f32(vmulq_f32(l_lo, w_lo), l_hi, w_hi);
        let acc_r = vfmaq_f32(vmulq_f32(r_lo, w_lo), r_hi, w_hi);

        (vaddvq_f32(acc_l), vaddvq_f32(acc_r))
    }
}

#[cfg(target_arch = "aarch64")]
#[inline(always)]
fn dot8_s16_mono_neon(src: &[u8], weights: &[f32; POLYPHASE_TAPS]) -> f32 {
    debug_assert!(src.len() >= 16);
    let mut tmp = [0i16; 8];
    // SAFETY: `src` has at least 16 readable bytes and `tmp` is 16 writable non-overlapping bytes.
    unsafe {
        core::ptr::copy_nonoverlapping(src.as_ptr(), tmp.as_mut_ptr().cast::<u8>(), 16);
        use core::arch::aarch64::{
            vaddvq_f32, vcvtq_f32_s32, vfmaq_f32, vget_low_s16, vld1q_f32, vld1q_s16,
            vmovl_high_s16, vmovl_s16, vmulq_f32,
        };
        let m = vld1q_s16(tmp.as_ptr());
        let w_lo = vld1q_f32(weights.as_ptr());
        let w_hi = vld1q_f32(weights.as_ptr().add(4));

        let m_lo = vcvtq_f32_s32(vmovl_s16(vget_low_s16(m)));
        let m_hi = vcvtq_f32_s32(vmovl_high_s16(m));

        let acc = vfmaq_f32(vmulq_f32(m_lo, w_lo), m_hi, w_hi);
        vaddvq_f32(acc)
    }
}

#[cfg(target_arch = "aarch64")]
#[inline(always)]
fn dot8_f32_stereo_neon(src: &[u8], weights: &[f32; POLYPHASE_TAPS]) -> (f32, f32) {
    debug_assert!(src.len() >= 64);
    let mut tmp = [0.0_f32; 16];
    // SAFETY: `src` has at least 64 readable bytes and `tmp` is 64 writable non-overlapping bytes.
    unsafe {
        core::ptr::copy_nonoverlapping(src.as_ptr(), tmp.as_mut_ptr().cast::<u8>(), 64);
        use core::arch::aarch64::{vaddvq_f32, vfmaq_f32, vld1q_f32, vld2q_f32, vmulq_f32};
        let lr_lo = vld2q_f32(tmp.as_ptr());
        let lr_hi = vld2q_f32(tmp.as_ptr().add(8));
        let w_lo = vld1q_f32(weights.as_ptr());
        let w_hi = vld1q_f32(weights.as_ptr().add(4));

        let acc_l = vfmaq_f32(vmulq_f32(lr_lo.0, w_lo), lr_hi.0, w_hi);
        let acc_r = vfmaq_f32(vmulq_f32(lr_lo.1, w_lo), lr_hi.1, w_hi);

        (vaddvq_f32(acc_l), vaddvq_f32(acc_r))
    }
}

#[cfg(any(not(target_arch = "aarch64"), test))]
#[inline(always)]
fn dot8_s16_stereo_scalar(src: &[u8], weights: &[f32; POLYPHASE_TAPS]) -> (f32, f32) {
    let mut sum_l = 0.0_f32;
    let mut sum_r = 0.0_f32;
    for (k, &w) in weights.iter().enumerate() {
        let off = k * 4;
        let l = i16::from_le_bytes([src[off], src[off + 1]]) as f32;
        let r = i16::from_le_bytes([src[off + 2], src[off + 3]]) as f32;
        sum_l += l * w;
        sum_r += r * w;
    }
    (sum_l, sum_r)
}

#[cfg(any(not(target_arch = "aarch64"), test))]
#[inline(always)]
fn dot8_s16_mono_scalar(src: &[u8], weights: &[f32; POLYPHASE_TAPS]) -> f32 {
    let mut sum = 0.0_f32;
    for (k, &w) in weights.iter().enumerate() {
        let off = k * 2;
        let m = i16::from_le_bytes([src[off], src[off + 1]]) as f32;
        sum += m * w;
    }
    sum
}

#[cfg(any(not(target_arch = "aarch64"), test))]
#[inline(always)]
fn dot8_f32_stereo_scalar(src: &[u8], weights: &[f32; POLYPHASE_TAPS]) -> (f32, f32) {
    let mut sum_l = 0.0_f32;
    let mut sum_r = 0.0_f32;
    for (k, &w) in weights.iter().enumerate() {
        let off = k * 8;
        let l = f32::from_le_bytes([src[off], src[off + 1], src[off + 2], src[off + 3]]);
        let r = f32::from_le_bytes([src[off + 4], src[off + 5], src[off + 6], src[off + 7]]);
        sum_l += l * w;
        sum_r += r * w;
    }
    (sum_l, sum_r)
}

/// Clean 2-tap linear interpolation fallback for steep downsampling (`num > 2 * den`).
fn mix_resample_linear(
    params: &mut MixParams<'_>,
    freq_adjust_num: i64,
    freq_adjust_den: i64,
    freq_acc_start: i64,
) {
    let frames = params.frames;
    let src_channels = params.src_channels;
    let dst_channels = params.dst_channels;
    let block_align = params.src_block_align;

    let committed_samples: i64 = match params.committed {
        Some(c) if params.committed_mixpos < c.len() => {
            ((c.len() - params.committed_mixpos) / block_align) as i64
        }
        _ => 0,
    };

    let den_u = freq_adjust_den as u64;
    let step_int = freq_adjust_num / freq_adjust_den;
    let step_rem_u = (freq_adjust_num % freq_adjust_den) as u64;
    let mut ipos = freq_acc_start / freq_adjust_den;
    let mut rem_u = (freq_acc_start % freq_adjust_den) as u64;
    let inv_den = 1.0 / (freq_adjust_den as f64);

    for i in 0..frames {
        let alpha = ((rem_u as f64) * inv_den) as f32;
        let one_minus = 1.0 - alpha;

        let f0 = read_source_frame(params, committed_samples, ipos);
        let f1 = read_source_frame(params, committed_samples, ipos + 1);
        let mut accum = [0.0_f32; 8];
        for ch in 0..src_channels {
            accum[ch] = f0[ch] * one_minus + f1[ch] * alpha;
        }

        let dst_frame = &mut params.dst[i * dst_channels..(i + 1) * dst_channels];
        params
            .channel_map
            .mix_frame(&accum, dst_frame, params.apply_volume, &params.vols);

        ipos += step_int;
        rem_u += step_rem_u;
        if rem_u >= den_u {
            rem_u -= den_u;
            ipos += 1;
        }
    }
}

/// Read one source frame at logical offset `idx` relative to the start of the mix call.
#[inline]
fn read_source_frame(params: &MixParams<'_>, committed_samples: i64, idx: i64) -> [f32; 8] {
    let block_align = params.src_block_align;
    let frame_bytes = params.src_channels * params.format.bytes_per_sample();

    if let Some(committed) = params.committed {
        if idx >= 0 && idx < committed_samples {
            let off = params.committed_mixpos + (idx as usize) * block_align;
            return decode_frame(
                params.format,
                params.src_channels,
                &committed[off..off + frame_bytes],
            );
        }
        if idx < 0 {
            let c_byte = (params.committed_mixpos as i128) + (idx as i128) * (block_align as i128);
            if c_byte >= 0 && (c_byte as u128) + (frame_bytes as u128) <= (committed.len() as u128)
            {
                let off = c_byte as usize;
                return decode_frame(
                    params.format,
                    params.src_channels,
                    &committed[off..off + frame_bytes],
                );
            }
            if !params.looping {
                let main_byte =
                    (params.sec_mixpos as i128) + (idx as i128) * (block_align as i128);
                if main_byte < 0 {
                    if committed_samples > 0 {
                        let off = params.committed_mixpos;
                        return decode_frame(
                            params.format,
                            params.src_channels,
                            &committed[off..off + frame_bytes],
                        );
                    }
                    return read_main_frame(params, 0, frame_bytes);
                }
            }
        }
    }

    let main_byte = (params.sec_mixpos as i128) + (idx as i128) * (block_align as i128);
    read_main_frame(params, main_byte, frame_bytes)
}

/// Read one source frame from `params.main` at signed byte offset `byte_pos`.
#[inline]
fn read_main_frame(params: &MixParams<'_>, byte_pos: i128, frame_bytes: usize) -> [f32; 8] {
    let main = params.main;
    let main_len = main.len();
    if main_len == 0 {
        return [0.0; 8];
    }

    if params.looping {
        let wrapped = byte_pos.rem_euclid(main_len as i128) as usize;
        if wrapped + frame_bytes <= main_len {
            decode_frame(
                params.format,
                params.src_channels,
                &main[wrapped..wrapped + frame_bytes],
            )
        } else {
            let mut tmp = [0u8; 32];
            for (b_idx, slot) in tmp.iter_mut().take(frame_bytes).enumerate() {
                *slot = main[(wrapped + b_idx) % main_len];
            }
            decode_frame(params.format, params.src_channels, &tmp[..frame_bytes])
        }
    } else if byte_pos < 0 {
        // Clamp pre-start negative taps to frame 0 so DC signals have zero start ringing.
        if frame_bytes <= main_len {
            decode_frame(params.format, params.src_channels, &main[..frame_bytes])
        } else {
            [0.0; 8]
        }
    } else if byte_pos + (frame_bytes as i128) > (main_len as i128) {
        // Non-looping tail beyond buffer end is silent.
        [0.0; 8]
    } else {
        let off = byte_pos as usize;
        decode_frame(
            params.format,
            params.src_channels,
            &main[off..off + frame_bytes],
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn exact_lanczos4_row(phase: usize, phases: usize) -> [f32; POLYPHASE_TAPS] {
        if phase == 0 {
            return [0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0];
        }
        if phase == phases {
            return [0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0];
        }
        let sinc = |x: f64| -> f64 {
            if x == 0.0 {
                1.0
            } else {
                let px = std::f64::consts::PI * x;
                px.sin() / px
            }
        };
        let lanczos4 = |x: f64| -> f64 {
            if x.abs() >= 4.0 {
                0.0
            } else {
                sinc(x) * sinc(x / 4.0)
            }
        };
        let alpha = (phase as f64) / (phases as f64);
        let mut raw = [0.0_f64; POLYPHASE_TAPS];
        for (k, slot) in raw.iter_mut().enumerate() {
            *slot = lanczos4((k as f64 - 3.0) - alpha);
        }
        let raw_sum: f64 = raw.iter().sum();
        let mut out = [0.0_f32; POLYPHASE_TAPS];
        for k in 0..POLYPHASE_TAPS {
            out[k] = (raw[k] / raw_sum) as f32;
        }
        out
    }

    #[test]
    fn lanczos4_tables_match_exact_formula_and_unity_dc() {
        for (p, row) in LANCZOS4_64.iter().enumerate() {
            let sum: f32 = row.iter().copied().sum();
            assert!(
                (sum - 1.0).abs() < 1e-6,
                "64-phase {p} DC sum = {sum}, expected 1.0"
            );
            let expected = exact_lanczos4_row(p, POLYPHASE_PHASES);
            for (k, (&actual, &exp)) in row.iter().zip(expected.iter()).enumerate() {
                assert!(
                    (actual - exp).abs() < 1e-6,
                    "64-phase {p} tap {k}: actual={actual}, expected={exp}"
                );
            }
        }

        for (p, row) in LANCZOS4_160.iter().enumerate() {
            let sum: f32 = row.iter().copied().sum();
            assert!(
                (sum - 1.0).abs() < 1e-6,
                "160-phase {p} DC sum = {sum}, expected 1.0"
            );
            let expected = exact_lanczos4_row(p, EXACT_POLYPHASE_PHASES);
            for (k, (&actual, &exp)) in row.iter().zip(expected.iter()).enumerate() {
                assert!(
                    (actual - exp).abs() < 1e-6,
                    "160-phase {p} tap {k}: actual={actual}, expected={exp}"
                );
            }
        }
    }

    #[test]
    fn simd_kernels_match_scalar_reference_including_unaligned_slices() {
        // Allocate with +1 byte leading padding so slice starts at an odd address.
        let mut s16_stereo = vec![0u8; 33];
        for tap in 0..8 {
            let l = (((tap as i32) * 4123 - 15000) as i16).to_le_bytes();
            let r = ((19000 - (tap as i32) * 3711) as i16).to_le_bytes();
            s16_stereo[1 + tap * 4] = l[0];
            s16_stereo[1 + tap * 4 + 1] = l[1];
            s16_stereo[1 + tap * 4 + 2] = r[0];
            s16_stereo[1 + tap * 4 + 3] = r[1];
        }
        let mut s16_mono = vec![0u8; 17];
        for tap in 0..8 {
            let m = (((tap as i32) * 5101 - 20000) as i16).to_le_bytes();
            s16_mono[1 + tap * 2] = m[0];
            s16_mono[1 + tap * 2 + 1] = m[1];
        }
        let mut f32_stereo = vec![0u8; 65];
        for tap in 0..8 {
            let l = (((tap as f32) * 0.23) - 0.85).to_le_bytes();
            let r = (0.77 - ((tap as f32) * 0.19)).to_le_bytes();
            f32_stereo[1 + tap * 8..1 + tap * 8 + 4].copy_from_slice(&l);
            f32_stereo[1 + tap * 8 + 4..1 + tap * 8 + 8].copy_from_slice(&r);
        }

        for row in [LANCZOS4_160[0], LANCZOS4_160[37], LANCZOS4_160[80], LANCZOS4_160[147]] {
            let (al, ar) = dot8_s16_stereo(&s16_stereo[1..], &row);
            let (el, er) = dot8_s16_stereo_scalar(&s16_stereo[1..], &row);
            assert!((al - el).abs() < 1e-2, "s16 stereo L: {al} vs {el}");
            assert!((ar - er).abs() < 1e-2, "s16 stereo R: {ar} vs {er}");

            let am = dot8_s16_mono(&s16_mono[1..], &row);
            let em = dot8_s16_mono_scalar(&s16_mono[1..], &row);
            assert!((am - em).abs() < 1e-2, "s16 mono: {am} vs {em}");

            let (fl, fr) = dot8_f32_stereo(&f32_stereo[1..], &row);
            let (efl, efr) = dot8_f32_stereo_scalar(&f32_stereo[1..], &row);
            assert!((fl - efl).abs() < 1e-5, "f32 stereo L: {fl} vs {efl}");
            assert!((fr - efr).abs() < 1e-5, "f32 stereo R: {fr} vs {efr}");
        }
    }

    #[test]
    fn exact_160_phase_matches_general_64_phase_on_44100_to_48000_sine() {
        let src_frames = 512usize;
        let out_frames = 480usize;
        let mut src = Vec::with_capacity(src_frames * 4);
        for n in 0..src_frames {
            let t = (n as f64) / 44_100.0;
            let l = ((2.0 * std::f64::consts::PI * 440.0 * t).sin() * 24_000.0) as i16;
            let r = ((2.0 * std::f64::consts::PI * 880.0 * t).sin() * 20_000.0) as i16;
            src.extend_from_slice(&l.to_le_bytes());
            src.extend_from_slice(&r.to_le_bytes());
        }

        let mut dst_exact = vec![0.0_f32; out_frames * 2];
        let mut params_exact = MixParams {
            committed: None,
            committed_mixpos: 0,
            main: &src,
            sec_mixpos: 0,
            dst: &mut dst_exact,
            frames: out_frames,
            format: SampleFormat::S16,
            channel_map: ChannelMap::Identity(2),
            src_channels: 2,
            dst_channels: 2,
            src_block_align: 4,
            looping: false,
            apply_volume: true,
            vols: [0.8, 0.6, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0],
        };
        mix_resample(&mut params_exact, 44_100, 48_000, 0);

        let mut dst_interp = vec![0.0_f32; out_frames * 2];
        let mut params_interp = MixParams {
            committed: None,
            committed_mixpos: 0,
            main: &src,
            sec_mixpos: 0,
            dst: &mut dst_interp,
            frames: out_frames,
            format: SampleFormat::S16,
            channel_map: ChannelMap::Identity(2),
            src_channels: 2,
            dst_channels: 2,
            src_block_align: 4,
            looping: false,
            apply_volume: true,
            vols: [0.8, 0.6, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0],
        };
        let interp_stepper = Interp64Stepper {
            ipos: 0,
            rem_u: 0,
            den_u: 48_000,
            step_int: 0,
            step_rem_u: 44_100,
            inv_den_64: (POLYPHASE_PHASES as f64) / 48_000.0,
        };
        mix_resample_lanczos4_with_stepper(&mut params_interp, interp_stepper);

        let mut max_diff = 0.0_f32;
        for (&a, &b) in dst_exact.iter().zip(dst_interp.iter()) {
            max_diff = max_diff.max((a - b).abs());
        }
        assert!(
            max_diff < 5e-4,
            "exact 160-phase diverged from 64-phase interp: max_diff={max_diff}"
        );
    }
}
