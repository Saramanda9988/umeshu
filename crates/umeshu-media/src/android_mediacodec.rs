//! Dynamic Android NDK `AMediaCodec` (`libmediandk.so`) backend.
//!
//! Loaded via `dlopen` at runtime on Android targets so the crate has no link-time
//! dependency on `libmediandk.so` and compiles cleanly on desktop hosts.

use crate::abi::{
    ColorMatrix, MediaCodec, MediaStatus, UmeshuMediaFormat, UmeshuMediaFrame, UmeshuMediaPacket,
};
#[cfg(any(target_os = "android", test))]
use core::ffi::CStr;

/// Probe runtime hardware decoding capabilities.
#[must_use]
pub fn has_mediacodec() -> bool {
    #[cfg(target_os = "android")]
    {
        imp::is_available()
    }
    #[cfg(not(target_os = "android"))]
    {
        false
    }
}

/// Bitmask of codecs backed by Android `AMediaCodec` when available.
#[must_use]
pub fn mediacodec_codec_mask() -> u32 {
    if !has_mediacodec() {
        return 0;
    }
    supported_mediacodec_mask()
}

/// Static capability bitmask of codecs mapped to Android API 33+ `AMediaCodec` MIME types.
pub(crate) const fn supported_mediacodec_mask() -> u32 {
    MediaCodec::H264.capability_mask_bit()
        | MediaCodec::Hevc.capability_mask_bit()
        | MediaCodec::Vp8.capability_mask_bit()
        | MediaCodec::Vp9.capability_mask_bit()
        | MediaCodec::Mpeg4.capability_mask_bit()
        | MediaCodec::Av1.capability_mask_bit()
        | MediaCodec::Aac.capability_mask_bit()
        | MediaCodec::Mp3.capability_mask_bit()
        | MediaCodec::Vorbis.capability_mask_bit()
        | MediaCodec::Opus.capability_mask_bit()
        | MediaCodec::Flac.capability_mask_bit()
}

/// Map a [`MediaCodec`] to its Android NDK `AMediaCodec` MIME type, if supported.
#[cfg(any(target_os = "android", test))]
#[must_use]
pub(crate) const fn codec_mime(codec: MediaCodec) -> Option<&'static CStr> {
    match codec {
        MediaCodec::H264 => Some(c"video/avc"),
        MediaCodec::Hevc => Some(c"video/hevc"),
        MediaCodec::Vp8 => Some(c"video/x-vnd.on2.vp8"),
        MediaCodec::Vp9 => Some(c"video/x-vnd.on2.vp9"),
        MediaCodec::Mpeg4 => Some(c"video/mp4v-es"),
        MediaCodec::Av1 => Some(c"video/av01"),
        MediaCodec::Aac => Some(c"audio/mp4a-latm"),
        MediaCodec::Mp3 => Some(c"audio/mpeg"),
        MediaCodec::Vorbis => Some(c"audio/vorbis"),
        MediaCodec::Opus => Some(c"audio/opus"),
        MediaCodec::Flac => Some(c"audio/flac"),
        _ => None,
    }
}

/// Platform `AMediaCodec` decoder instance.
pub struct MediaCodecDecoder {
    #[cfg(target_os = "android")]
    inner: imp::AndroidCodec,
    #[cfg(not(target_os = "android"))]
    _unused: (),
}

impl MediaCodecDecoder {
    /// Attempt to create an Android `AMediaCodec` decoder for `codec`.
    pub fn create(
        codec: MediaCodec,
        input_format: UmeshuMediaFormat,
        output_format: UmeshuMediaFormat,
        color_matrix: ColorMatrix,
        codec_data: &[u8],
    ) -> Result<Self, MediaStatus> {
        #[cfg(target_os = "android")]
        {
            let inner =
                imp::AndroidCodec::create(codec, input_format, output_format, color_matrix, codec_data)?;
            Ok(Self { inner })
        }
        #[cfg(not(target_os = "android"))]
        {
            let _ = (codec, input_format, output_format, color_matrix, codec_data);
            Err(MediaStatus::ErrNoBackend)
        }
    }

