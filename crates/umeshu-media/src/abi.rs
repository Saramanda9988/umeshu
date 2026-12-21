//! Stable C11 ABI definitions matching `include/umeshu_media.h`.
//!
//! All structures use explicit fixed-width integers and explicit padding so
//! 32-bit and 64-bit layouts match byte-for-byte.

/// Current C ABI version returned by [`crate::umeshu_media_abi_version`].
pub const UMESHU_MEDIA_ABI_VERSION: u32 = 1;

/// Capability bit in [`UmeshuMediaCaps::flags`] indicating runtime zero-copy AHB decoding support.
pub const UMESHU_MEDIA_CAP_ZERO_COPY_AHB: u32 = 1 << 0;

/// Creation flag in [`UmeshuDecoderCreateDesc::flags`] requesting zero-copy `AHardwareBuffer` output.
pub const UMESHU_DECODER_FLAG_ZERO_COPY_AHB: u32 = 1 << 0;

/// Packet flag indicating a random-access keyframe (sync sample).
pub const UMESHU_PKT_KEYFRAME: u32 = 1 << 0;
/// Packet flag indicating out-of-band codec configuration data (CSD).
pub const UMESHU_PKT_CONFIG_DATA: u32 = 1 << 1;
/// Packet flag indicating end-of-stream.
pub const UMESHU_PKT_EOS: u32 = 1 << 2;

/// Media codec identifiers matching `enum umeshu_media_codec`.
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum MediaCodec {
    /// Unknown or unspecified codec.
    Unknown = 0,
    /// Uncompressed raw video frames.
    RawVideo = 1,
    /// H.264 / AVC video.
    H264 = 2,
    /// H.265 / HEVC video.
    Hevc = 3,
    /// VP8 video.
    Vp8 = 4,
    /// VP9 video.
    Vp9 = 5,
    /// MPEG-4 Part 2 video.
    Mpeg4 = 6,
    /// Windows Media Video 7.
    Wmv1 = 7,
    /// Windows Media Video 8.
    Wmv2 = 8,
    /// Windows Media Video 9.
    Wmv3 = 9,
    /// SMPTE VC-1 video.
    Vc1 = 10,
    /// MPEG-1 video.
    Mpeg1 = 11,
    /// MPEG-2 video.
    Mpeg2 = 12,
    /// Xiph Theora video.
    Theora = 13,
    /// Cinepak video.
    Cinepak = 14,
    /// Intel Indeo video.
    Indeo = 15,
    /// AV1 (AOMedia Video 1) video.
    Av1 = 16,
    /// On2 VP6 video (covers VP6, VP6F, and VP6A).
    Vp6 = 17,
    /// Microsoft Video 1 (CRAM/MSVC).
    MsVideo1 = 18,
    /// Microsoft RLE (MRLE) video.
    MsRle = 19,
    /// HuffYUV lossless video.
    Huffyuv = 20,
    /// Ut Video lossless codec.
    UtVideo = 21,
    /// RAD Game Tools Bink video.
    Bink = 22,
    /// RAD Game Tools Smacker video.
    Smacker = 23,
    /// Duck TrueMotion 1/2 video (FFmpeg software decode only; no dedicated mask bit).
    TrueMotion = 24,
    /// Sorenson Spark / Flash Video 1 (FFmpeg software decode only; no dedicated mask bit).
    Flv1 = 25,
    /// Uncompressed raw PCM audio.
    RawAudio = 100,
    /// Advanced Audio Coding (AAC).
    Aac = 101,
    /// MPEG-1/2 Layer III audio (MP3).
    Mp3 = 102,
    /// Xiph Vorbis audio.
    Vorbis = 103,
    /// Windows Media Audio.
    Wma = 104,
    /// MPEG Layer II audio.
    Mp2 = 105,
    /// IETF Opus audio.
    Opus = 106,
    /// Free Lossless Audio Codec (FLAC).
    Flac = 107,
}

