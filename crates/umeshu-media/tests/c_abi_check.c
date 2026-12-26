#include <stddef.h>
#include <stdio.h>
#include "umeshu_media.h"

_Static_assert(sizeof(struct umeshu_media_caps) == 16, "umeshu_media_caps size");
_Static_assert(sizeof(struct umeshu_video_convert_desc) == 80, "umeshu_video_convert_desc size");
_Static_assert(sizeof(struct umeshu_media_format) == 32, "umeshu_media_format size");
_Static_assert(sizeof(struct umeshu_decoder_create_desc) == 88, "umeshu_decoder_create_desc size");
_Static_assert(sizeof(struct umeshu_media_packet) == 32, "umeshu_media_packet size");
_Static_assert(sizeof(struct umeshu_media_frame) == 40, "umeshu_media_frame size");
_Static_assert(sizeof(struct umeshu_media_ahb_frame) == 80, "umeshu_media_ahb_frame size");
_Static_assert(offsetof(struct umeshu_decoder_create_desc, flags) == 84, "decoder create flags offset");

#define CHECK_AHB_OFFSET(field, offset) _Static_assert(offsetof(struct umeshu_media_ahb_frame, field) == offset, #field)
CHECK_AHB_OFFSET(ahb_handle, 0);
CHECK_AHB_OFFSET(release_token, 8);
CHECK_AHB_OFFSET(acquire_fence_fd, 16);
CHECK_AHB_OFFSET(width, 20);
CHECK_AHB_OFFSET(height, 24);
CHECK_AHB_OFFSET(stride, 28);
CHECK_AHB_OFFSET(hal_format, 32);
CHECK_AHB_OFFSET(crop_left, 36);
CHECK_AHB_OFFSET(crop_top, 40);
CHECK_AHB_OFFSET(crop_right, 44);
CHECK_AHB_OFFSET(crop_bottom, 48);
CHECK_AHB_OFFSET(color_matrix, 52);
CHECK_AHB_OFFSET(flags, 56);
CHECK_AHB_OFFSET(_pad0, 60);
CHECK_AHB_OFFSET(pts_100ns, 64);
CHECK_AHB_OFFSET(duration_100ns, 72);

_Static_assert(sizeof(struct umeshu_audio_convert_desc) == 104, "audio descriptor size");
#define CHECK_OFFSET(field, offset) _Static_assert(offsetof(struct umeshu_audio_convert_desc, field) == offset, #field)
CHECK_OFFSET(abi_version, 0);
CHECK_OFFSET(src_format, 4);
CHECK_OFFSET(dst_format, 8);
CHECK_OFFSET(src_channels, 12);
CHECK_OFFSET(dst_channels, 16);
CHECK_OFFSET(frames, 20);
CHECK_OFFSET(src_planes, 24);
CHECK_OFFSET(dst, 88);
CHECK_OFFSET(dst_size, 96);
CHECK_OFFSET(_pad0, 100);

#define CHECK_VALUE(name, value) _Static_assert((name) == (value), #name)
CHECK_VALUE(UMESHU_CODEC_WMV1, 7);
CHECK_VALUE(UMESHU_CODEC_WMV2, 8);
CHECK_VALUE(UMESHU_CODEC_WMV3, 9);
CHECK_VALUE(UMESHU_CODEC_VC1, 10);
CHECK_VALUE(UMESHU_CODEC_MPEG1, 11);
CHECK_VALUE(UMESHU_CODEC_MPEG2, 12);
CHECK_VALUE(UMESHU_CODEC_THEORA, 13);
CHECK_VALUE(UMESHU_CODEC_CINEPAK, 14);
CHECK_VALUE(UMESHU_CODEC_INDEO, 15);
CHECK_VALUE(UMESHU_CODEC_AV1, 16);
CHECK_VALUE(UMESHU_CODEC_VP6, 17);
CHECK_VALUE(UMESHU_CODEC_MSVIDEO1, 18);
CHECK_VALUE(UMESHU_CODEC_MSRLE, 19);
CHECK_VALUE(UMESHU_CODEC_HUFFYUV, 20);
CHECK_VALUE(UMESHU_CODEC_UTVIDEO, 21);
CHECK_VALUE(UMESHU_CODEC_BINK, 22);
CHECK_VALUE(UMESHU_CODEC_SMACKER, 23);
CHECK_VALUE(UMESHU_CODEC_TRUEMOTION, 24);
CHECK_VALUE(UMESHU_CODEC_FLV1, 25);
CHECK_VALUE(UMESHU_CODEC_WMA, 104);
CHECK_VALUE(UMESHU_CODEC_MP2, 105);
CHECK_VALUE(UMESHU_CODEC_OPUS, 106);
CHECK_VALUE(UMESHU_CODEC_FLAC, 107);
CHECK_VALUE(UMESHU_CODEC_MASK_AV1, (1u << 22));
CHECK_VALUE(UMESHU_CODEC_MASK_VP6, (1u << 23));
CHECK_VALUE(UMESHU_CODEC_MASK_MSVIDEO1, (1u << 24));
CHECK_VALUE(UMESHU_CODEC_MASK_MSRLE, (1u << 25));
CHECK_VALUE(UMESHU_CODEC_MASK_HUFFYUV, (1u << 26));
CHECK_VALUE(UMESHU_CODEC_MASK_UTVIDEO, (1u << 27));
CHECK_VALUE(UMESHU_CODEC_MASK_BINK, (1u << 28));
CHECK_VALUE(UMESHU_CODEC_MASK_SMACKER, (1u << 29));
CHECK_VALUE(UMESHU_CODEC_MASK_OPUS, (1u << 30));
CHECK_VALUE(UMESHU_CODEC_MASK_FLAC, (1u << 31));
CHECK_VALUE(UMESHU_PIXFMT_BGR24, 9);
CHECK_VALUE(UMESHU_PIXFMT_RGB565, 10);
CHECK_VALUE(UMESHU_PIXFMT_RGB555, 11);
CHECK_VALUE(UMESHU_SAMPLE_UNKNOWN, 0);
CHECK_VALUE(UMESHU_SAMPLE_U8, 1);
CHECK_VALUE(UMESHU_SAMPLE_S16, 2);
CHECK_VALUE(UMESHU_SAMPLE_S24, 3);
CHECK_VALUE(UMESHU_SAMPLE_S32, 4);
CHECK_VALUE(UMESHU_SAMPLE_F32, 5);
CHECK_VALUE(UMESHU_SAMPLE_F64, 6);
CHECK_VALUE(UMESHU_SAMPLE_U8P, 11);
CHECK_VALUE(UMESHU_SAMPLE_S16P, 12);
CHECK_VALUE(UMESHU_SAMPLE_S32P, 13);
CHECK_VALUE(UMESHU_SAMPLE_F32P, 14);
CHECK_VALUE(UMESHU_SAMPLE_F64P, 15);
CHECK_VALUE(UMESHU_MEDIA_CAP_ZERO_COPY_AHB, (1u << 0));
CHECK_VALUE(UMESHU_DECODER_FLAG_ZERO_COPY_AHB, (1u << 0));