    /// Queue an encoded input packet into `AMediaCodec`.
    pub fn push_packet(&mut self, packet: &UmeshuMediaPacket, data: &[u8]) -> MediaStatus {
        #[cfg(target_os = "android")]
        {
            self.inner.push_packet(packet, data)
        }
        #[cfg(not(target_os = "android"))]
        {
            let _ = (packet, data);
            MediaStatus::ErrNoBackend
        }
    }

    /// Dequeue a decoded frame and write it into `out_frame`.
    pub fn read_frame(&mut self, out_frame: &mut UmeshuMediaFrame) -> MediaStatus {
        #[cfg(target_os = "android")]
        {
            self.inner.read_frame(out_frame)
        }
        #[cfg(not(target_os = "android"))]
        {
            let _ = out_frame;
            MediaStatus::ErrNoBackend
        }
    }

    /// Flush queued codec buffers.
    pub fn flush(&mut self) -> MediaStatus {
        #[cfg(target_os = "android")]
        {
            self.inner.flush()
        }
        #[cfg(not(target_os = "android"))]
        {
            MediaStatus::ErrNoBackend
        }
    }

    /// Signal end-of-stream so buffered frames can be drained.
    pub fn drain(&mut self) -> MediaStatus {
        #[cfg(target_os = "android")]
        {
            self.inner.drain()
        }
        #[cfg(not(target_os = "android"))]
        {
            MediaStatus::ErrNoBackend
        }
    }

    /// Query the current effective output format.
    #[must_use]
    pub fn output_format(&self) -> UmeshuMediaFormat {
        #[cfg(target_os = "android")]
        {
            self.inner.output_format()
        }
        #[cfg(not(target_os = "android"))]
        {
            UmeshuMediaFormat::default()
        }
    }
}

#[cfg(target_os = "android")]
mod imp {
    use crate::abi::{
        ColorMatrix, MediaCodec, MediaStatus, PixelFormat, UMESHU_MEDIA_ABI_VERSION,
        UMESHU_PKT_CONFIG_DATA, UMESHU_PKT_EOS, UMESHU_PKT_KEYFRAME, UmeshuMediaFormat,
        UmeshuMediaFrame, UmeshuMediaPacket, UmeshuVideoConvertDesc,
    };
    use crate::android_mediacodec::codec_mime;
    use crate::bitstream::{
        OpusHead, length_prefixed_to_annex_b, parse_av1c, parse_avcc, parse_hvcc, parse_opus_head,
    };
    use crate::color::{convert_video_raw, required_frame_bytes};
    use core::ffi::{CStr, c_char, c_void};
    use std::sync::OnceLock;

    const AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG: u32 = 2;
    const AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM: u32 = 4;
    const AMEDIACODEC_INFO_TRY_AGAIN_LATER: isize = -1;
    const AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED: isize = -2;
    const AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED: isize = -3;

    const COLOR_FORMAT_YUV420_PLANAR: i32 = 19;
    const COLOR_FORMAT_YUV420_SEMIPLANAR: i32 = 21;
    const COLOR_FORMAT_YUV420_FLEXIBLE: i32 = 0x7f42_0888;

    #[repr(C)]
    #[derive(Default)]
    struct AMediaCodecBufferInfo {
        offset: i32,
        size: i32,
        presentation_time_us: i64,
        flags: u32,
    }

