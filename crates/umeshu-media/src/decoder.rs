//! Stateful media decoder / transform session (`UmeshuMediaDecoder`).

use crate::abi::{
    ColorMatrix, MediaCodec, MediaStatus, PixelFormat, UMESHU_DECODER_FLAG_ZERO_COPY_AHB,
    UMESHU_MEDIA_ABI_VERSION, UMESHU_PKT_EOS, UmeshuDecoderCreateDesc, UmeshuMediaAhbFrame,
    UmeshuMediaFormat, UmeshuMediaFrame, UmeshuMediaPacket, UmeshuVideoConvertDesc,
};
use crate::android_mediacodec::MediaCodecDecoder;
use crate::color::{convert_video_raw, is_conversion_supported, required_frame_bytes};
use crate::zero_copy::{AHB_LEASE_CAPACITY, AhbLeaseTable, ZeroCopyStats};
use std::collections::VecDeque;

// Android HAL pixel format constants used by the desktop zero-copy mock backend.
const HAL_FORMAT_RGBA_8888: u32 = 1;
const HAL_FORMAT_BGRA_8888: u32 = 5;
const HAL_FORMAT_IMPLEMENTATION_DEFINED: u32 = 0x22;

struct QueuedRawFrame {
    bytes: Vec<u8>,
    pts_100ns: i64,
    duration_100ns: u64,
    flags: u32,
}

