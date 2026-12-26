/*
 * Native ARM64 media decoding, PCM and pixel conversion C11 ABI for Umeshu.
 *
 * Loaded via `dlopen` inside the Wine game process (`winegstreamer.so` Unix library).
 * Must stay strictly synchronized with `crates/umeshu-media/src/abi.rs`.
 *
 * Constraints:
 * - Fixed-width integer fields only for identical 32-bit/64-bit struct layouts.
 * - Zero async runtime, zero signal handlers, no direct link dependency on `libmediandk.so`.
 */

#ifndef UMESHU_MEDIA_H
#define UMESHU_MEDIA_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UMESHU_MEDIA_ABI_VERSION 1u

/* Runtime capability flag bits for `umeshu_media_caps.flags`. */
#define UMESHU_MEDIA_CAP_ZERO_COPY_AHB (1u << 0)

/* Decoder creation flag bits for `umeshu_decoder_create_desc.flags`. */
#define UMESHU_DECODER_FLAG_ZERO_COPY_AHB (1u << 0)

/* Codec capability mask bit helpers for `umeshu_media_caps.supported_codec_mask`. */
#define UMESHU_CODEC_MASK_RAW_VIDEO (1u << 1)
#define UMESHU_CODEC_MASK_H264      (1u << 2)
#define UMESHU_CODEC_MASK_HEVC      (1u << 3)
#define UMESHU_CODEC_MASK_VP8       (1u << 4)
#define UMESHU_CODEC_MASK_VP9       (1u << 5)
#define UMESHU_CODEC_MASK_MPEG4     (1u << 6)
#define UMESHU_CODEC_MASK_RAW_AUDIO (1u << 16)
#define UMESHU_CODEC_MASK_AAC       (1u << 17)
#define UMESHU_CODEC_MASK_MP3       (1u << 18)
#define UMESHU_CODEC_MASK_VORBIS    (1u << 19)

#define UMESHU_CODEC_MASK_WMV1      (1u << 7)
#define UMESHU_CODEC_MASK_WMV2      (1u << 8)
#define UMESHU_CODEC_MASK_WMV3      (1u << 9)
#define UMESHU_CODEC_MASK_VC1       (1u << 10)
#define UMESHU_CODEC_MASK_MPEG1     (1u << 11)
#define UMESHU_CODEC_MASK_MPEG2     (1u << 12)
#define UMESHU_CODEC_MASK_THEORA    (1u << 13)
#define UMESHU_CODEC_MASK_CINEPAK   (1u << 14)
#define UMESHU_CODEC_MASK_INDEO     (1u << 15)
#define UMESHU_CODEC_MASK_WMA       (1u << 20)
#define UMESHU_CODEC_MASK_MP2       (1u << 21)
#define UMESHU_CODEC_MASK_AV1       (1u << 22)
#define UMESHU_CODEC_MASK_VP6       (1u << 23)
#define UMESHU_CODEC_MASK_MSVIDEO1  (1u << 24)
#define UMESHU_CODEC_MASK_MSRLE     (1u << 25)
#define UMESHU_CODEC_MASK_HUFFYUV   (1u << 26)
#define UMESHU_CODEC_MASK_UTVIDEO   (1u << 27)
#define UMESHU_CODEC_MASK_BINK      (1u << 28)
#define UMESHU_CODEC_MASK_SMACKER   (1u << 29)
#define UMESHU_CODEC_MASK_OPUS      (1u << 30)
#define UMESHU_CODEC_MASK_FLAC      (1u << 31)