impl MediaCodec {
    /// Decode a raw C `uint32_t` codec identifier.
    #[must_use]
    pub const fn from_u32(value: u32) -> Option<Self> {
        match value {
            0 => Some(Self::Unknown),
            1 => Some(Self::RawVideo),
            2 => Some(Self::H264),
            3 => Some(Self::Hevc),
            4 => Some(Self::Vp8),
            5 => Some(Self::Vp9),
            6 => Some(Self::Mpeg4),
            7 => Some(Self::Wmv1),
            8 => Some(Self::Wmv2),
            9 => Some(Self::Wmv3),
            10 => Some(Self::Vc1),
            11 => Some(Self::Mpeg1),
            12 => Some(Self::Mpeg2),
            13 => Some(Self::Theora),
            14 => Some(Self::Cinepak),
            15 => Some(Self::Indeo),
            16 => Some(Self::Av1),
            17 => Some(Self::Vp6),
            18 => Some(Self::MsVideo1),
            19 => Some(Self::MsRle),
            20 => Some(Self::Huffyuv),
            21 => Some(Self::UtVideo),
            22 => Some(Self::Bink),
            23 => Some(Self::Smacker),
            24 => Some(Self::TrueMotion),
            25 => Some(Self::Flv1),
            100 => Some(Self::RawAudio),
            101 => Some(Self::Aac),
            102 => Some(Self::Mp3),
            103 => Some(Self::Vorbis),
            104 => Some(Self::Wma),
            105 => Some(Self::Mp2),
            106 => Some(Self::Opus),
            107 => Some(Self::Flac),
            _ => None,
        }
    }

    /// Return the bit mask position for `umeshu_media_caps.supported_codec_mask`.
    #[must_use]
    pub const fn capability_mask_bit(self) -> u32 {
        match self {
            Self::Unknown => 0,
            Self::RawVideo => 1 << 1,
            Self::H264 => 1 << 2,
            Self::Hevc => 1 << 3,
            Self::Vp8 => 1 << 4,
            Self::Vp9 => 1 << 5,
            Self::Mpeg4 => 1 << 6,
            Self::Wmv1 => 1 << 7,
            Self::Wmv2 => 1 << 8,
            Self::Wmv3 => 1 << 9,
            Self::Vc1 => 1 << 10,
            Self::Mpeg1 => 1 << 11,
            Self::Mpeg2 => 1 << 12,
            Self::Theora => 1 << 13,
            Self::Cinepak => 1 << 14,
            Self::Indeo => 1 << 15,
            Self::RawAudio => 1 << 16,
            Self::Aac => 1 << 17,
            Self::Mp3 => 1 << 18,
            Self::Vorbis => 1 << 19,
            Self::Wma => 1 << 20,
            Self::Mp2 => 1 << 21,
            Self::Av1 => 1 << 22,
            Self::Vp6 => 1 << 23,
            Self::MsVideo1 => 1 << 24,
            Self::MsRle => 1 << 25,
            Self::Huffyuv => 1 << 26,
            Self::UtVideo => 1 << 27,
            Self::Bink => 1 << 28,
            Self::Smacker => 1 << 29,
            // No remaining bits in 32-bit `supported_codec_mask`; decoded via FFmpeg software path.
            Self::TrueMotion | Self::Flv1 => 0,
            Self::Opus => 1 << 30,
            Self::Flac => 1 << 31,
        }
    }

    /// Return whether this codec represents a video stream.
    #[must_use]
    pub const fn is_video(self) -> bool {
        matches!(
            self,
            Self::RawVideo
                | Self::H264
                | Self::Hevc
                | Self::Vp8
                | Self::Vp9
                | Self::Mpeg4
                | Self::Wmv1
                | Self::Wmv2
                | Self::Wmv3
                | Self::Vc1
                | Self::Mpeg1
                | Self::Mpeg2
                | Self::Theora
                | Self::Cinepak
                | Self::Indeo
                | Self::Av1
                | Self::Vp6
                | Self::MsVideo1
                | Self::MsRle
                | Self::Huffyuv
                | Self::UtVideo
                | Self::Bink
                | Self::Smacker
                | Self::TrueMotion
                | Self::Flv1
        )
    }

    /// Return whether this codec represents an audio stream.
    #[must_use]
    pub const fn is_audio(self) -> bool {
        matches!(
            self,
            Self::RawAudio
                | Self::Aac
                | Self::Mp3
                | Self::Vorbis
                | Self::Wma
                | Self::Mp2
                | Self::Opus
                | Self::Flac
        )
    }
}