struct SimulatedAhbFrame {
    _backing: Box<[u8]>,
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

struct RawVideoZeroCopy {
    src_format: PixelFormat,
    color_matrix: ColorMatrix,
    src_stride: u32,
    out_format: UmeshuMediaFormat,
    queue: VecDeque<QueuedRawFrame>,
    leases: AhbLeaseTable<SimulatedAhbFrame, AHB_LEASE_CAPACITY>,
    eos: bool,
}

impl Drop for RawVideoZeroCopy {
    fn drop(&mut self) {
        self.leases.drain_all(|_| {});
    }
}

enum DecoderBackend {
    RawVideo(RawVideoTransform),
    RawVideoZeroCopy(Box<RawVideoZeroCopy>),
    AndroidCodec(Box<MediaCodecDecoder>),
}

fn pixel_format_to_hal_format(fmt: PixelFormat) -> u32 {
    match fmt {
        PixelFormat::Rgba => HAL_FORMAT_RGBA_8888,
        PixelFormat::Bgra | PixelFormat::Bgrx => HAL_FORMAT_BGRA_8888,
        _ => HAL_FORMAT_IMPLEMENTATION_DEFINED,
    }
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

        let request_zero_copy = (desc.flags & UMESHU_DECODER_FLAG_ZERO_COPY_AHB) != 0;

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
            if request_zero_copy {
                return Ok(Self {
                    backend: DecoderBackend::RawVideoZeroCopy(Box::new(RawVideoZeroCopy {
                        src_format: src_fmt,
                        color_matrix: matrix,
                        src_stride: desc.input_format.stride,
                        out_format,
                        queue: VecDeque::with_capacity(4),
                        leases: AhbLeaseTable::new(),
                        eos: false,
                    })),
                });
            }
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
            request_zero_copy,
        )?;
        Ok(Self {
            backend: DecoderBackend::AndroidCodec(Box::new(codec)),
        })
    }

    /// Return whether this decoder is operating in zero-copy `AHardwareBuffer` output mode.
    #[must_use]
    pub fn is_zero_copy(&self) -> bool {
        match &self.backend {
            DecoderBackend::RawVideo(_) => false,
            DecoderBackend::RawVideoZeroCopy(_) => true,
            DecoderBackend::AndroidCodec(codec) => codec.is_zero_copy(),
        }
    }

    /// Return zero-copy lease statistics for desktop/diagnostic zero-copy backends.
    #[must_use]
    pub fn zero_copy_stats(&self) -> Option<ZeroCopyStats> {
        match &self.backend {
            DecoderBackend::RawVideoZeroCopy(raw) => Some(raw.leases.stats()),
            _ => None,
        }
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
            DecoderBackend::RawVideoZeroCopy(raw) => {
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
            DecoderBackend::RawVideoZeroCopy(_) => MediaStatus::ErrUnsupported,
            DecoderBackend::AndroidCodec(codec) => codec.read_frame(out_frame),
        }
    }

    /// Read one zero-copy `AHardwareBuffer` frame lease into `out_frame`.
    ///
    /// Returns [`MediaStatus::ErrUnsupported`] on decoders not created in zero-copy mode.
    pub fn read_ahb_frame(&mut self, out_frame: &mut UmeshuMediaAhbFrame) -> MediaStatus {
        match &mut self.backend {
            DecoderBackend::RawVideo(_) => MediaStatus::ErrUnsupported,
            DecoderBackend::RawVideoZeroCopy(raw) => {
                let Some(front) = raw.queue.pop_front() else {
                    *out_frame = UmeshuMediaAhbFrame {
                        acquire_fence_fd: -1,
                        flags: if raw.eos { UMESHU_PKT_EOS } else { 0 },
                        ..Default::default()
                    };
                    return if raw.eos {
                        MediaStatus::Eos
                    } else {
                        MediaStatus::TryAgain
                    };
                };
                let backing = front.bytes.into_boxed_slice();
                let handle = backing.as_ptr() as u64;
                let token = match raw.leases.acquire_slot(SimulatedAhbFrame { _backing: backing }) {
                    Ok(t) => t,
                    Err((_, sim)) => {
                        // Restore frame to front of queue on backpressure.
                        raw.queue.push_front(QueuedRawFrame {
                            bytes: sim._backing.into_vec(),
                            pts_100ns: front.pts_100ns,
                            duration_100ns: front.duration_100ns,
                            flags: front.flags,
                        });
                        return MediaStatus::TryAgain;
                    }
                };
                let width = raw.out_format.width;
                let height = raw.out_format.height.unsigned_abs();
                *out_frame = UmeshuMediaAhbFrame {
                    ahb_handle: handle,
                    release_token: token,
                    acquire_fence_fd: -1,
                    width,
                    height,
                    stride: raw.src_stride,
                    hal_format: pixel_format_to_hal_format(raw.src_format),
                    crop_left: 0,
                    crop_top: 0,
                    crop_right: width,
                    crop_bottom: height,
                    color_matrix: raw.color_matrix as u32,
                    flags: front.flags,
                    _pad0: 0,
                    pts_100ns: front.pts_100ns,
                    duration_100ns: front.duration_100ns,
                };
                MediaStatus::Ok
            }
            DecoderBackend::AndroidCodec(codec) => codec.read_ahb_frame(out_frame),
        }
    }

    /// Release a previously leased zero-copy `AHardwareBuffer` frame.
    ///
    /// On [`MediaStatus::Ok`], the decoder assumes ownership of `release_fence_fd`
    /// when it is non-negative. On error, the caller retains ownership.
    pub fn release_ahb_frame(&mut self, release_token: u64, release_fence_fd: i32) -> MediaStatus {
        match &mut self.backend {
            DecoderBackend::RawVideo(_) => MediaStatus::ErrUnsupported,
            DecoderBackend::RawVideoZeroCopy(raw) => {
                // Desktop mock path does not hold a kernel sync fence fd; validate lease only.
                let _ = release_fence_fd;
                match raw.leases.release_slot(release_token) {
                    Ok(_) => MediaStatus::Ok,
                    Err(_) => MediaStatus::ErrInvalid,
                }
            }
            DecoderBackend::AndroidCodec(codec) => {
                codec.release_ahb_frame(release_token, release_fence_fd)
            }
        }
    }

    /// Clear queued packets, reclaim active zero-copy leases, and reset EOS state.
    pub fn flush(&mut self) -> MediaStatus {
        match &mut self.backend {
            DecoderBackend::RawVideo(raw) => {
                raw.queue.clear();
                raw.eos = false;
                MediaStatus::Ok
            }
            DecoderBackend::RawVideoZeroCopy(raw) => {
                raw.leases.drain_all(|_| {});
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
            DecoderBackend::RawVideoZeroCopy(raw) => {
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
            DecoderBackend::RawVideoZeroCopy(raw) => raw.out_format,
            DecoderBackend::AndroidCodec(codec) => codec.output_format(),
        }
    }
}