    #[allow(non_snake_case)]
    struct MediaNdkApi {
        create_decoder_by_type: unsafe extern "C" fn(*const c_char) -> *mut c_void,
        delete_codec: unsafe extern "C" fn(*mut c_void) -> i32,
        configure: unsafe extern "C" fn(*mut c_void, *const c_void, *mut c_void, *mut c_void, u32) -> i32,
        start: unsafe extern "C" fn(*mut c_void) -> i32,
        stop: unsafe extern "C" fn(*mut c_void) -> i32,
        flush: unsafe extern "C" fn(*mut c_void) -> i32,
        dequeue_input_buffer: unsafe extern "C" fn(*mut c_void, i64) -> isize,
        get_input_buffer: unsafe extern "C" fn(*mut c_void, usize, *mut usize) -> *mut u8,
        queue_input_buffer: unsafe extern "C" fn(*mut c_void, usize, usize, usize, u64, u32) -> i32,
        dequeue_output_buffer:
            unsafe extern "C" fn(*mut c_void, *mut AMediaCodecBufferInfo, i64) -> isize,
        get_output_buffer: unsafe extern "C" fn(*mut c_void, usize, *mut usize) -> *mut u8,
        release_output_buffer: unsafe extern "C" fn(*mut c_void, usize, bool) -> i32,
        get_output_format: unsafe extern "C" fn(*mut c_void) -> *mut c_void,
        format_new: unsafe extern "C" fn() -> *mut c_void,
        format_delete: unsafe extern "C" fn(*mut c_void) -> i32,
        format_set_string: unsafe extern "C" fn(*mut c_void, *const c_char, *const c_char),
        format_set_int32: unsafe extern "C" fn(*mut c_void, *const c_char, i32),
        format_set_buffer: unsafe extern "C" fn(*mut c_void, *const c_char, *const c_void, usize),
        format_get_int32: unsafe extern "C" fn(*mut c_void, *const c_char, *mut i32) -> bool,
    }

    // SAFETY: Function pointers resolved from `libmediandk.so` are immutable process-wide symbols.
    unsafe impl Send for MediaNdkApi {}
    // SAFETY: Function pointers resolved from `libmediandk.so` are safe to share across threads.
    unsafe impl Sync for MediaNdkApi {}

    static API: OnceLock<Option<MediaNdkApi>> = OnceLock::new();

    unsafe fn sym<T: Copy>(handle: *mut c_void, name: &CStr) -> Option<T> {
        // SAFETY: `handle` is a valid `dlopen` handle and `name` is NUL-terminated.
        let ptr = unsafe { libc::dlsym(handle, name.as_ptr()) };
        if ptr.is_null() {
            return None;
        }
        // SAFETY: Caller supplies the exact `extern "C"` function pointer type matching `name`.
        Some(unsafe { core::mem::transmute_copy(&ptr) })
    }

    pub fn is_available() -> bool {
        load_api().is_some()
    }