/// Video pixel format identifiers matching `enum umeshu_pixel_format`.
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum PixelFormat {
    /// Unknown or unspecified pixel format.
    Unknown = 0,
    /// 32-bit BGRA (little-endian ARGB32 / Windows `MFVideoFormat_ARGB32`).
    Bgra = 1,
    /// 32-bit BGRX (opaque 32-bit RGB / Windows `MFVideoFormat_RGB32`).
    Bgrx = 2,
    /// 32-bit RGBA.
    Rgba = 3,
    /// Semi-planar 4:2:0 Y plane followed by interleaved UV plane.
    Nv12 = 4,
    /// Planar 4:2:0 Y, U, V planes in order.
    I420 = 5,
    /// Planar 4:2:0 Y, V, U planes in order.
    Yv12 = 6,
    /// Packed 4:2:2 `[Y0, U0, Y1, V0]`.
    Yuy2 = 7,
    /// Packed 4:2:2 `[U0, Y0, V0, Y1]`.
    Uyvy = 8,
    /// Packed blue, green, red bytes.
    Bgr24 = 9,
    /// Little-endian 5:6:5 RGB word.
    Rgb565 = 10,
    /// Little-endian 0:5:5:5 RGB word.
    Rgb555 = 11,
}

impl PixelFormat {
    /// Decode a raw C `uint32_t` pixel format identifier.
    #[must_use]
    pub const fn from_u32(value: u32) -> Option<Self> {
        match value {
            0 => Some(Self::Unknown),
            1 => Some(Self::Bgra),
            2 => Some(Self::Bgrx),
            3 => Some(Self::Rgba),
            4 => Some(Self::Nv12),
            5 => Some(Self::I420),
            6 => Some(Self::Yv12),
            7 => Some(Self::Yuy2),
            8 => Some(Self::Uyvy),
            9 => Some(Self::Bgr24),
            10 => Some(Self::Rgb565),
            11 => Some(Self::Rgb555),
            _ => None,
        }
    }
}

/// Little-endian PCM formats matching `enum umeshu_audio_sample_format`.
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum AudioSampleFormat {
    /// Unknown or unspecified sample format.
    Unknown = 0,
    /// Unsigned 8-bit PCM.
    U8 = 1,
    /// Signed 16-bit PCM.
    S16 = 2,
    /// Signed packed 24-bit PCM.
    S24 = 3,
    /// Signed 32-bit PCM.
    S32 = 4,
    /// 32-bit IEEE floating-point PCM.
    F32 = 5,
    /// 64-bit IEEE floating-point PCM.
    F64 = 6,
    /// Planar unsigned 8-bit PCM.
    U8p = 11,
    /// Planar signed 16-bit PCM.
    S16p = 12,
    /// Planar signed 32-bit PCM.
    S32p = 13,
    /// Planar 32-bit floating-point PCM.
    F32p = 14,
    /// Planar 64-bit floating-point PCM.
    F64p = 15,
}

impl AudioSampleFormat {
    /// Decode a raw C sample format identifier.
    #[must_use]
    pub const fn from_u32(value: u32) -> Option<Self> {
        match value {
            0 => Some(Self::Unknown),
            1 => Some(Self::U8),
            2 => Some(Self::S16),
            3 => Some(Self::S24),
            4 => Some(Self::S32),
            5 => Some(Self::F32),
            6 => Some(Self::F64),
            11 => Some(Self::U8p),
            12 => Some(Self::S16p),
            13 => Some(Self::S32p),
            14 => Some(Self::F32p),
            15 => Some(Self::F64p),
            _ => None,
        }
    }
}

/// YUV-to-RGB color matrix selection matching `enum umeshu_color_matrix`.
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
pub enum ColorMatrix {
    /// ITU-R BT.601 limited range (`Y: 16..235`, `UV: 16..240`).
    #[default]
    Bt601Limited = 0,
    /// ITU-R BT.709 limited range (`Y: 16..235`, `UV: 16..240`).
    Bt709Limited = 1,
    /// ITU-R BT.601 full range / JFIF (`Y, UV: 0..255`).
    Bt601Full = 2,
}

impl ColorMatrix {
    /// Decode a raw C `uint32_t` color matrix identifier.
    #[must_use]
    pub const fn from_u32(value: u32) -> Option<Self> {
        match value {
            0 => Some(Self::Bt601Limited),
            1 => Some(Self::Bt709Limited),
            2 => Some(Self::Bt601Full),
            _ => None,
        }
    }
}

/// Status codes returned by the C ABI matching `enum umeshu_media_status`.
#[repr(i32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum MediaStatus {
    /// Operation succeeded.
    Ok = 0,
    /// No output available or input queue temporarily full; retry later.
    TryAgain = 1,
    /// End-of-stream reached; no more frames will be produced.
    Eos = 2,
    /// Output format changed; query `umeshu_media_decoder_get_output_format`.
    FormatChanged = 3,
    /// Invalid argument, null pointer, or ABI version mismatch.
    ErrInvalid = -1,
    /// Requested codec, pixel format, or conversion pair is unsupported.
    ErrUnsupported = -2,
    /// No platform decoder backend is available for this codec.
    ErrNoBackend = -3,
    /// Caller output buffer is too small; required byte count reported in `size`.
    ErrBufferTooSmall = -4,
    /// Underlying platform decoder backend failed.
    ErrBackend = -5,
}

