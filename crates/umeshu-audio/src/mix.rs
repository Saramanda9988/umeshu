//! Fast 1:1 no-resample DirectSound mixing path.
//!
//! Splits the requested output range into contiguous non-wrapping segments
//! (committed prefix followed by main buffer spans) so inner loops contain
//! zero modulo operations and auto-vectorize cleanly to ARM64 NEON.

use crate::{ChannelMap, MixParams, SampleFormat, decode_frame};

const S16_SCALE: f32 = 1.0 / 32_768.0;

/// Mix `params.frames` frames at 1:1 sample rate into `params.dst`.
pub(crate) fn mix_noresample(params: &mut MixParams<'_>) {
    let frames = params.frames;
    let dst_channels = params.dst_channels;
    let block_align = params.src_block_align;
    let frame_bytes = params.src_channels * params.format.bytes_per_sample();

    let mut out_frame = 0usize;

    // 1. Committed prefix segment (if active and unexhausted).
    if let Some(committed) = params.committed
        && params.committed_mixpos < committed.len()
    {
        let avail = (committed.len() - params.committed_mixpos) / block_align;
        let take = avail.min(frames);
        if take > 0 {
            let src_slice = &committed[params.committed_mixpos..];
            let dst_slice = &mut params.dst[..take * dst_channels];
            mix_contiguous(
                src_slice,
                dst_slice,
                take,
                params.format,
                params.channel_map,
                params.src_channels,
                dst_channels,
                block_align,
                params.apply_volume,
                &params.vols,
            );
            out_frame = take;
        }
    }

    if out_frame >= frames {
        return;
    }

    // 2. Main buffer segments.
    // Note: matches Wine's `cp_fields_noresample`, where `sec_mixpos` and
    // `committed_mixpos` advance in lockstep, so frame `i` in `main` is at
    // `sec_mixpos + i * src_block_align`.
    let main = params.main;
    let main_len = main.len();
    let mut main_byte_pos = (params.sec_mixpos as u64) + (out_frame as u64) * (block_align as u64);

    if !params.looping {
        if main_byte_pos >= main_len as u64 {
            // Non-looping tail beyond buffer end is silent (adding 0.0 is a no-op).
            return;
        }
        let pos = main_byte_pos as usize;
        let rem_bytes = main_len - pos;
        let max_frames = if rem_bytes >= frame_bytes {
            1 + (rem_bytes - frame_bytes) / block_align
        } else {
            0
        };
        let take = (frames - out_frame).min(max_frames);
        if take > 0 {
            let src_slice = &main[pos..];
            let dst_slice =
                &mut params.dst[out_frame * dst_channels..(out_frame + take) * dst_channels];
            mix_contiguous(
                src_slice,
                dst_slice,
                take,
                params.format,
                params.channel_map,
                params.src_channels,
                dst_channels,
                block_align,
                params.apply_volume,
                &params.vols,
            );
        }
        return;
    }

    // Looping main buffer: mix contiguous spans up to wrap boundary.
    while out_frame < frames {
        let pos = (main_byte_pos % (main_len as u64)) as usize;
        let rem_bytes = main_len - pos;
        let contig = if rem_bytes >= frame_bytes {
            1 + (rem_bytes - frame_bytes) / block_align
        } else {
            0
        };

        if contig > 0 {
            let take = (frames - out_frame).min(contig);
            let src_slice = &main[pos..];
            let dst_slice =
                &mut params.dst[out_frame * dst_channels..(out_frame + take) * dst_channels];
            mix_contiguous(
                src_slice,
                dst_slice,
                take,
                params.format,
                params.channel_map,
                params.src_channels,
                dst_channels,
                block_align,
                params.apply_volume,
                &params.vols,
            );
            out_frame += take;
            main_byte_pos += (take as u64) * (block_align as u64);
        } else {
            // Rare unaligned buffer length where a single frame straddles the wrap boundary.
            let mut tmp = [0u8; 32];
            for (b_idx, slot) in tmp.iter_mut().take(frame_bytes).enumerate() {
                *slot = main[(pos + b_idx) % main_len];
            }
            let decoded = decode_frame(params.format, params.src_channels, &tmp[..frame_bytes]);
            let dst_frame =
                &mut params.dst[out_frame * dst_channels..(out_frame + 1) * dst_channels];
            params
                .channel_map
                .mix_frame(&decoded, dst_frame, params.apply_volume, &params.vols);
            out_frame += 1;
            main_byte_pos += block_align as u64;
        }
    }
}

