//! Stateful media decoder / transform session (`UmeshuMediaDecoder`).

use crate::abi::{
    ColorMatrix, MediaCodec, MediaStatus, PixelFormat, UMESHU_MEDIA_ABI_VERSION, UMESHU_PKT_EOS,
    UmeshuDecoderCreateDesc, UmeshuMediaFormat, UmeshuMediaFrame, UmeshuMediaPacket,
    UmeshuVideoConvertDesc,
};
use crate::android_mediacodec::MediaCodecDecoder;
use crate::color::{convert_video_raw, is_conversion_supported, required_frame_bytes};
use std::collections::VecDeque;

struct QueuedRawFrame {
    bytes: Vec<u8>,
    pts_100ns: i64,
    duration_100ns: u64,
    flags: u32,
}

struct RawVideoTransform {
    src_format: PixelFormat,
    dst_format: PixelFormat,
    color_matrix: ColorMatrix,
    src_stride: u32,
    out_format: UmeshuMediaFormat,
    queue: VecDeque<QueuedRawFrame>,
    eos: bool,
}

enum DecoderBackend {
    RawVideo(RawVideoTransform),
    AndroidCodec(MediaCodecDecoder),
}

/// Opaque media decoder / video transform handle exposed across the C ABI.
pub struct UmeshuMediaDecoder {
    backend: DecoderBackend,
}

impl UmeshuMediaDecoder {
    /// Create a decoder or raw-video color-conversion transform from `desc`.
    ///
    /// # Safety
    /// If `desc.codec_data_len > 0`, `desc.codec_data` must point to `desc.codec_data_len` readable bytes.
    pub unsafe fn create(desc: &UmeshuDecoderCreateDesc) -> Result<Self, MediaStatus> {
        if desc.abi_version != UMESHU_MEDIA_ABI_VERSION {
            return Err(MediaStatus::ErrInvalid);
        }
        let Some(in_codec) = MediaCodec::from_u32(desc.input_format.codec) else {
            return Err(MediaStatus::ErrUnsupported);
        };
        let Some(matrix) = ColorMatrix::from_u32(desc.color_matrix) else {
            return Err(MediaStatus::ErrInvalid);
        };
        let codec_data: &[u8] = if desc.codec_data_len > 0 {
            if desc.codec_data == 0 {
                return Err(MediaStatus::ErrInvalid);
            }
            // SAFETY: Caller guarantees `codec_data` is readable for `codec_data_len` bytes.
            unsafe {
                core::slice::from_raw_parts(
                    desc.codec_data as *const u8,
                    desc.codec_data_len as usize,
                )
            }
        } else {
            &[]
        };

        if in_codec == MediaCodec::RawVideo {
            let Some(src_fmt) = PixelFormat::from_u32(desc.input_format.pixel_format) else {
                return Err(MediaStatus::ErrUnsupported);
            };
            let dst_fmt = if desc.output_format.pixel_format == PixelFormat::Unknown as u32 {
                PixelFormat::Bgra
            } else {
                PixelFormat::from_u32(desc.output_format.pixel_format)
                    .ok_or(MediaStatus::ErrUnsupported)?
            };
            if !is_conversion_supported(src_fmt, dst_fmt) {
                return Err(MediaStatus::ErrUnsupported);
            }
            let width = desc.input_format.width;
            let height_abs = desc.input_format.height.unsigned_abs();
            if width == 0 || height_abs == 0 || desc.input_format.height == i32::MIN {
                return Err(MediaStatus::ErrInvalid);
            }
            let out_height = if desc.output_format.height != 0 {
                if desc.output_format.height == i32::MIN
                    || desc.output_format.height.unsigned_abs() != height_abs
                {
                    return Err(MediaStatus::ErrInvalid);
                }
                desc.output_format.height
            } else {
                desc.input_format.height
            };
            let out_format = UmeshuMediaFormat {
                codec: MediaCodec::RawVideo as u32,
                pixel_format: dst_fmt as u32,
                width,
                height: out_height,
                sample_rate: 0,
                channels: 0,
                bits_per_sample: 0,
                stride: desc.output_format.stride,
            };
            return Ok(Self {
                backend: DecoderBackend::RawVideo(RawVideoTransform {
                    src_format: src_fmt,
                    dst_format: dst_fmt,
                    color_matrix: matrix,
                    src_stride: desc.input_format.stride,
                    out_format,
                    queue: VecDeque::with_capacity(4),
                    eos: false,
                }),
            });
        }

        if in_codec == MediaCodec::Unknown || in_codec == MediaCodec::RawAudio {
            return Err(MediaStatus::ErrUnsupported);
        }

        let codec = MediaCodecDecoder::create(
            in_codec,
            desc.input_format,
            desc.output_format,
            matrix,
            codec_data,
        )?;
        Ok(Self {
            backend: DecoderBackend::AndroidCodec(codec),
        })
    }

