#ifndef UMESHU_MIDI_H
#define UMESHU_MIDI_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define UMESHU_MIDI_ABI_VERSION 1u
enum umeshu_midi_status { UMESHU_MIDI_OK = 0, UMESHU_MIDI_ERR_INVALID_ARG = -1,
                          UMESHU_MIDI_ERR_UNSUPPORTED = -2, UMESHU_MIDI_ERR_IO = -3 };
typedef struct umeshu_midi_synth umeshu_midi_synth;
uint32_t umeshu_midi_abi_version(void);

/* One producer (short_msg, sysex, reset, set_gain) and one render callback
 * may use a live handle concurrently. Events take effect in FIFO order at
 * render boundaries. A preallocated 1024-event queue keeps the callback
 * independent of producer scheduling. A full queue returns ERR_IO immediately;
 * the event was not accepted and may be retried after a render. Stop both
 * threads before freeing. Create/free outside the audio callback. All non-NULL
 * pointers must reference live, suitably aligned storage of the stated size.
 * Each handle decodes and owns one bank for all its channel groups. Free idle
 * handles to release sample memory. OxiSynth may allocate when processing a
 * note-on in the render callback, including growth of its voice pool. */
/* soundfont_path: NUL-terminated UTF-8 path to an SF2 or SF3 bank.
 * sample_rate: 8000..=192000. channel_groups: 1..=16, each adds 16 MIDI channels.
 * On success returns OK and stores a new synth in *out; otherwise *out = NULL. */
int32_t umeshu_midi_synth_new(const char *soundfont_path, uint32_t sample_rate,
                              uint32_t channel_groups, umeshu_midi_synth **out);
void umeshu_midi_synth_free(umeshu_midi_synth *synth); /* NULL allowed */
/* Packed like midiOutShortMsg: status | data1 << 8 | data2 << 16. A status byte
 * is required (no running status). channel_group selects channels [16*group, 16*group+15]. */
int32_t umeshu_midi_short_msg(umeshu_midi_synth *synth, uint32_t channel_group, uint32_t msg);
/* Complete SysEx F0 ... F7. GM System On, GS reset, XG reset and universal
 * master volume apply to the selected group. Other messages return OK. */
int32_t umeshu_midi_sysex(umeshu_midi_synth *synth, uint32_t channel_group,
                          const uint8_t *data, uint32_t len);
/* Stop every channel and reset its controllers. A sounding group fades its
 * last stereo output over 64 rendered frames before rendering a new attack.
 * Mode resets, channel All Sound Off (CC120), and zero master volume/output
 * gain also smooth the transition. A zero-frame render never consumes a fade. */
int32_t umeshu_midi_reset(umeshu_midi_synth *synth);
/* Render frames of interleaved stereo float32, overwriting out[0 .. 2*frames).
 * When frames is zero, out may be NULL and queued events are still processed. */
int32_t umeshu_midi_render_f32(umeshu_midi_synth *synth, float *out, uint32_t frames);
/* Linear output gain, 0.0 ..= 10.0, initially 1.0. */
int32_t umeshu_midi_set_gain(umeshu_midi_synth *synth, float gain);

#ifdef __cplusplus
}
#endif
#endif