/// Mix `frames` contiguous frames from `src` into `dst` with zero wraparound branches.
#[allow(clippy::too_many_arguments)]
fn mix_contiguous(
    src: &[u8],
    dst: &mut [f32],
    frames: usize,
    format: SampleFormat,
    channel_map: ChannelMap,
    src_channels: usize,
    dst_channels: usize,
    block_align: usize,
    apply_volume: bool,
    vols: &[f32; 8],
) {
    let frame_bytes = src_channels * format.bytes_per_sample();

    // Dedicated tight NEON-friendly inner loops for the hottest game audio paths.
    if block_align == frame_bytes {
        match (format, channel_map) {
            (SampleFormat::S16, ChannelMap::Identity(2)) => {
                mix_s16_2to2(src, dst, frames, apply_volume, vols);
                return;
            }
            (SampleFormat::S16, ChannelMap::MonoToStereo) => {
                mix_s16_1to2(src, dst, frames, apply_volume, vols);
                return;
            }
            (SampleFormat::F32, ChannelMap::Identity(2)) => {
                mix_f32_2to2(src, dst, frames, apply_volume, vols);
                return;
            }
            _ => {}
        }
    }

    // General contiguous loop for all formats, channel maps, and padded block_aligns.
    for (i, dst_frame) in dst[..frames * dst_channels]
        .chunks_exact_mut(dst_channels)
        .enumerate()
    {
        let off = i * block_align;
        let decoded = decode_frame(format, src_channels, &src[off..off + frame_bytes]);
        channel_map.mix_frame(&decoded, dst_frame, apply_volume, vols);
    }
}

/// Tight inner loop: S16 stereo -> f32 stereo.
#[inline]
fn mix_s16_2to2(src: &[u8], dst: &mut [f32], frames: usize, apply_volume: bool, vols: &[f32; 8]) {
    let (vl, vr) = if apply_volume {
        (vols[0] * S16_SCALE, vols[1] * S16_SCALE)
    } else {
        (S16_SCALE, S16_SCALE)
    };
    for (s, d) in src[..frames * 4]
        .chunks_exact(4)
        .zip(dst[..frames * 2].chunks_exact_mut(2))
    {
        let l = i16::from_le_bytes([s[0], s[1]]) as f32;
        let r = i16::from_le_bytes([s[2], s[3]]) as f32;
        d[0] += l * vl;
        d[1] += r * vr;
    }
}

/// Tight inner loop: S16 mono -> f32 stereo.
#[inline]
fn mix_s16_1to2(src: &[u8], dst: &mut [f32], frames: usize, apply_volume: bool, vols: &[f32; 8]) {
    let (vl, vr) = if apply_volume {
        (vols[0] * S16_SCALE, vols[1] * S16_SCALE)
    } else {
        (S16_SCALE, S16_SCALE)
    };
    for (s, d) in src[..frames * 2]
        .chunks_exact(2)
        .zip(dst[..frames * 2].chunks_exact_mut(2))
    {
        let m = i16::from_le_bytes([s[0], s[1]]) as f32;
        d[0] += m * vl;
        d[1] += m * vr;
    }
}

/// Tight inner loop: F32 stereo -> f32 stereo.
#[inline]
fn mix_f32_2to2(src: &[u8], dst: &mut [f32], frames: usize, apply_volume: bool, vols: &[f32; 8]) {
    if apply_volume {
        let vl = vols[0];
        let vr = vols[1];
        for (s, d) in src[..frames * 8]
            .chunks_exact(8)
            .zip(dst[..frames * 2].chunks_exact_mut(2))
        {
            let l = f32::from_le_bytes([s[0], s[1], s[2], s[3]]);
            let r = f32::from_le_bytes([s[4], s[5], s[6], s[7]]);
            d[0] += l * vl;
            d[1] += r * vr;
        }
    } else {
        for (s, d) in src[..frames * 8]
            .chunks_exact(8)
            .zip(dst[..frames * 2].chunks_exact_mut(2))
        {
            let l = f32::from_le_bytes([s[0], s[1], s[2], s[3]]);
            let r = f32::from_le_bytes([s[4], s[5], s[6], s[7]]);
            d[0] += l;
            d[1] += r;
        }
    }
}
