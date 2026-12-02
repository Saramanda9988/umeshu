#include "umeshu_audio.h"
#include <stddef.h>
#include <stdio.h>

_Static_assert(UMESHU_AUDIO_ABI_VERSION == 1u, "ABI version must be 1");
_Static_assert(sizeof(struct umeshu_audio_mix_desc) == 136u, "struct size must be 136");
_Static_assert(_Alignof(struct umeshu_audio_mix_desc) == 8u, "struct alignment must be 8");

_Static_assert(offsetof(struct umeshu_audio_mix_desc, abi_version) == 0u, "abi_version offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, flags) == 4u, "flags offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, src_format) == 8u, "src_format offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, src_channels) == 12u, "src_channels offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, src_block_align) == 16u, "src_block_align offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, dst_channels) == 20u, "dst_channels offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, frames) == 24u, "frames offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, committed_len) == 28u, "committed_len offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, committed_mixpos) == 32u, "committed_mixpos offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, main_len) == 36u, "main_len offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, sec_mixpos) == 40u, "sec_mixpos offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, _pad0) == 44u, "_pad0 offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, committed_buf) == 48u, "committed_buf offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, main_buf) == 56u, "main_buf offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, dst_buf) == 64u, "dst_buf offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, freq_adjust_num) == 72u, "freq_adjust_num offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, freq_adjust_den) == 80u, "freq_adjust_den offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, freq_acc_num) == 88u, "freq_acc_num offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, vols) == 96u, "vols offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, out_adv_samples) == 128u, "out_adv_samples offset");
_Static_assert(offsetof(struct umeshu_audio_mix_desc, _pad1) == 132u, "_pad1 offset");

int main(void)
{
    printf("abi_version=%u\n", (unsigned)UMESHU_AUDIO_ABI_VERSION);
    printf("fmt=%u,%u,%u,%u,%u\n",
           (unsigned)UMESHU_AUDIO_FMT_U8,
           (unsigned)UMESHU_AUDIO_FMT_S16,
           (unsigned)UMESHU_AUDIO_FMT_S24,
           (unsigned)UMESHU_AUDIO_FMT_S32,
           (unsigned)UMESHU_AUDIO_FMT_F32);
    printf("flags=%u,%u,%u,%u\n",
           (unsigned)UMESHU_AUDIO_FLAG_LOOPING,
           (unsigned)UMESHU_AUDIO_FLAG_USE_COMMITTED,
           (unsigned)UMESHU_AUDIO_FLAG_APPLY_VOLUME,
           (unsigned)UMESHU_AUDIO_FLAG_AUDIBLE);
    printf("size=%zu\n", sizeof(struct umeshu_audio_mix_desc));
    printf("align=%zu\n", _Alignof(struct umeshu_audio_mix_desc));
    printf("offsets=%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu,%zu\n",
           offsetof(struct umeshu_audio_mix_desc, abi_version),
           offsetof(struct umeshu_audio_mix_desc, flags),
           offsetof(struct umeshu_audio_mix_desc, src_format),
           offsetof(struct umeshu_audio_mix_desc, src_channels),
           offsetof(struct umeshu_audio_mix_desc, src_block_align),
           offsetof(struct umeshu_audio_mix_desc, dst_channels),
           offsetof(struct umeshu_audio_mix_desc, frames),
           offsetof(struct umeshu_audio_mix_desc, committed_len),
           offsetof(struct umeshu_audio_mix_desc, committed_mixpos),
           offsetof(struct umeshu_audio_mix_desc, main_len),
           offsetof(struct umeshu_audio_mix_desc, sec_mixpos),
           offsetof(struct umeshu_audio_mix_desc, _pad0),
           offsetof(struct umeshu_audio_mix_desc, committed_buf),
           offsetof(struct umeshu_audio_mix_desc, main_buf),
           offsetof(struct umeshu_audio_mix_desc, dst_buf),
           offsetof(struct umeshu_audio_mix_desc, freq_adjust_num),
           offsetof(struct umeshu_audio_mix_desc, freq_adjust_den),
           offsetof(struct umeshu_audio_mix_desc, freq_acc_num),
           offsetof(struct umeshu_audio_mix_desc, vols),
           offsetof(struct umeshu_audio_mix_desc, out_adv_samples),
           offsetof(struct umeshu_audio_mix_desc, _pad1));
    return 0;
}
