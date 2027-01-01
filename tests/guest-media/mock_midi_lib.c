/* Minimal in-process mock libumeshu_midi.dylib for testing the REAL
 * upstream/wine/dlls/wineaaudio.drv/midi.c WoW64 bridge.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct umeshu_midi_synth
{
    uint32_t last_short_msg;
    uint32_t sysex_len;
    uint8_t sysex_buf[64];
    float gain;
} umeshu_midi_synth;

static uint32_t g_last_sysex_len;
static uint8_t g_last_sysex[64];
static uint32_t g_last_short;

__attribute__((visibility("default")))
uint32_t umeshu_midi_abi_version(void) { return 1u; }

__attribute__((visibility("default")))
int32_t umeshu_midi_synth_new(const char *sf, uint32_t rate, uint32_t flags, umeshu_midi_synth **out)
{
    umeshu_midi_synth *s;
    (void)sf; (void)rate; (void)flags;
    if (!out) return -1;
    s = calloc(1, sizeof(*s));
    if (!s) return -3;
    s->gain = 1.0f;
    *out = s;
    return 0;
}

__attribute__((visibility("default")))
void umeshu_midi_synth_free(umeshu_midi_synth *s) { free(s); }

__attribute__((visibility("default")))
int32_t umeshu_midi_short_msg(umeshu_midi_synth *s, uint32_t port, uint32_t msg)
{
    (void)port;
    if (!s) return -1;
    s->last_short_msg = msg;
    g_last_short = msg;
    return 0;
}

__attribute__((visibility("default")))
int32_t umeshu_midi_sysex(umeshu_midi_synth *s, uint32_t port, const uint8_t *data, uint32_t len)
{
    (void)port;
    if (!s || !data || len < 2 || len > sizeof(s->sysex_buf)) return -1;
    memcpy(s->sysex_buf, data, len);
    s->sysex_len = len;
    memcpy(g_last_sysex, data, len);
    g_last_sysex_len = len;
    return 0;
}

__attribute__((visibility("default")))
int32_t umeshu_midi_reset(umeshu_midi_synth *s)
{
    if (!s) return -1;
    return 0;
}

__attribute__((visibility("default")))
int32_t umeshu_midi_render_f32(umeshu_midi_synth *s, float *out, uint32_t frames)
{
    uint32_t i;
    if (!s || !out) return -1;
    for (i = 0; i < frames * 2; ++i) out[i] = 0.25f * s->gain;
    return 0;
}

__attribute__((visibility("default")))
int32_t umeshu_midi_set_gain(umeshu_midi_synth *s, float gain)
{
    if (!s) return -1;
    s->gain = gain;
    return 0;
}

__attribute__((visibility("default")))
uint32_t mock_midi_last_sysex(uint8_t *out, uint32_t cap)
{
    uint32_t n = g_last_sysex_len < cap ? g_last_sysex_len : cap;
    if (out && n) memcpy(out, g_last_sysex, n);
    return g_last_sysex_len;
}

__attribute__((visibility("default")))
uint32_t mock_midi_last_short(void) { return g_last_short; }