impl MediaStatus {
    /// Convert status code to its C `int32_t` representation.
    #[must_use]
    pub const fn as_i32(self) -> i32 {
        self as i32
    }
}

/// Runtime capability report matching `struct umeshu_media_caps`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuMediaCaps {
    /// ABI version implemented by the library.
    pub abi_version: u32,
    /// Non-zero if Android `AMediaCodec` (`libmediandk.so`) is available at runtime.
    pub has_mediacodec: u32,
    /// Bitmask of supported decoders (see [`MediaCodec::capability_mask_bit`]).
    pub supported_codec_mask: u32,
    /// Bitmask of `UMESHU_MEDIA_CAP_*` runtime capability flags.
    pub flags: u32,
}

/// Descriptor for single-frame video pixel conversion matching `struct umeshu_video_convert_desc`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuVideoConvertDesc {
    /// Must equal [`UMESHU_MEDIA_ABI_VERSION`].
    pub abi_version: u32,
    /// Source [`PixelFormat`] discriminant.
    pub src_format: u32,
    /// Destination [`PixelFormat`] discriminant.
    pub dst_format: u32,
    /// [`ColorMatrix`] discriminant for YUV-to-RGB conversions.
    pub color_matrix: u32,
    /// Frame width in pixels.
    pub width: u32,
    /// Frame height in pixels; positive = top-down, negative = bottom-up (Windows DIB).
    pub height: i32,
    /// Source Y (or packed) row stride in bytes, or `0` for tight stride.
    pub src_stride_y: u32,
    /// Source chroma plane row stride in bytes, or `0` for format default.
    pub src_stride_uv: u32,
    /// Destination row stride in bytes, or `0` for tight stride.
    pub dst_stride: u32,
    /// Explicit padding for 8-byte alignment.
    pub _pad0: u32,
    /// Source Y plane (or packed buffer) pointer as `u64`.
    pub src_y: u64,
    /// Source U plane (or interleaved UV for NV12) pointer as `u64`, or `0` for contiguous layout.
    pub src_u: u64,
    /// Source V plane pointer as `u64`, or `0` for contiguous layout.
    pub src_v: u64,
    /// Destination buffer pointer as `u64`.
    pub dst: u64,
    /// Destination buffer capacity in bytes.
    pub dst_size: u32,
    /// Explicit trailing padding.
    pub _pad1: u32,
}

/// PCM conversion parameters matching `struct umeshu_audio_convert_desc`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuAudioConvertDesc {
    /// Must equal [`UMESHU_MEDIA_ABI_VERSION`].
    pub abi_version: u32,
    /// Source [`AudioSampleFormat`] discriminant.
    pub src_format: u32,
    /// Interleaved destination [`AudioSampleFormat`] discriminant.
    pub dst_format: u32,
    /// Source channel count (1 through 8).
    pub src_channels: u32,
    /// Destination channel count (1 through 8), or zero to retain the source count.
    pub dst_channels: u32,
    /// Sample frames per channel.
    pub frames: u32,
    /// Readable plane addresses, one per planar channel or just plane zero for interleaved PCM.
    pub src_planes: [u64; 8],
    /// Address of the interleaved output buffer.
    pub dst: u64,
    /// Output capacity in bytes.
    pub dst_size: u32,
    /// Explicit trailing padding.
    pub _pad0: u32,
}

/// Media stream format matching `struct umeshu_media_format`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuMediaFormat {
    /// [`MediaCodec`] discriminant.
    pub codec: u32,
    /// [`PixelFormat`] discriminant for video, or `0` for audio.
    pub pixel_format: u32,
    /// Video frame width in pixels.
    pub width: u32,
    /// Video frame height in pixels; negative requests bottom-up output.
    pub height: i32,
    /// Audio sample rate in Hz.
    pub sample_rate: u32,
    /// Audio channel count.
    pub channels: u32,
    /// Audio PCM bit depth (typically 16 or 32).
    pub bits_per_sample: u32,
    /// Row stride in bytes when known, or `0` for tight packing.
    pub stride: u32,
}

