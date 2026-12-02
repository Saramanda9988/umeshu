/*
 * Umeshu native DirectSound audio mixer, resampler, and normalizer ABI.
 *
 * Loaded via dlopen() inside the Wine game process. All struct fields use
 * fixed-width types with explicit padding so 32-bit WoW64 and 64-bit ARM64
 * layouts are byte-for-byte identical.
 *
 * Must stay strictly synchronized with crates/umeshu-audio/src/lib.rs.
 */

#ifndef UMESHU_AUDIO_H
#define UMESHU_AUDIO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UMESHU_AUDIO_ABI_VERSION 1u

enum umeshu_audio_status {
    UMESHU_AUDIO_OK               = 0,
    UMESHU_AUDIO_ERR_INVALID_ARG  = -1,
    UMESHU_AUDIO_ERR_UNSUPPORTED  = -2,
    UMESHU_AUDIO_ERR_ABI_MISMATCH = -3,
};

enum umeshu_audio_sample_format {
    UMESHU_AUDIO_FMT_U8  = 0,
    UMESHU_AUDIO_FMT_S16 = 1,
    UMESHU_AUDIO_FMT_S24 = 2,
    UMESHU_AUDIO_FMT_S32 = 3,
    UMESHU_AUDIO_FMT_F32 = 4,
};

enum umeshu_audio_flags {
    UMESHU_AUDIO_FLAG_LOOPING       = 1u << 0,
    UMESHU_AUDIO_FLAG_USE_COMMITTED = 1u << 1,
    UMESHU_AUDIO_FLAG_APPLY_VOLUME  = 1u << 2,
    UMESHU_AUDIO_FLAG_AUDIBLE       = 1u << 3,
};

struct umeshu_audio_mix_desc {
    uint32_t abi_version;
    uint32_t flags;
    uint32_t src_format;
    uint32_t src_channels;
    uint32_t src_block_align;
    uint32_t dst_channels;
    uint32_t frames;
    uint32_t committed_len;
    uint32_t committed_mixpos;
    uint32_t main_len;
    uint32_t sec_mixpos;
    uint32_t _pad0;
    uint64_t committed_buf;
    uint64_t main_buf;
    uint64_t dst_buf;
    int64_t  freq_adjust_num;
    int64_t  freq_adjust_den;
    int64_t  freq_acc_num;
    float    vols[8];
    uint32_t out_adv_samples;
    uint32_t _pad1;
};

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct umeshu_audio_mix_desc) == 136u,
               "struct umeshu_audio_mix_desc must be 136 bytes");
#endif

uint32_t umeshu_audio_abi_version(void);
int32_t umeshu_audio_mix_buffer(struct umeshu_audio_mix_desc *desc);
int32_t umeshu_audio_norm_f32(const float *src, void *dst, uint32_t samples, uint32_t dst_format);

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_AUDIO_H */