enum umeshu_media_codec {
    UMESHU_CODEC_UNKNOWN = 0,
    UMESHU_CODEC_RAW_VIDEO = 1,
    UMESHU_CODEC_H264    = 2,
    UMESHU_CODEC_HEVC    = 3,
    UMESHU_CODEC_VP8     = 4,
    UMESHU_CODEC_VP9     = 5,
    UMESHU_CODEC_MPEG4   = 6,
    UMESHU_CODEC_WMV1    = 7,
    UMESHU_CODEC_WMV2    = 8,
    UMESHU_CODEC_WMV3    = 9,
    UMESHU_CODEC_VC1     = 10,
    UMESHU_CODEC_MPEG1   = 11,
    UMESHU_CODEC_MPEG2   = 12,
    UMESHU_CODEC_THEORA  = 13,
    UMESHU_CODEC_CINEPAK = 14,
    UMESHU_CODEC_INDEO   = 15,
    UMESHU_CODEC_AV1     = 16,
    UMESHU_CODEC_VP6     = 17, /* Covers VP6, VP6F, and VP6A */
    UMESHU_CODEC_MSVIDEO1 = 18,
    UMESHU_CODEC_MSRLE   = 19,
    UMESHU_CODEC_HUFFYUV = 20,
    UMESHU_CODEC_UTVIDEO = 21,
    UMESHU_CODEC_BINK    = 22,
    UMESHU_CODEC_SMACKER = 23,
    /* FFmpeg software-decode-only identifiers (no remaining bit in 32-bit supported_codec_mask). */
    UMESHU_CODEC_TRUEMOTION = 24,
    UMESHU_CODEC_FLV1    = 25,
    UMESHU_CODEC_RAW_AUDIO = 100,
    UMESHU_CODEC_AAC     = 101,
    UMESHU_CODEC_MP3     = 102,
    UMESHU_CODEC_VORBIS  = 103,
    UMESHU_CODEC_WMA     = 104,
    UMESHU_CODEC_MP2     = 105,
    UMESHU_CODEC_OPUS    = 106,
    UMESHU_CODEC_FLAC    = 107,
};

enum umeshu_pixel_format {
    UMESHU_PIXFMT_UNKNOWN = 0,
    UMESHU_PIXFMT_BGRA    = 1,
    UMESHU_PIXFMT_BGRX    = 2,
    UMESHU_PIXFMT_RGBA    = 3,
    UMESHU_PIXFMT_NV12    = 4,
    UMESHU_PIXFMT_I420    = 5,
    UMESHU_PIXFMT_YV12    = 6,
    UMESHU_PIXFMT_YUY2    = 7,
    UMESHU_PIXFMT_UYVY    = 8,
    UMESHU_PIXFMT_BGR24   = 9,
    UMESHU_PIXFMT_RGB565  = 10,
    UMESHU_PIXFMT_RGB555  = 11,
};

/* Multibyte PCM is little-endian. The P suffix denotes one plane per channel. */
enum umeshu_audio_sample_format {
    UMESHU_SAMPLE_UNKNOWN = 0,
    UMESHU_SAMPLE_U8      = 1,
    UMESHU_SAMPLE_S16     = 2,
    UMESHU_SAMPLE_S24     = 3,
    UMESHU_SAMPLE_S32     = 4,
    UMESHU_SAMPLE_F32     = 5,
    UMESHU_SAMPLE_F64     = 6,
    UMESHU_SAMPLE_U8P     = 11,
    UMESHU_SAMPLE_S16P    = 12,
    UMESHU_SAMPLE_S32P    = 13,
    UMESHU_SAMPLE_F32P    = 14,
    UMESHU_SAMPLE_F64P    = 15,
};

enum umeshu_color_matrix {
    UMESHU_COLOR_BT601_LIMITED = 0,
    UMESHU_COLOR_BT709_LIMITED = 1,
    UMESHU_COLOR_BT601_FULL    = 2,
};

enum umeshu_media_status {
    UMESHU_MEDIA_OK             = 0,
    UMESHU_MEDIA_TRY_AGAIN      = 1,
    UMESHU_MEDIA_EOS            = 2,
    UMESHU_MEDIA_FORMAT_CHANGED = 3,
    UMESHU_MEDIA_ERR_INVALID    = -1,
    UMESHU_MEDIA_ERR_UNSUPPORTED = -2,
    UMESHU_MEDIA_ERR_NO_BACKEND = -3,
    UMESHU_MEDIA_ERR_BUFFER_TOO_SMALL = -4,
    UMESHU_MEDIA_ERR_BACKEND    = -5,
};

enum umeshu_packet_flags {
    UMESHU_PKT_KEYFRAME    = 1u << 0,
    UMESHU_PKT_CONFIG_DATA = 1u << 1,
    UMESHU_PKT_EOS         = 1u << 2,
};

struct umeshu_media_caps {
    uint32_t abi_version;
    uint32_t has_mediacodec;
    uint32_t supported_codec_mask; /* bit (1u << codec_index) for supported decoders */
    uint32_t flags;
};

