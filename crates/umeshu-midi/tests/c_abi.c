#include "umeshu_midi.h"
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>

#define OK(expr) assert((expr) == UMESHU_MIDI_OK)
#define INVALID(expr) assert((expr) == UMESHU_MIDI_ERR_INVALID_ARG)
#define NOTE_ON  0x643c9fu
#define NOTE_OFF 0x003c8fu

static float render(umeshu_midi_synth *s, unsigned frames)
{
    float output[8192];
    assert(frames <= 4096);
    for (unsigned i = 0; i < 2 * frames; ++i) output[i] = NAN;
    OK(umeshu_midi_render_f32(s, output, frames));
    float peak = 0;
    for (unsigned i = 0; i < 2 * frames; ++i) {
        assert(isfinite(output[i]));
        peak = fmaxf(peak, fabsf(output[i]));
    }
    return peak;
}

/* The synthetic tone is still sounding at a non-block-aligned stop. Exercise
 * a zero-frame event pump and callbacks that split the 64-frame window. */
static void check_fade(umeshu_midi_synth *s, unsigned command)
{
    float before[2 * 333], after[2 * 65];
    const uint8_t gm[] = {0xf0,0x7e,0x7f,9,1,0xf7};
    const uint8_t mute[] = {0xf0,0x7f,0x7f,4,1,0,0,0xf7};
    OK(umeshu_midi_short_msg(s, 0, NOTE_ON));
    OK(umeshu_midi_render_f32(s, before, 333));
    if (command == 0) OK(umeshu_midi_reset(s));
    if (command == 1) OK(umeshu_midi_short_msg(s, 0, 0x0078bf));
    if (command == 2) OK(umeshu_midi_sysex(s, 0, gm, sizeof(gm)));
    if (command == 3) OK(umeshu_midi_sysex(s, 0, mute, sizeof(mute)));
    if (command == 4) OK(umeshu_midi_set_gain(s, 0));
    OK(umeshu_midi_render_f32(s, NULL, 0));
    if (command == 0) OK(umeshu_midi_short_msg(s, 0, NOTE_ON));
    OK(umeshu_midi_render_f32(s, after, 13));
    OK(umeshu_midi_render_f32(s, after + 26, 52));
    for (unsigned ch = 0; ch < 2; ++ch) {
        float last = before[664 + ch];
        assert(fabsf(last) > 0.0001f);
        for (unsigned i = 0; i <= 64; ++i) {
            double window = (1 + cos(acos(-1.0) * i / 64)) / 2;
            assert(fabs(after[2 * i + ch] - last * window) < 1e-7);
        }
        assert(after[128 + ch] == 0);
    }
    if (command == 0) assert(render(s, 512) > 0.001f);
    OK(umeshu_midi_set_gain(s, 1));
    OK(umeshu_midi_sysex(s, 0, gm, sizeof(gm)));
    OK(umeshu_midi_short_msg(s, 0, NOTE_ON));
    assert(render(s, 512) > 0.001f);
    OK(umeshu_midi_reset(s));
    render(s, 64);
}

static void playback(umeshu_midi_synth *s)
{
    const uint8_t gm[] = {0xf0,0x7e,0x7f,9,1,0xf7};
    const uint8_t gs[] = {0xf0,0x41,0x10,0x42,0x12,0x40,0,0x7f,0,0x41,0xf7};
    const uint8_t xg[] = {0xf0,0x43,0x10,0x4c,0,0,0x7e,0,0xf7};
    const uint8_t mute[] = {0xf0,0x7f,0x7f,4,1,0,0,0xf7};
    const uint8_t ignored[] = {0xf0,0x7d,1,2,0xf7};
    assert(render(s, 777) == 0);
    OK(umeshu_midi_short_msg(s, 1, NOTE_ON));
    assert(render(s, 777) > 0.001f);
    OK(umeshu_midi_short_msg(s, 0, NOTE_OFF)); /* different group */
    OK(umeshu_midi_short_msg(s, 1, NOTE_OFF - 1)); /* different channel */
    OK(umeshu_midi_sysex(s, 0, gm, sizeof(gm)));
    OK(umeshu_midi_sysex(s, 1, ignored, sizeof(ignored)));
    assert(render(s, 4096) > 0.001f);
    assert(render(s, 4096) > 0.001f);
    OK(umeshu_midi_short_msg(s, 1, NOTE_OFF));
    assert(render(s, 128) > 0);
    render(s, 4096);
    assert(render(s, 512) < 0.0001f);

    const uint8_t *resets[] = {gm, gs, xg};
    const uint32_t sizes[] = {sizeof(gm), sizeof(gs), sizeof(xg)};
    for (int i = 0; i < 3; ++i) {
        OK(umeshu_midi_short_msg(s, 1, NOTE_ON));
        assert(render(s, 333) > 0.001f);
        OK(umeshu_midi_sysex(s, 1, resets[i], sizes[i]));
        render(s, 64);
        assert(render(s, 64) == 0);
    }
    OK(umeshu_midi_short_msg(s, 0, NOTE_ON));
    OK(umeshu_midi_short_msg(s, 1, NOTE_ON));
    OK(umeshu_midi_sysex(s, 0, mute, sizeof(mute)));
    assert(render(s, 333) > 0.001f);
    OK(umeshu_midi_sysex(s, 1, mute, sizeof(mute)));
    render(s, 64);
    assert(render(s, 269) == 0);
    OK(umeshu_midi_sysex(s, 1, gm, sizeof(gm)));
    OK(umeshu_midi_short_msg(s, 1, NOTE_ON));
    OK(umeshu_midi_set_gain(s, 0));
    render(s, 64);
    assert(render(s, 269) == 0);
    OK(umeshu_midi_set_gain(s, 1));
    assert(render(s, 333) > 0.001f);
    OK(umeshu_midi_reset(s));
    render(s, 64);
    assert(render(s, 713) == 0);
}

