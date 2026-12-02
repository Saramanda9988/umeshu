#include <stddef.h>
#include <stdio.h>
#include "umeshu_media.h"

_Static_assert(sizeof(struct umeshu_media_caps) == 16, "umeshu_media_caps size");
_Static_assert(sizeof(struct umeshu_video_convert_desc) == 80, "umeshu_video_convert_desc size");
_Static_assert(sizeof(struct umeshu_media_format) == 32, "umeshu_media_format size");
_Static_assert(sizeof(struct umeshu_decoder_create_desc) == 88, "umeshu_decoder_create_desc size");
_Static_assert(sizeof(struct umeshu_media_packet) == 32, "umeshu_media_packet size");
_Static_assert(sizeof(struct umeshu_media_frame) == 40, "umeshu_media_frame size");

int main(void) {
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