    /// Push a packet into the decoder.
    ///
    /// # Safety
    /// If `packet.size > 0`, `packet.data` must point to `packet.size` readable bytes.
    pub unsafe fn push_packet(&mut self, packet: &UmeshuMediaPacket) -> MediaStatus {
        let data: &[u8] = if packet.size > 0 {
            if packet.data == 0 {
                return MediaStatus::ErrInvalid;
            }
            // SAFETY: Caller guarantees `packet.data` is readable for `packet.size` bytes.
            unsafe { core::slice::from_raw_parts(packet.data as *const u8, packet.size as usize) }
        } else {
            &[]
        };

        match &mut self.backend {
            DecoderBackend::RawVideo(raw) => {
                if (packet.flags & UMESHU_PKT_EOS) != 0 {
                    raw.eos = true;
                    if data.is_empty() {
                        return MediaStatus::Ok;
                    }
                }
                let h = raw.out_format.height.unsigned_abs();
                let Some(min_in) =
                    required_frame_bytes(raw.src_format, raw.out_format.width, h, raw.src_stride)
                else {
                    return MediaStatus::ErrInvalid;
                };
                if data.len() < min_in {
                    return MediaStatus::ErrInvalid;
                }
                raw.queue.push_back(QueuedRawFrame {
                    bytes: data.to_vec(),
                    pts_100ns: packet.pts_100ns,
                    duration_100ns: packet.duration_100ns,
                    flags: packet.flags,
                });
                MediaStatus::Ok
            }
            DecoderBackend::AndroidCodec(codec) => codec.push_packet(packet, data),
        }
    }

    /// Read one decoded/converted frame into `out_frame`.
    pub fn read_frame(&mut self, out_frame: &mut UmeshuMediaFrame) -> MediaStatus {
        match &mut self.backend {
            DecoderBackend::RawVideo(raw) => {
                let Some(front) = raw.queue.front() else {
                    out_frame.size = 0;
                    return if raw.eos {
                        out_frame.flags = UMESHU_PKT_EOS;
                        MediaStatus::Eos
                    } else {
                        MediaStatus::TryAgain
                    };
                };
                let h = raw.out_format.height.unsigned_abs();
                let Some(req) = required_frame_bytes(
                    raw.dst_format,
                    raw.out_format.width,
                    h,
                    raw.out_format.stride,
                ) else {
                    return MediaStatus::ErrInvalid;
                };
                out_frame.size = req as u32;
                if (out_frame.capacity as usize) < req || out_frame.data == 0 {
                    return MediaStatus::ErrBufferTooSmall;
                }
                let conv = UmeshuVideoConvertDesc {
                    abi_version: UMESHU_MEDIA_ABI_VERSION,
                    src_format: raw.src_format as u32,
                    dst_format: raw.dst_format as u32,
                    color_matrix: raw.color_matrix as u32,
                    width: raw.out_format.width,
                    height: raw.out_format.height,
                    src_stride_y: raw.src_stride,
                    src_stride_uv: 0,
                    dst_stride: raw.out_format.stride,
                    _pad0: 0,
                    src_y: front.bytes.as_ptr() as u64,
                    src_u: 0,
                    src_v: 0,
                    dst: out_frame.data,
                    dst_size: out_frame.capacity,
                    _pad1: 0,
                };
                // SAFETY: `front.bytes` length was validated on push, and `out_frame.data` has `capacity >= req`.
                let rc = unsafe { convert_video_raw(&conv) };
                if rc == MediaStatus::Ok {
                    out_frame.pts_100ns = front.pts_100ns;
                    out_frame.duration_100ns = front.duration_100ns;
                    out_frame.flags = front.flags;
                    raw.queue.pop_front();
                }
                rc
            }
            DecoderBackend::AndroidCodec(codec) => codec.read_frame(out_frame),
        }
    }

    /// Clear queued packets and reset EOS state.
    pub fn flush(&mut self) -> MediaStatus {
        match &mut self.backend {
            DecoderBackend::RawVideo(raw) => {
                raw.queue.clear();
                raw.eos = false;
                MediaStatus::Ok
            }
            DecoderBackend::AndroidCodec(codec) => codec.flush(),
        }
    }

    /// Mark end-of-stream so queued frames drain to [`MediaStatus::Eos`].
    pub fn drain(&mut self) -> MediaStatus {
        match &mut self.backend {
            DecoderBackend::RawVideo(raw) => {
                raw.eos = true;
                MediaStatus::Ok
            }
            DecoderBackend::AndroidCodec(codec) => codec.drain(),
        }
    }

    /// Return the current effective output format.
    #[must_use]
    pub fn output_format(&self) -> UmeshuMediaFormat {
        match &self.backend {
            DecoderBackend::RawVideo(raw) => raw.out_format,
            DecoderBackend::AndroidCodec(codec) => codec.output_format(),
        }
    }
}
