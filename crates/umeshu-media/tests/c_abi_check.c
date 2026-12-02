#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "umeshu_media.h"

_Static_assert(sizeof(struct umeshu_media_caps) == 16, "umeshu_media_caps size");
_Static_assert(sizeof(struct umeshu_video_convert_desc) == 80, "umeshu_video_convert_desc size");
_Static_assert(sizeof(struct umeshu_media_format) == 32, "umeshu_media_format size");
_Static_assert(sizeof(struct umeshu_decoder_create_desc) == 88, "umeshu_decoder_create_desc size");
_Static_assert(sizeof(struct umeshu_media_packet) == 32, "umeshu_media_packet size");
_Static_assert(sizeof(struct umeshu_media_frame) == 40, "umeshu_media_frame size");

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
CHECK_VALUE(UMESHU_CODEC_WMA, 104);
CHECK_VALUE(UMESHU_CODEC_MP2, 105);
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

_Static_assert(_Generic(&umeshu_media_convert_audio,
                        int32_t (*)(const struct umeshu_audio_convert_desc *): 1, default: 0),
               "audio converter signature");

int main(void) {
    const uint8_t left[] = {0, 255}, right[] = {128, 64};
    const uint8_t expected[] = {0, 0x80, 0, 0, 0, 0x7f, 0, 0xc0};
    uint8_t pcm[sizeof(expected)];
    struct umeshu_audio_convert_desc audio = {
        .abi_version = UMESHU_MEDIA_ABI_VERSION,
        .src_format = UMESHU_SAMPLE_U8P, .dst_format = UMESHU_SAMPLE_S16,
        .src_channels = 2, .frames = 2,
        .src_planes = {(uintptr_t)left, (uintptr_t)right},
        .dst = (uintptr_t)pcm, .dst_size = sizeof(pcm),
    };
    if (umeshu_media_convert_audio(&audio) != UMESHU_MEDIA_OK ||
        memcmp(pcm, expected, sizeof(expected)) != 0) {
        fputs("planar U8 to interleaved S16 conversion failed\n", stderr);
        return 1;
    }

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
    return 0;
}