struct umeshu_video_convert_desc {
    uint32_t abi_version;
    uint32_t src_format;     /* umeshu_pixel_format */
    uint32_t dst_format;     /* umeshu_pixel_format */
    uint32_t color_matrix;   /* umeshu_color_matrix */
    uint32_t width;
    int32_t  height;         /* positive = top-down, negative = bottom-up (Windows DIB) */
    uint32_t src_stride_y;   /* 0 = tight width */
    uint32_t src_stride_uv;  /* 0 = default for format */
    uint32_t dst_stride;     /* 0 = tight stride for dst_format */
    uint32_t _pad0;
    uint64_t src_y;          /* const uint8_t* (or packed buffer for YUY2/UYVY) */
    uint64_t src_u;          /* const uint8_t* (or interleaved UV for NV12; 0 = contiguous after Y) */
    uint64_t src_v;          /* const uint8_t* (0 = contiguous after U) */
    uint64_t dst;            /* uint8_t* */
    uint32_t dst_size;       /* capacity of dst in bytes */
    uint32_t _pad1;
};

struct umeshu_audio_convert_desc {
    uint32_t abi_version;
    uint32_t src_format;      /* umeshu_audio_sample_format */
    uint32_t dst_format;      /* interleaved umeshu_audio_sample_format */
    uint32_t src_channels;    /* 1..8 */
    uint32_t dst_channels;    /* 1..8, or 0 to retain src_channels */
    uint32_t frames;          /* sample frames per channel */
    uint64_t src_planes[8];   /* plane 0 for interleaved, one per channel for planar */
    uint64_t dst;             /* uint8_t* */
    uint32_t dst_size;        /* capacity of dst in bytes */
    uint32_t _pad0;
};

struct umeshu_media_format {
    uint32_t codec;          /* umeshu_media_codec */
    uint32_t pixel_format;   /* umeshu_pixel_format for video, or 0 for audio */
    uint32_t width;
    int32_t  height;         /* negative = bottom-up output requested */
    uint32_t sample_rate;    /* audio Hz */
    uint32_t channels;       /* audio channels */
    uint32_t bits_per_sample;/* audio PCM bits (16 or 32) */
    uint32_t stride;         /* row stride in bytes if known */
};

struct umeshu_decoder_create_desc {
    uint32_t abi_version;
    uint32_t color_matrix;
    struct umeshu_media_format input_format;
    struct umeshu_media_format output_format;
    uint64_t codec_data;     /* optional const uint8_t* (avcC, hvcC, AudioSpecificConfig, etc.) */
    uint32_t codec_data_len;
    uint32_t flags;          /* UMESHU_DECODER_FLAG_* (0 preserves legacy CPU buffer mode) */
};

struct umeshu_media_packet {
    uint64_t data;           /* const uint8_t* */
    uint32_t size;
    uint32_t flags;          /* umeshu_packet_flags */
    int64_t  pts_100ns;      /* 100-nanosecond Wine timestamps */
    uint64_t duration_100ns;
};

struct umeshu_media_frame {
    uint64_t data;           /* uint8_t* caller-provided output buffer */
    uint32_t capacity;       /* IN: buffer size in bytes */
    uint32_t size;           /* OUT: bytes written (or required size on BUFFER_TOO_SMALL) */
    int64_t  pts_100ns;      /* OUT */
    uint64_t duration_100ns; /* OUT */
    uint32_t flags;          /* OUT */
    uint32_t _pad0;
};

/* Zero-copy AHardwareBuffer frame descriptor (fixed-width, zero implicit padding).
 *
 * Ownership contract:
 * - `ahb_handle` is a borrowed `AHardwareBuffer*` pointer value valid until
 *   `umeshu_media_decoder_release_ahb_frame`, `flush`, or `destroy`.
 *   Consumers MUST NOT call `AHardwareBuffer_release` on it directly.
 * - `acquire_fence_fd < 0` means ready immediately. When `>= 0`, ownership transfers
 *   to the consumer (wait on it or hand it to Vulkan, and close if not consumed).
 * - Passing `release_fence_fd >= 0` to `umeshu_media_decoder_release_ahb_frame`
 *   transfers ownership to the decoder ONLY when it returns `UMESHU_MEDIA_OK`.
 */
