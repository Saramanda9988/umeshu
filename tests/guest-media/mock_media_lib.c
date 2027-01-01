/* Minimal in-process mock libumeshu_media.dylib for testing the REAL
 * upstream/wine/dlls/winegstreamer/umeshu_media_unix.c WoW64 bridge.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define UMESHU_MEDIA_ABI_VERSION 1u
#define UMESHU_MEDIA_OK 0
#define UMESHU_MEDIA_TRY_AGAIN 1
#define UMESHU_MEDIA_EOS 2
#define UMESHU_MEDIA_ERR_INVALID -1
#define UMESHU_MEDIA_ERR_BUFFER_TOO_SMALL -4

struct umeshu_media_caps
{
    uint32_t abi_version, has_mediacodec, supported_codec_mask, flags;
};

struct umeshu_media_format
{
    uint32_t codec, pixel_format, width;
    int32_t height;
    uint32_t sample_rate, channels, bits_per_sample, stride;
};

struct umeshu_decoder_create_desc
{
    uint32_t abi_version, color_matrix;
    struct umeshu_media_format input_format;
    struct umeshu_media_format output_format;
    uint64_t codec_data;
    uint32_t codec_data_len, _pad0;
};

struct umeshu_media_packet
{
    uint64_t data;
    uint32_t size, flags;
    int64_t pts_100ns;
    uint64_t duration_100ns;
};

struct umeshu_media_frame
{
    uint64_t data;
    uint32_t capacity, size;
    int64_t pts_100ns;
    uint64_t duration_100ns;
    uint32_t flags, _pad0;
};

typedef struct UmeshuMediaDecoder
{
    struct umeshu_media_format out_fmt;
    uint8_t *queued;
    uint32_t queued_size;
    uint32_t queued_flags;
    int64_t queued_pts;
    uint64_t queued_dur;
    int has_frame;
    int draining;
} UmeshuMediaDecoder;

__attribute__((visibility("default")))
uint32_t umeshu_media_abi_version(void)
{
    return UMESHU_MEDIA_ABI_VERSION;
}

__attribute__((visibility("default")))
int32_t umeshu_media_probe_caps(struct umeshu_media_caps *caps)
{
    if (!caps) return UMESHU_MEDIA_ERR_INVALID;
    caps->abi_version = UMESHU_MEDIA_ABI_VERSION;
    caps->has_mediacodec = 1;
    caps->supported_codec_mask = 0xff;
    caps->flags = 0;
    return UMESHU_MEDIA_OK;
}

__attribute__((visibility("default")))
int32_t umeshu_media_decoder_create(const struct umeshu_decoder_create_desc *desc, UmeshuMediaDecoder **out)
{
    UmeshuMediaDecoder *d;

    if (!desc || !out || desc->abi_version != UMESHU_MEDIA_ABI_VERSION)
        return UMESHU_MEDIA_ERR_INVALID;
    d = calloc(1, sizeof(*d));
    if (!d) return UMESHU_MEDIA_ERR_INVALID;
    d->out_fmt = desc->output_format;
    *out = d;
    return UMESHU_MEDIA_OK;
}

__attribute__((visibility("default")))
void umeshu_media_decoder_destroy(UmeshuMediaDecoder *d)
{
    if (!d) return;
    free(d->queued);
    free(d);
}

__attribute__((visibility("default")))
int32_t umeshu_media_decoder_push_packet(UmeshuMediaDecoder *d, const struct umeshu_media_packet *pkt)
{
    uint8_t *copy;
    uint32_t i;

    if (!d || !pkt || !pkt->data || !pkt->size)
        return UMESHU_MEDIA_ERR_INVALID;
    if (d->has_frame) return UMESHU_MEDIA_TRY_AGAIN;

    copy = malloc(pkt->size);
    if (!copy) return UMESHU_MEDIA_ERR_INVALID;
    /* Transform each byte deterministically (^ 0x5A) so test verifies real host read+write. */
    memcpy(copy, (const void *)(uintptr_t)pkt->data, pkt->size);
    for (i = 0; i < pkt->size; ++i) copy[i] ^= 0x5A;

    free(d->queued);
    d->queued = copy;
    d->queued_size = pkt->size;
    d->queued_pts = pkt->pts_100ns;
    d->queued_dur = pkt->duration_100ns;
    d->queued_flags = pkt->flags;
    d->has_frame = 1;
    return UMESHU_MEDIA_OK;
}

__attribute__((visibility("default")))
int32_t umeshu_media_decoder_read_frame(UmeshuMediaDecoder *d, struct umeshu_media_frame *frame)
{
    if (!d || !frame) return UMESHU_MEDIA_ERR_INVALID;
    if (!d->has_frame)
    {
        if (d->draining) { d->draining = 0; return UMESHU_MEDIA_EOS; }
        return UMESHU_MEDIA_TRY_AGAIN;
    }
    if (!frame->data || frame->capacity < d->queued_size)
    {
        frame->size = d->queued_size;
        return UMESHU_MEDIA_ERR_BUFFER_TOO_SMALL;
    }
    memcpy((void *)(uintptr_t)frame->data, d->queued, d->queued_size);
    frame->size = d->queued_size;
    frame->pts_100ns = d->queued_pts;
    frame->duration_100ns = d->queued_dur;
    frame->flags = d->queued_flags;
    d->has_frame = 0;
    return UMESHU_MEDIA_OK;
}

__attribute__((visibility("default")))
int32_t umeshu_media_decoder_flush(UmeshuMediaDecoder *d)
{
    if (!d) return UMESHU_MEDIA_ERR_INVALID;
    d->has_frame = 0;
    d->draining = 0;
    return UMESHU_MEDIA_OK;
}

__attribute__((visibility("default")))
int32_t umeshu_media_decoder_drain(UmeshuMediaDecoder *d)
{
    if (!d) return UMESHU_MEDIA_ERR_INVALID;
    d->draining = 1;
    return UMESHU_MEDIA_OK;
}

__attribute__((visibility("default")))
int32_t umeshu_media_decoder_get_output_format(const UmeshuMediaDecoder *d, struct umeshu_media_format *out)
{
    if (!d || !out) return UMESHU_MEDIA_ERR_INVALID;
    *out = d->out_fmt;
    return UMESHU_MEDIA_OK;
}