static void linear_gain(const char *path)
{
    umeshu_midi_synth *reference, *scaled;
    OK(umeshu_midi_synth_new(path, 24000, 1, &reference));
    OK(umeshu_midi_synth_new(path, 24000, 1, &scaled));
    // Both handles start the same note at the same sample. Scale only one.
    const uint8_t volume[] = {0xf0, 0x7f, 0x7f, 4, 1, 1, 64, 0xf7};
    OK(umeshu_midi_sysex(scaled, 0, volume, sizeof(volume)));
    OK(umeshu_midi_set_gain(scaled, 0.25f));
    OK(umeshu_midi_short_msg(reference, 0, NOTE_ON));
    OK(umeshu_midi_short_msg(scaled, 0, NOTE_ON));
    float base = render(reference, 2048);
    assert(base > 0.001f);
    assert(fabsf(render(scaled, 2048) / base - 0.25f * 8193 / 16383) < 0.00001f);
    umeshu_midi_synth_free(reference);
    umeshu_midi_synth_free(scaled);
}

static void channel_stop_preserves_other_channel_clock(const char *path)
{
    umeshu_midi_synth *reference, *both;
    float expected[2 * 512], mixed[2 * 512];
    OK(umeshu_midi_synth_new(path, 24000, 1, &reference));
    OK(umeshu_midi_synth_new(path, 24000, 1, &both));
    OK(umeshu_midi_short_msg(reference, 0, NOTE_ON));
    OK(umeshu_midi_short_msg(both, 0, NOTE_ON));
    OK(umeshu_midi_short_msg(both, 0, 0x645190)); /* separate pitch on channel 0 */
    OK(umeshu_midi_render_f32(reference, expected, 333));
    OK(umeshu_midi_render_f32(both, mixed, 333));
    float last = mixed[664];
    OK(umeshu_midi_short_msg(both, 0, 0x0078b0));
    OK(umeshu_midi_render_f32(reference, expected, 512));
    OK(umeshu_midi_render_f32(both, mixed, 512));
    assert(mixed[0] == last);
    /* After the partial native block and transition, compare phase as well as level. */
    for (unsigned i = 2 * 128; i < 2 * 512; ++i) assert(fabs(mixed[i] - expected[i]) < 1e-7);
    umeshu_midi_synth_free(reference);
    umeshu_midi_synth_free(both);
}

static void switch_group_bank(umeshu_midi_synth *s)
{
    OK(umeshu_midi_short_msg(s, 0, 0xcf)); /* program zero, bank zero */
    OK(umeshu_midi_short_msg(s, 0, NOTE_ON));
    assert(render(s, 512) > 0.001f);
    OK(umeshu_midi_short_msg(s, 0, 0x0100bf));
    OK(umeshu_midi_short_msg(s, 0, 0x0020bf)); /* pending bank 128, absent from fixture */
    OK(umeshu_midi_short_msg(s, 1, NOTE_ON));
    OK(umeshu_midi_short_msg(s, 1, 0x0078bf)); /* silence group 1 */
    render(s, 512);
    assert(render(s, 512) > 0.001f); /* group 0's active voice survived the transfer */
    OK(umeshu_midi_short_msg(s, 0, 0x0078bf));
    OK(umeshu_midi_short_msg(s, 0, NOTE_ON)); /* still uses program's original bank */
    assert(render(s, 512) > 0.001f);
    OK(umeshu_midi_short_msg(s, 0, 0x0078bf));
    OK(umeshu_midi_short_msg(s, 0, 0xcf)); /* now commit bank 128 */
    OK(umeshu_midi_short_msg(s, 0, NOTE_ON));
    render(s, 128);
    assert(render(s, 512) == 0);
    OK(umeshu_midi_short_msg(s, 0, 0x0000bf));
    OK(umeshu_midi_short_msg(s, 0, 0xcf));
}