struct umeshu_media_ahb_frame {
    uint64_t ahb_handle;       /* borrowed Android AHardwareBuffer* pointer value */
    uint64_t release_token;    /* generational lease handle for release_ahb_frame */
    int32_t  acquire_fence_fd; /* < 0 = ready; >= 0 = consumer-owned sync fence fd */
    uint32_t width;            /* frame width in pixels */
    uint32_t height;           /* frame height in pixels */
    uint32_t stride;           /* row stride in bytes or pixels if known, else 0 */
    uint32_t hal_format;       /* Android HAL / AHardwareBuffer pixel format */
    uint32_t crop_left;
    uint32_t crop_top;
    uint32_t crop_right;
    uint32_t crop_bottom;
    uint32_t color_matrix;     /* umeshu_color_matrix */
    uint32_t flags;            /* umeshu_packet_flags (e.g. UMESHU_PKT_EOS) */
    uint32_t _pad0;            /* explicit padding for 8-byte alignment of pts_100ns */
    int64_t  pts_100ns;        /* 100-nanosecond Wine timestamp */
    uint64_t duration_100ns;
};

typedef struct UmeshuMediaDecoder UmeshuMediaDecoder;

uint32_t umeshu_media_abi_version(void);
int32_t umeshu_media_probe_caps(struct umeshu_media_caps *out_caps);
int32_t umeshu_media_convert_video(const struct umeshu_video_convert_desc *desc);
/* Source planes must be readable for all frames and disjoint from the writable
 * destination. With zero frames, the buffer addresses may be null.
 * Integer output saturates and rounds to the nearest PCM code (ties away from
 * zero); NaN maps to silence. Channels 0, 1, and 2 are left, right, and center
 * when downmixing to stereo. */
int32_t umeshu_media_convert_audio(const struct umeshu_audio_convert_desc *desc);
/* One tracker per FFmpeg wmalossless stream. Caller-owned, exclusive to one
 * decoder thread. Zero-initialize or call flush before use and on every seek.
 * The fields are private storage. All timestamps are in Wine's 100 ns units.
 *
 * Push once per successfully accepted packet (never on EAGAIN), then drain
 * available frames before sending the next packet. Pass INT64_MIN for a
 * missing timestamp, including the null packet that starts the final drain.
 * Correct each decoded frame's PTS in place, before conversion or splitting.
 * The first frame must carry packet 2's PTS to enable compensation. Ambiguous
 * streams pass through until flush. Each correction is capped at 1200 ms.
 * All functions return UMESHU_MEDIA_ERR_INVALID for null or misaligned
 * pointers. The frame PTS slot must be disjoint from the tracker. */
typedef struct UmeshuMediaAudioPtsTracker {
    int64_t packets[2];
    int64_t state;
} UmeshuMediaAudioPtsTracker;

int32_t umeshu_media_audio_pts_flush(UmeshuMediaAudioPtsTracker *tracker);
int32_t umeshu_media_audio_pts_push(UmeshuMediaAudioPtsTracker *tracker, int64_t packet_pts_100ns);
int32_t umeshu_media_audio_pts_correct(UmeshuMediaAudioPtsTracker *tracker, int64_t *frame_pts_100ns);

int32_t umeshu_media_decoder_create(const struct umeshu_decoder_create_desc *desc, UmeshuMediaDecoder **out_decoder);
void    umeshu_media_decoder_destroy(UmeshuMediaDecoder *decoder);
int32_t umeshu_media_decoder_push_packet(UmeshuMediaDecoder *decoder, const struct umeshu_media_packet *packet);
int32_t umeshu_media_decoder_read_frame(UmeshuMediaDecoder *decoder, struct umeshu_media_frame *out_frame);
int32_t umeshu_media_decoder_read_ahb_frame(UmeshuMediaDecoder *decoder, struct umeshu_media_ahb_frame *out_frame);
int32_t umeshu_media_decoder_release_ahb_frame(UmeshuMediaDecoder *decoder, uint64_t release_token, int32_t release_fence_fd);
int32_t umeshu_media_decoder_flush(UmeshuMediaDecoder *decoder);
int32_t umeshu_media_decoder_drain(UmeshuMediaDecoder *decoder);
int32_t umeshu_media_decoder_get_output_format(const UmeshuMediaDecoder *decoder, struct umeshu_media_format *out_format);

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_MEDIA_H */
