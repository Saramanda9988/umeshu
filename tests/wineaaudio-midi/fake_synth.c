/* Test-only ABI v1 implementation loaded by the production dlopen path. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct umeshu_midi_synth { float gain; };
typedef struct umeshu_midi_synth synth;
static unsigned int creates, frees, resets, sysexes, last_msg;
unsigned int *fake_counts(void)
{
    static unsigned int counts[5];
    counts[0] = creates; counts[1] = frees; counts[2] = resets; counts[3] = sysexes; counts[4] = last_msg;
    return counts;
}
uint32_t umeshu_midi_abi_version(void) { return getenv("FAKE_BAD_ABI") ? 2 : 1; }
int32_t umeshu_midi_synth_new(const char *path, uint32_t rate, uint32_t groups, synth **out)
{
    assert(!strcmp(path, getenv("UMESHU_MIDI_SOUNDFONT")) && rate == 48000 && groups == 1);
    if (getenv("FAKE_BAD_BANK")) return -3;
    *out = calloc(1, sizeof(**out));
    assert(*out);
    ++creates;
    return 0;
}
void umeshu_midi_synth_free(synth *s) { ++frees; free(s); }
int32_t umeshu_midi_short_msg(synth *s, uint32_t group, uint32_t msg)
{
    assert(s && !group && (msg & 0x80)); last_msg = msg; return (msg & 0xff) >= 0xf0 ? -2 : 0;
}
int32_t umeshu_midi_sysex(synth *s, uint32_t group, const uint8_t *data, uint32_t size)
{
    assert(s && !group && size == 4 && !memcmp(data, "\xf0\x7d\x01\xf7", 4)); ++sysexes;
    return getenv("FAKE_UNKNOWN_SYSEX") ? -2 : 0;
}
int32_t umeshu_midi_reset(synth *s) { ++resets; s->gain = 1; return 0; }
int32_t umeshu_midi_render_f32(synth *s, float *out, uint32_t frames)
{
    if (getenv("FAKE_BAD_RENDER")) return -3;
    for (uint32_t i = 0; i < 2 * frames; i++) out[i] = s->gain;
    return 0;
}
#ifndef FAKE_NO_GAIN
int32_t umeshu_midi_set_gain(synth *s, float gain) { s->gain = gain; return 0; }
#endif