_Static_assert(_Generic(&umeshu_media_convert_audio,
                        int32_t (*)(const struct umeshu_audio_convert_desc *): 1, default: 0),
               "audio converter signature");
_Static_assert(_Generic(&umeshu_media_decoder_read_ahb_frame,
                        int32_t (*)(UmeshuMediaDecoder *, struct umeshu_media_ahb_frame *): 1, default: 0),
               "read_ahb_frame signature");
_Static_assert(_Generic(&umeshu_media_decoder_release_ahb_frame,
                        int32_t (*)(UmeshuMediaDecoder *, uint64_t, int32_t): 1, default: 0),
               "release_ahb_frame signature");

_Static_assert(_Generic(&umeshu_media_audio_pts_flush,
    int32_t (*)(UmeshuMediaAudioPtsTracker *): 1, default: 0), "PTS flush signature");
_Static_assert(_Generic(&umeshu_media_audio_pts_push,
    int32_t (*)(UmeshuMediaAudioPtsTracker *, int64_t): 1, default: 0), "PTS push signature");
_Static_assert(_Generic(&umeshu_media_audio_pts_correct,
    int32_t (*)(UmeshuMediaAudioPtsTracker *, int64_t *): 1, default: 0), "PTS correct signature");
_Static_assert(offsetof(UmeshuMediaAudioPtsTracker, packets) == 0, "PTS packet queue");
_Static_assert(offsetof(UmeshuMediaAudioPtsTracker, state) == 16, "PTS mode");

int main(void) {
    printf("tracker=%zu,%zu\n", sizeof(UmeshuMediaAudioPtsTracker), _Alignof(UmeshuMediaAudioPtsTracker));
    printf("abi=%u\n", (unsigned)UMESHU_MEDIA_ABI_VERSION);
    printf("caps=%zu,%zu\n", sizeof(struct umeshu_media_caps), offsetof(struct umeshu_media_caps, supported_codec_mask));
    printf("convert=%zu,%zu,%zu,%zu\n",
           sizeof(struct umeshu_video_convert_desc),
           offsetof(struct umeshu_video_convert_desc, src_y),
           offsetof(struct umeshu_video_convert_desc, dst),
           offsetof(struct umeshu_video_convert_desc, dst_size));
    printf("create=%zu,%zu,%zu,%zu\n",
           sizeof(struct umeshu_decoder_create_desc),
           offsetof(struct umeshu_decoder_create_desc, input_format),
           offsetof(struct umeshu_decoder_create_desc, output_format),
           offsetof(struct umeshu_decoder_create_desc, codec_data));
    printf("packet=%zu,%zu,%zu\n",
           sizeof(struct umeshu_media_packet),
           offsetof(struct umeshu_media_packet, flags),
           offsetof(struct umeshu_media_packet, pts_100ns));
    printf("frame=%zu,%zu,%zu\n",
           sizeof(struct umeshu_media_frame),
           offsetof(struct umeshu_media_frame, size),
           offsetof(struct umeshu_media_frame, pts_100ns));
    printf("ahb=%zu,%zu,%zu,%zu,%zu,%zu\n",
           sizeof(struct umeshu_media_ahb_frame),
           offsetof(struct umeshu_media_ahb_frame, release_token),
           offsetof(struct umeshu_media_ahb_frame, acquire_fence_fd),
           offsetof(struct umeshu_media_ahb_frame, hal_format),
           offsetof(struct umeshu_media_ahb_frame, pts_100ns),
           offsetof(struct umeshu_media_ahb_frame, duration_100ns));
    printf("create_flags=%zu,%u,%u\n",
           offsetof(struct umeshu_decoder_create_desc, flags),
           (unsigned)UMESHU_MEDIA_CAP_ZERO_COPY_AHB,
           (unsigned)UMESHU_DECODER_FLAG_ZERO_COPY_AHB);
    return 0;
}