    fn load_api() -> Option<&'static MediaNdkApi> {
        API.get_or_init(|| {
            // SAFETY: Dynamic lookup of Android's system `libmediandk.so` without link-time dependency.
            let handle = unsafe { libc::dlopen(c"libmediandk.so".as_ptr(), libc::RTLD_NOW | libc::RTLD_LOCAL) };
            if handle.is_null() {
                return None;
            }
            // SAFETY: Each symbol signature matches Android NDK `<media/NdkMediaCodec.h>` & `<media/NdkMediaFormat.h>`.
            unsafe {
                Some(MediaNdkApi {
                    create_decoder_by_type: sym(handle, c"AMediaCodec_createDecoderByType")?,
                    delete_codec: sym(handle, c"AMediaCodec_delete")?,
                    configure: sym(handle, c"AMediaCodec_configure")?,
                    start: sym(handle, c"AMediaCodec_start")?,
                    stop: sym(handle, c"AMediaCodec_stop")?,
                    flush: sym(handle, c"AMediaCodec_flush")?,
                    dequeue_input_buffer: sym(handle, c"AMediaCodec_dequeueInputBuffer")?,
                    get_input_buffer: sym(handle, c"AMediaCodec_getInputBuffer")?,
                    queue_input_buffer: sym(handle, c"AMediaCodec_queueInputBuffer")?,
                    dequeue_output_buffer: sym(handle, c"AMediaCodec_dequeueOutputBuffer")?,
                    get_output_buffer: sym(handle, c"AMediaCodec_getOutputBuffer")?,
                    release_output_buffer: sym(handle, c"AMediaCodec_releaseOutputBuffer")?,
                    get_output_format: sym(handle, c"AMediaCodec_getOutputFormat")?,
                    format_new: sym(handle, c"AMediaFormat_new")?,
                    format_delete: sym(handle, c"AMediaFormat_delete")?,
                    format_set_string: sym(handle, c"AMediaFormat_setString")?,
                    format_set_int32: sym(handle, c"AMediaFormat_setInt32")?,
                    format_set_buffer: sym(handle, c"AMediaFormat_setBuffer")?,
                    format_get_int32: sym(handle, c"AMediaFormat_getInt32")?,
                })
            }
        })
        .as_ref()
    }

    pub struct AndroidCodec {
        api: &'static MediaNdkApi,
        codec_ptr: *mut c_void,
        codec: MediaCodec,
        color_matrix: ColorMatrix,
        out_format: UmeshuMediaFormat,
        src_color_format: i32,
        src_stride: u32,
        src_slice_height: u32,
        nal_length_size: Option<usize>,
        scratch_in: Vec<u8>,
        eos_sent: bool,
        eos_reached: bool,
    }

    impl AndroidCodec {
        pub fn create(
            codec: MediaCodec,
            input_format: UmeshuMediaFormat,
            output_format: UmeshuMediaFormat,
            color_matrix: ColorMatrix,
            codec_data: &[u8],
        ) -> Result<Self, MediaStatus> {
            let api = load_api().ok_or(MediaStatus::ErrNoBackend)?;
            let mime = codec_mime(codec).ok_or(MediaStatus::ErrUnsupported)?;

            // SAFETY: `mime` is a valid static NUL-terminated string.
            let codec_ptr = unsafe { (api.create_decoder_by_type)(mime.as_ptr()) };
            if codec_ptr.is_null() {
                return Err(MediaStatus::ErrNoBackend);
            }
            // SAFETY: Allocates an `AMediaFormat` instance via `libmediandk.so`.
            let fmt = unsafe { (api.format_new)() };
            if fmt.is_null() {
                // SAFETY: Releases the codec allocated above.
                unsafe { (api.delete_codec)(codec_ptr) };
                return Err(MediaStatus::ErrBackend);
            }

            let mut nal_length_size = None;
            // SAFETY: `fmt` is a valid `AMediaFormat` pointer.
            unsafe {
                (api.format_set_string)(fmt, c"mime".as_ptr(), mime.as_ptr());
                if codec.is_video() {
                    let w = input_format.width.max(1) as i32;
                    let h = input_format.height.unsigned_abs().max(1) as i32;
                    (api.format_set_int32)(fmt, c"width".as_ptr(), w);
                    (api.format_set_int32)(fmt, c"height".as_ptr(), h);
                    (api.format_set_int32)(fmt, c"color-format".as_ptr(), COLOR_FORMAT_YUV420_FLEXIBLE);
                } else {
                    let sr = if input_format.sample_rate == 0 && codec == MediaCodec::Opus {
                        48_000
                    } else {
                        input_format.sample_rate.max(8000)
                    } as i32;
                    let ch = input_format.channels.clamp(1, 8) as i32;
                    (api.format_set_int32)(fmt, c"sample-rate".as_ptr(), sr);
                    (api.format_set_int32)(fmt, c"channel-count".as_ptr(), ch);
                }

                if !codec_data.is_empty() {
                    match codec {
                        MediaCodec::H264 => {
                            if let Some(avcc) = parse_avcc(codec_data) {
                                nal_length_size = Some(avcc.nal_length_size);
                                if !avcc.sps_annex_b.is_empty() {
                                    (api.format_set_buffer)(
                                        fmt,
                                        c"csd-0".as_ptr(),
                                        avcc.sps_annex_b.as_ptr().cast(),
                                        avcc.sps_annex_b.len(),
                                    );
                                }
                                if !avcc.pps_annex_b.is_empty() {
                                    (api.format_set_buffer)(
                                        fmt,
                                        c"csd-1".as_ptr(),
                                        avcc.pps_annex_b.as_ptr().cast(),
                                        avcc.pps_annex_b.len(),
                                    );
                                }
                            } else {
                                (api.format_set_buffer)(
                                    fmt,
                                    c"csd-0".as_ptr(),
                                    codec_data.as_ptr().cast(),
                                    codec_data.len(),
                                );
                            }
                        }
                        MediaCodec::Hevc => {
                            if let Some(hvcc) = parse_hvcc(codec_data) {
                                nal_length_size = Some(hvcc.nal_length_size);
                                (api.format_set_buffer)(
                                    fmt,
                                    c"csd-0".as_ptr(),
                                    hvcc.csd_annex_b.as_ptr().cast(),
                                    hvcc.csd_annex_b.len(),
                                );
                            } else {
                                (api.format_set_buffer)(
                                    fmt,
                                    c"csd-0".as_ptr(),
                                    codec_data.as_ptr().cast(),
                                    codec_data.len(),
                                );
                            }
                        }
                        MediaCodec::Av1 => {
                            // Android `video/av01` accepts `av1C` (or raw sequence header OBUs) in `csd-0`.
                            let _ = parse_av1c(codec_data);
                            (api.format_set_buffer)(
                                fmt,
                                c"csd-0".as_ptr(),
                                codec_data.as_ptr().cast(),
                                codec_data.len(),
                            );
                        }
                        MediaCodec::Opus => {
                            (api.format_set_buffer)(
                                fmt,
                                c"csd-0".as_ptr(),
                                codec_data.as_ptr().cast(),
                                codec_data.len(),
                            );
                            if let Some(opus) = parse_opus_head(codec_data) {
                                let pre_skip = opus.pre_skip_csd_bytes();
                                let pre_roll = OpusHead::default_seek_pre_roll_csd_bytes();
                                (api.format_set_buffer)(
                                    fmt,
                                    c"csd-1".as_ptr(),
                                    pre_skip.as_ptr().cast(),
                                    pre_skip.len(),
                                );
                                (api.format_set_buffer)(
                                    fmt,
                                    c"csd-2".as_ptr(),
                                    pre_roll.as_ptr().cast(),
                                    pre_roll.len(),
                                );
                            }
                        }
                        _ => {
                            (api.format_set_buffer)(
                                fmt,
                                c"csd-0".as_ptr(),
                                codec_data.as_ptr().cast(),
                                codec_data.len(),
                            );
                        }
                    }
                }
            }

            // SAFETY: Configures and starts the codec in software-buffer output mode (no ANativeWindow).
            let cfg_rc = unsafe { (api.configure)(codec_ptr, fmt, core::ptr::null_mut(), core::ptr::null_mut(), 0) };
            // SAFETY: Format object is no longer needed after `configure`.
            unsafe { (api.format_delete)(fmt) };
            if cfg_rc != 0 {
                // SAFETY: Releases codec on configure failure.
                unsafe { (api.delete_codec)(codec_ptr) };
                return Err(MediaStatus::ErrBackend);
            }
            // SAFETY: Starts the configured codec.
            if unsafe { (api.start)(codec_ptr) } != 0 {
                // SAFETY: Releases codec on start failure.
                unsafe { (api.delete_codec)(codec_ptr) };
                return Err(MediaStatus::ErrBackend);
            }

            let mut resolved_out = output_format;
            if codec.is_video() {
                resolved_out.codec = MediaCodec::RawVideo as u32;
                if resolved_out.pixel_format == PixelFormat::Unknown as u32 {
                    resolved_out.pixel_format = PixelFormat::Bgra as u32;
                }
                if resolved_out.width == 0 {
                    resolved_out.width = input_format.width;
                }
                if resolved_out.height == 0 {
                    resolved_out.height = input_format.height;
                }
            } else {
                resolved_out.codec = MediaCodec::RawAudio as u32;
                if resolved_out.sample_rate == 0 {
                    resolved_out.sample_rate = input_format.sample_rate;
                }
                if resolved_out.channels == 0 {
                    resolved_out.channels = input_format.channels;
                }
                if resolved_out.bits_per_sample == 0 {
                    resolved_out.bits_per_sample = 16;
                }
            }

            Ok(Self {
                api,
                codec_ptr,
                codec,
                color_matrix,
                out_format: resolved_out,
                src_color_format: COLOR_FORMAT_YUV420_SEMIPLANAR,
                src_stride: input_format.width,
                src_slice_height: input_format.height.unsigned_abs(),
                nal_length_size,
                scratch_in: Vec::new(),
                eos_sent: false,
                eos_reached: false,
            })
        }

        pub fn push_packet(&mut self, packet: &UmeshuMediaPacket, data: &[u8]) -> MediaStatus {
            let payload: &[u8] = if let Some(nal_len) = self.nal_length_size {
                if !data.is_empty() && length_prefixed_to_annex_b(data, nal_len, &mut self.scratch_in) {
                    &self.scratch_in
                } else {
                    data
                }
            } else {
                data
            };

            // SAFETY: `self.codec_ptr` is a started `AMediaCodec`.
            let idx = unsafe { (self.api.dequeue_input_buffer)(self.codec_ptr, 2_000) };
            if idx < 0 {
                return MediaStatus::TryAgain;
            }
            let mut cap = 0usize;
            // SAFETY: `idx` was just returned by `dequeue_input_buffer`.
            let dst = unsafe { (self.api.get_input_buffer)(self.codec_ptr, idx as usize, &mut cap) };
            if dst.is_null() || payload.len() > cap {
                return MediaStatus::ErrBackend;
            }
            if !payload.is_empty() {
                // SAFETY: `dst` has capacity `cap >= payload.len()`.
                unsafe { core::ptr::copy_nonoverlapping(payload.as_ptr(), dst, payload.len()) };
            }
            let mut flags = 0u32;
            if (packet.flags & UMESHU_PKT_CONFIG_DATA) != 0 {
                flags |= AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG;
            }
            if (packet.flags & UMESHU_PKT_EOS) != 0 {
                flags |= AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
                self.eos_sent = true;
            }
            let pts_us = (packet.pts_100ns / 10).max(0) as u64;
            // SAFETY: Queues the buffer `idx` back to `AMediaCodec`.
            let rc = unsafe {
                (self.api.queue_input_buffer)(
                    self.codec_ptr,
                    idx as usize,
                    0,
                    payload.len(),
                    pts_us,
                    flags,
                )
            };
            if rc == 0 {
                MediaStatus::Ok
            } else {
                MediaStatus::ErrBackend
            }
        }

        fn refresh_output_format(&mut self) {
            // SAFETY: Queries current `AMediaFormat` from active codec.
            let fmt = unsafe { (self.api.get_output_format)(self.codec_ptr) };
            if fmt.is_null() {
                return;
            }
            let mut val = 0i32;
            // SAFETY: `fmt` is a valid `AMediaFormat` returned by `get_output_format`.
            unsafe {
                if self.codec.is_video() {
                    let bottom_up = self.out_format.height < 0;
                    if (self.api.format_get_int32)(fmt, c"width".as_ptr(), &mut val) && val > 0 {
                        self.out_format.width = val as u32;
                    }
                    if (self.api.format_get_int32)(fmt, c"height".as_ptr(), &mut val) && val > 0 {
                        self.out_format.height = if bottom_up { -val } else { val };
                    }
                    if (self.api.format_get_int32)(fmt, c"stride".as_ptr(), &mut val) && val > 0 {
                        self.src_stride = val as u32;
                    } else {
                        self.src_stride = self.out_format.width;
                    }
                    if (self.api.format_get_int32)(fmt, c"slice-height".as_ptr(), &mut val) && val > 0 {
                        self.src_slice_height = val as u32;
                    } else {
                        self.src_slice_height = self.out_format.height.unsigned_abs();
                    }
                    if (self.api.format_get_int32)(fmt, c"color-format".as_ptr(), &mut val) {
                        self.src_color_format = val;
                    }
                } else {
                    if (self.api.format_get_int32)(fmt, c"sample-rate".as_ptr(), &mut val) && val > 0 {
                        self.out_format.sample_rate = val as u32;
                    }
                    if (self.api.format_get_int32)(fmt, c"channel-count".as_ptr(), &mut val) && val > 0 {
                        self.out_format.channels = val as u32;
                    }
                }
                (self.api.format_delete)(fmt);
            }
        }

        pub fn read_frame(&mut self, out_frame: &mut UmeshuMediaFrame) -> MediaStatus {
            if self.eos_reached {
                out_frame.size = 0;
                return MediaStatus::Eos;
            }
            let mut info = AMediaCodecBufferInfo::default();
            // SAFETY: Polls `AMediaCodec` for a decoded output buffer.
            let idx = unsafe { (self.api.dequeue_output_buffer)(self.codec_ptr, &mut info, 2_000) };
            if idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER || idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED {
                return MediaStatus::TryAgain;
            }
            if idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED {
                self.refresh_output_format();
                return MediaStatus::FormatChanged;
            }
            if idx < 0 {
                return MediaStatus::ErrBackend;
            }

            let mut out_cap = 0usize;
            // SAFETY: `idx` is a valid dequeued output buffer index.
            let src_ptr = unsafe { (self.api.get_output_buffer)(self.codec_ptr, idx as usize, &mut out_cap) };
            let offset = info.offset.max(0) as usize;
            let size = info.size.max(0) as usize;
            let is_eos = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;

            let status = if size == 0 && is_eos {
                self.eos_reached = true;
                out_frame.size = 0;
                out_frame.flags = UMESHU_PKT_EOS;
                MediaStatus::Eos
            } else if src_ptr.is_null() || offset.saturating_add(size) > out_cap {
                MediaStatus::ErrBackend
            } else if self.codec.is_video() {
                let dst_fmt = PixelFormat::from_u32(self.out_format.pixel_format).unwrap_or(PixelFormat::Bgra);
                let src_fmt = if self.src_color_format == COLOR_FORMAT_YUV420_PLANAR {
                    PixelFormat::I420
                } else {
                    PixelFormat::Nv12
                };
                let w = self.out_format.width;
                let h = self.out_format.height.unsigned_abs();
                let Some(req) = required_frame_bytes(dst_fmt, w, h, self.out_format.stride) else {
                    // SAFETY: Always release dequeued output buffer before returning.
                    unsafe { (self.api.release_output_buffer)(self.codec_ptr, idx as usize, false) };
                    return MediaStatus::ErrInvalid;
                };
                out_frame.size = req as u32;
                if (out_frame.capacity as usize) < req || out_frame.data == 0 {
                    // SAFETY: Release dequeued buffer; caller should retry with larger buffer.
                    unsafe { (self.api.release_output_buffer)(self.codec_ptr, idx as usize, false) };
                    return MediaStatus::ErrBufferTooSmall;
                }
                let y_stride = self.src_stride.max(w);
                let slice_h = self.src_slice_height.max(h);
                let y_bytes = (y_stride as usize).saturating_mul(slice_h as usize);
                let min_src_bytes = if src_fmt == PixelFormat::I420 {
                    let uv_stride = y_stride.div_ceil(2) as usize;
                    y_bytes.saturating_add(uv_stride.saturating_mul((slice_h as usize).div_ceil(2)).saturating_mul(2))
                } else {
                    y_bytes.saturating_add((y_stride as usize).saturating_mul((slice_h as usize).div_ceil(2)))
                };
                if size < min_src_bytes {
                    // SAFETY: Release dequeued buffer on truncated MediaCodec output.
                    unsafe { (self.api.release_output_buffer)(self.codec_ptr, idx as usize, false) };
                    return MediaStatus::ErrBackend;
                }
                // SAFETY: `offset + size <= out_cap` and `size >= min_src_bytes` verified above.
                let y_base = unsafe { src_ptr.add(offset) };
                // SAFETY: Chroma plane starts at `y_bytes` within `min_src_bytes <= size`.
                let uv_base = unsafe { y_base.add(y_bytes) };
                let v_base = if src_fmt == PixelFormat::I420 {
                    let uv_stride = y_stride.div_ceil(2) as usize;
                    // SAFETY: Planar I420 V plane follows U plane within `min_src_bytes <= size`.
                    unsafe { uv_base.add(uv_stride * (slice_h as usize).div_ceil(2)) as u64 }
                } else {
                    0
                };
                let conv = UmeshuVideoConvertDesc {
                    abi_version: UMESHU_MEDIA_ABI_VERSION,
                    src_format: src_fmt as u32,
                    dst_format: dst_fmt as u32,
                    color_matrix: self.color_matrix as u32,
                    width: w,
                    height: self.out_format.height,
                    src_stride_y: y_stride,
                    src_stride_uv: if src_fmt == PixelFormat::I420 { y_stride.div_ceil(2) } else { y_stride },
                    dst_stride: self.out_format.stride,
                    _pad0: 0,
                    src_y: y_base as u64,
                    src_u: uv_base as u64,
                    src_v: v_base,
                    dst: out_frame.data,
                    dst_size: out_frame.capacity,
                    _pad1: 0,
                };
                // SAFETY: `src_ptr` and `out_frame.data` have been validated for required bounds.
                let rc = unsafe { convert_video_raw(&conv) };
                if rc == MediaStatus::Ok {
                    out_frame.pts_100ns = info.presentation_time_us.saturating_mul(10);
                    out_frame.duration_100ns = 0;
                    out_frame.flags = if is_eos { UMESHU_PKT_EOS } else { UMESHU_PKT_KEYFRAME };
                    if is_eos {
                        self.eos_reached = true;
                    }
                }
                rc
            } else {
                out_frame.size = size as u32;
                if (out_frame.capacity as usize) < size || out_frame.data == 0 {
                    // SAFETY: Release dequeued buffer before returning.
                    unsafe { (self.api.release_output_buffer)(self.codec_ptr, idx as usize, false) };
                    return MediaStatus::ErrBufferTooSmall;
                }
                // SAFETY: Source and destination spans are validated above.
                unsafe {
                    core::ptr::copy_nonoverlapping(src_ptr.add(offset), out_frame.data as *mut u8, size);
                }
                out_frame.pts_100ns = info.presentation_time_us.saturating_mul(10);
                out_frame.duration_100ns = 0;
                out_frame.flags = if is_eos { UMESHU_PKT_EOS } else { 0 };
                if is_eos {
                    self.eos_reached = true;
                }
                MediaStatus::Ok
            };

            // SAFETY: Always release dequeued output buffer back to `AMediaCodec`.
            unsafe { (self.api.release_output_buffer)(self.codec_ptr, idx as usize, false) };
            status
        }

        pub fn flush(&mut self) -> MediaStatus {
            self.eos_sent = false;
            self.eos_reached = false;
            // SAFETY: Flushes active `AMediaCodec`.
            if unsafe { (self.api.flush)(self.codec_ptr) } == 0 {
                MediaStatus::Ok
            } else {
                MediaStatus::ErrBackend
            }
        }

        pub fn drain(&mut self) -> MediaStatus {
            if self.eos_sent {
                return MediaStatus::Ok;
            }
            let eos = UmeshuMediaPacket {
                data: 0,
                size: 0,
                flags: UMESHU_PKT_EOS,
                pts_100ns: 0,
                duration_100ns: 0,
            };
            self.push_packet(&eos, &[])
        }

        pub fn output_format(&self) -> UmeshuMediaFormat {
            self.out_format
        }
    }

    impl Drop for AndroidCodec {
        fn drop(&mut self) {
            // SAFETY: Stops and deletes the owned `AMediaCodec` instance exactly once.
            unsafe {
                let _ = (self.api.stop)(self.codec_ptr);
                let _ = (self.api.delete_codec)(self.codec_ptr);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mediacodec_mime_and_mask_include_av1_opus_flac() {
        assert_eq!(codec_mime(MediaCodec::Av1), Some(c"video/av01"));
        assert_eq!(codec_mime(MediaCodec::Opus), Some(c"audio/opus"));
        assert_eq!(codec_mime(MediaCodec::Flac), Some(c"audio/flac"));
        assert_eq!(codec_mime(MediaCodec::Bink), None);
        assert_eq!(codec_mime(MediaCodec::Smacker), None);

        let mask = supported_mediacodec_mask();
        for codec in [MediaCodec::Av1, MediaCodec::Opus, MediaCodec::Flac] {
            assert_ne!(mask & codec.capability_mask_bit(), 0);
        }
        for sw_only in [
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
            assert_eq!(mask & sw_only.capability_mask_bit(), 0);
        }
    }
}