/// Decoder creation parameters matching `struct umeshu_decoder_create_desc`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuDecoderCreateDesc {
    /// Must equal [`UMESHU_MEDIA_ABI_VERSION`].
    pub abi_version: u32,
    /// [`ColorMatrix`] discriminant for video output conversion.
    pub color_matrix: u32,
    /// Encoded or raw input stream format.
    pub input_format: UmeshuMediaFormat,
    /// Requested decoded output format.
    pub output_format: UmeshuMediaFormat,
    /// Optional pointer to out-of-band codec configuration (`avcC`, `hvcC`, ASC, etc.).
    pub codec_data: u64,
    /// Byte length of `codec_data`.
    pub codec_data_len: u32,
    /// Bitmask of `UMESHU_DECODER_FLAG_*` flags (`0` preserves legacy CPU buffer mode).
    pub flags: u32,
}

/// Encoded or raw input packet matching `struct umeshu_media_packet`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuMediaPacket {
    /// Pointer to packet bytes as `u64`.
    pub data: u64,
    /// Byte length of packet payload.
    pub size: u32,
    /// Bitmask of `UMESHU_PKT_*` flags.
    pub flags: u32,
    /// Presentation timestamp in 100-nanosecond Wine/Media Foundation units.
    pub pts_100ns: i64,
    /// Packet duration in 100-nanosecond units.
    pub duration_100ns: u64,
}

/// Decoded output frame buffer matching `struct umeshu_media_frame`.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuMediaFrame {
    /// Caller-provided destination buffer pointer as `u64`.
    pub data: u64,
    /// Input capacity of `data` in bytes.
    pub capacity: u32,
    /// Output bytes written, or required bytes on [`MediaStatus::ErrBufferTooSmall`].
    pub size: u32,
    /// Output presentation timestamp in 100-nanosecond units.
    pub pts_100ns: i64,
    /// Output duration in 100-nanosecond units.
    pub duration_100ns: u64,
    /// Output `UMESHU_PKT_*` flags.
    pub flags: u32,
    /// Explicit trailing padding.
    pub _pad0: u32,
}

/// Zero-copy `AHardwareBuffer` output frame matching `struct umeshu_media_ahb_frame`.
///
/// `ahb_handle` is a borrowed Android `AHardwareBuffer*` pointer value valid only until
/// `umeshu_media_decoder_release_ahb_frame`, `flush`, or `destroy`. Consumers must not
/// call `AHardwareBuffer_release` on it directly.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct UmeshuMediaAhbFrame {
    /// Borrowed Android `AHardwareBuffer*` raw pointer value.
    pub ahb_handle: u64,
    /// Generational lease handle passed back to `umeshu_media_decoder_release_ahb_frame`.
    pub release_token: u64,
    /// Sync fence file descriptor (`< 0` = ready; `>= 0` = consumer takes ownership).
    pub acquire_fence_fd: i32,
    /// Frame width in pixels.
    pub width: u32,
    /// Frame height in pixels.
    pub height: u32,
    /// Row stride if known, or `0` for opaque/private buffers.
    pub stride: u32,
    /// Android HAL / `AHardwareBuffer` pixel format value.
    pub hal_format: u32,
    /// Crop rectangle left coordinate (inclusive).
    pub crop_left: u32,
    /// Crop rectangle top coordinate (inclusive).
    pub crop_top: u32,
    /// Crop rectangle right coordinate (exclusive).
    pub crop_right: u32,
    /// Crop rectangle bottom coordinate (exclusive).
    pub crop_bottom: u32,
    /// [`ColorMatrix`] discriminant describing the frame's color space.
    pub color_matrix: u32,
    /// Output `UMESHU_PKT_*` flags.
    pub flags: u32,
    /// Explicit padding for 8-byte alignment of `pts_100ns`.
    pub _pad0: u32,
    /// Output presentation timestamp in 100-nanosecond units.
    pub pts_100ns: i64,
    /// Output duration in 100-nanosecond units.
    pub duration_100ns: u64,
}

const _: () = {
    assert!(size_of::<UmeshuAudioConvertDesc>() == 104);
    assert!(size_of::<UmeshuMediaCaps>() == 16);
    assert!(size_of::<UmeshuVideoConvertDesc>() == 80);
    assert!(size_of::<UmeshuMediaFormat>() == 32);
    assert!(size_of::<UmeshuDecoderCreateDesc>() == 88);
    assert!(size_of::<UmeshuMediaPacket>() == 32);
    assert!(size_of::<UmeshuMediaFrame>() == 40);
    assert!(size_of::<UmeshuMediaAhbFrame>() == 80);
};