struct concurrent { umeshu_midi_synth *s; atomic_bool done; };
static void *produce(void *arg)
{
    struct concurrent *test = arg;
    for (unsigned i = 0; i < 5000; ++i) {
        int32_t result;
        do {
            result = umeshu_midi_short_msg(test->s, 1, i % 2 ? NOTE_OFF : NOTE_ON);
        } while (result == UMESHU_MIDI_ERR_IO);
        OK(result);
    }
    atomic_store(&test->done, 1);
    return NULL;
}

static void queue_test(umeshu_midi_synth *s)
{
    for (int i = 0; i < 1024; ++i) OK(umeshu_midi_set_gain(s, 1));
    assert(umeshu_midi_reset(s) == UMESHU_MIDI_ERR_IO);
    OK(umeshu_midi_render_f32(s, NULL, 0));
    struct concurrent test = {.s = s, .done = 0};
    pthread_t producer;
    assert(pthread_create(&producer, NULL, produce, &test) == 0);
    do { render(s, 64); } while (!atomic_load(&test.done));
    assert(pthread_join(producer, NULL) == 0);
    render(s, 64);
    OK(umeshu_midi_reset(s));
    render(s, 64);
    assert(render(s, 64) == 0);
}

int main(int argc, char **argv)
{
    assert(argc == 3 && umeshu_midi_abi_version() == UMESHU_MIDI_ABI_VERSION);
    umeshu_midi_synth *s = (void *)1, *alias;
    INVALID(umeshu_midi_synth_new(NULL, 24000, 2, &s)); assert(!s);
    INVALID(umeshu_midi_synth_new("\xff", 24000, 2, &s));
    INVALID(umeshu_midi_synth_new(argv[1], 24000, 0, &s));
    INVALID(umeshu_midi_synth_new(argv[1], 24000, 17, &s));
    INVALID(umeshu_midi_synth_new(argv[1], 7999, 1, &s));
    INVALID(umeshu_midi_synth_new(argv[1], 192001, 1, &s));
    INVALID(umeshu_midi_synth_new(argv[1], 24000, 1, NULL));
    assert(umeshu_midi_synth_new("/missing-umeshu-midi.sf2", 24000, 2, &s) == UMESHU_MIDI_ERR_IO && !s);
    umeshu_midi_synth_free(NULL);
    INVALID(umeshu_midi_reset(NULL));
    OK(umeshu_midi_synth_new(argv[1], 192000, 16, &s));
    OK(umeshu_midi_short_msg(s, 15, NOTE_ON));
    assert(render(s, 4096) > 0.001f);
    umeshu_midi_synth_free(s);
    OK(umeshu_midi_synth_new(argv[1], 24000, 2, &s));
    INVALID(umeshu_midi_short_msg(s, 2, NOTE_ON));
    INVALID(umeshu_midi_short_msg(s, 0, 60));
    INVALID(umeshu_midi_short_msg(s, 0, 0x808090));
    INVALID(umeshu_midi_render_f32(s, NULL, 1));
    INVALID(umeshu_midi_set_gain(s, NAN));
    INVALID(umeshu_midi_set_gain(s, 10.01f));
    INVALID(umeshu_midi_sysex(s, 0, NULL, 2));
    INVALID(umeshu_midi_sysex(s, 0, (const uint8_t *)"\xf0\x01", 2));
    for (unsigned i = 0; i < 5; ++i) check_fade(s, i);
    linear_gain(argv[1]);
    channel_stop_preserves_other_channel_clock(argv[1]);
    switch_group_bank(s);
    playback(s);
    queue_test(s);

    /* A new handle reads the current bank bytes. An existing handle can
       continue playing after its source is overwritten. */
    FILE *file = fopen(argv[1], "wb"); assert(file);
    assert(fputs("this is not a valid SoundFont", file) >= 0 && fclose(file) == 0);
    assert(umeshu_midi_synth_new(argv[2], 8000, 1, &alias) < 0 && !alias);
    OK(umeshu_midi_short_msg(s, 1, NOTE_ON)); assert(render(s, 256) > 0.001f);
    umeshu_midi_synth_free(s);
    return 0;
}
