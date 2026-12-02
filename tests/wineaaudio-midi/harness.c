/* Host probe for the patched Unix call, not a reimplementation of dispatch. */
#include <aaudio/AAudio.h>
#include <assert.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "winternl.h"
#include "mmddk.h"
#include "../mmdevapi/unixlib.h"
#include "midi.h"

struct AAudioStreamBuilderStruct { int mode; };
struct AAudioStreamStruct { int active; };
static AAudioStreamBuilder builder;
static AAudioStream stream;
static AAudioStream_dataCallback render;
static AAudioStream_errorCallback disconnect;
static atomic_uint starts, stops, closes, mode_fallbacks;
static atomic_int fail_start;
static unsigned int *(*counts)(void);

void aaudio_midi_get_settings(unsigned int *rate, unsigned int *frames, aaudio_performance_mode_t *mode)
{
    *rate = 48000; *frames = 720; *mode = AAUDIO_PERFORMANCE_MODE_POWER_SAVING;
}
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **b) { *b = &builder; return 0; }
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b) { return 0; }
#define EXPECT(name, value) void AAudioStreamBuilder_set##name(AAudioStreamBuilder *b, int32_t v) { assert(v == (value)); }
EXPECT(Direction, AAUDIO_DIRECTION_OUTPUT)
EXPECT(SharingMode, AAUDIO_SHARING_MODE_SHARED)
EXPECT(Format, AAUDIO_FORMAT_PCM_FLOAT)
EXPECT(ChannelCount, 2)
EXPECT(SampleRate, 48000)
EXPECT(FramesPerDataCallback, 720)
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, int32_t v) { b->mode = v; }
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback cb, void *user)
{ assert(!user); render = cb; }
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback cb, void *user)
{ assert(!user); disconnect = cb; }
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **s)
{
    assert(!stream.active);
    if (b->mode == AAUDIO_PERFORMANCE_MODE_POWER_SAVING) { ++mode_fallbacks; return -1; }
    assert(b->mode == AAUDIO_PERFORMANCE_MODE_NONE);
    stream.active = 1; *s = &stream; return 0;
}
aaudio_result_t AAudioStream_requestStart(AAudioStream *s) { assert(s->active); ++starts; return fail_start ? -1 : 0; }
aaudio_result_t AAudioStream_requestStop(AAudioStream *s) { assert(s->active); ++stops; return 0; }
aaudio_result_t AAudioStream_close(AAudioStream *s) { assert(s->active); s->active = 0; ++closes; return 0; }
const char *AAudio_convertResultToText(aaudio_result_t r) { return "fake"; }

struct block
{
    UINT err;
    DWORD vol;
    MIDIOUTCAPSW caps;
    MIDIOPENDESC desc;
    MIDIHDR hdr;
    struct notify_context n;
    struct { UINT device, callback, instance, node, ids, stream, id; } desc32;
    struct { UINT data, len, recorded, user, flags, next, reserved, offset, reserved2[8]; } hdr32;
    struct { BOOL send; WORD id, msg; UINT p1, p2, cb, flags, device, instance; } n32;
    uint8_t bytes[4];
};
static struct block *b;
static int wow;
#define PTR(p) ((uintptr_t)(p))
#define PTR32(p) ((UINT)PTR(p))

static UINT send(UINT id, UINT msg, uintptr_t one, uintptr_t two, UINT notification)
{
    if (wow)
    {
        UINT args[] = {id, msg, 0, one, two, PTR32(&b->err), PTR32(&b->n32)};
        assert(!aaudio_wow64_midi_out_message(args));
        assert(b->n32.send == !!notification);
        if (notification)
        {
            assert(!b->n32.id && b->n32.msg == notification && b->n32.cb == 0xabcdef01 && b->n32.instance == 0xedcba987);
            assert(b->n32.device == 0x1234 && b->n32.flags == HIWORD(CALLBACK_FUNCTION));
            assert(!b->n32.p2 && b->n32.p1 == (notification == MOM_DONE ? one : 0));
        }
    }
    else
    {
        struct midi_out_message_params args = {id, msg, 0, one, two, &b->err, &b->n};
        assert(!aaudio_midi_out_message(&args));
        assert(b->n.send_notify == !!notification);
        if (notification)
        {
            assert(!b->n.dev_id && b->n.msg == notification && b->n.callback == PTR(&b->desc) && b->n.instance == PTR(b));
            assert(b->n.device == (HANDLE)0x1234 && b->n.flags == HIWORD(CALLBACK_FUNCTION));
            assert(!b->n.param_2 && b->n.param_1 == (notification == MOM_DONE ? one : 0));
        }
    }
    return b->err;
}
#define MSG(m, one, two, note) send(0, MODM_##m, PTR(one), PTR(two), note)
static void *waiter(void *arg)
{
    BOOL quit = FALSE;
    struct midi_notify_wait_params params = {&quit, NULL}; /* WoW64 caller needs no async notification. */
    assert(!aaudio_midi_notify_wait(&params) && quit);
    return NULL;
}
static void levels(float l, float r)
{
    float samples[4] = {-1, -1, -1, -1};
    assert(render(&stream, NULL, samples, 2) == AAUDIO_CALLBACK_RESULT_CONTINUE);
    for (int i = 0; i < 4; ++i) assert(fabsf(samples[i] - (i % 2 ? r : l)) < 0.00001f);
}

int main(int argc, char **argv)
{
    pthread_t thread;
    UINT err;
    struct midi_init_params init = {&err};
    uintptr_t desc, hdr;
    UINT size, expected_starts;
    void *lib;
    assert(argc >= 2);
    wow = !strcmp(argv[1], "wow64");
    if (wow)
    {
        b = mmap((void *)0x30000000, sizeof(*b), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        assert(b != MAP_FAILED && PTR(b) + sizeof(*b) < UINT32_MAX);
    }
    else b = calloc(1, sizeof(*b));
    assert(!aaudio_midi_init(&init) && err == DRV_SUCCESS);
    if (!strcmp(argv[1], "absent"))
    {
        assert(!MSG(GETNUMDEVS, 0, 0, 0));
        assert(MSG(OPEN, 0, 0, 0) == MMSYSERR_NOTSUPPORTED);
        waiter(NULL);
        assert(!aaudio_midi_release(NULL));
        puts("PASS: zero-device fallback"); return 0;
    }
    assert(MSG(GETNUMDEVS, 0, 0, 0) == 1 && starts == 0);
    if (!strcmp(argv[1], "real"))
    {
        float samples[2 * 720], peak = 0;
        b->desc.hMidi = (HANDLE)0x1234; b->desc.dwCallback = PTR(&b->desc); b->desc.dwInstance = PTR(b);
        assert(!MSG(OPEN, &b->desc, CALLBACK_FUNCTION, MOM_OPEN));
        assert(!MSG(DATA, 0x00643c90, 0, 0)); /* C4, velocity 100, default piano. */
        for (int block = 0; block < 16; ++block)
        {
            assert(render(&stream, NULL, samples, 720) == AAUDIO_CALLBACK_RESULT_CONTINUE);
            for (int i = 0; i < 2 * 720; ++i)
            {
                assert(isfinite(samples[i]));
                if (fabsf(samples[i]) > peak) peak = fabsf(samples[i]);
            }
        }
        assert(peak > 0.00001f);
        assert(!MSG(DATA, 0x003c80, 0, 0) && !MSG(RESET, 0, 0, 0));
        assert(!MSG(CLOSE, 0, 0, MOM_CLOSE) && !aaudio_midi_release(NULL));
        printf("PASS: real synth and bank produced finite stereo PCM (peak %.6f)\n", peak);
        return 0;
    }
    assert((lib = dlopen(argv[2], RTLD_NOW | RTLD_NOLOAD)) && (counts = dlsym(lib, "fake_counts")) && !counts()[0]);
    assert(!pthread_create(&thread, NULL, waiter, NULL));
    memset(&b->caps, 0xcc, sizeof(b->caps));
    assert(!MSG(GETDEVCAPS, &b->caps, 4, 0) && b->caps.vDriverVersion == 0xcccccccc);
    assert(!MSG(GETDEVCAPS, &b->caps, sizeof(b->caps), 0));
    assert(b->caps.wMid == 1 && b->caps.wPid == 27 && b->caps.vDriverVersion == 0x100);
    assert(b->caps.wTechnology == MOD_SWSYNTH && b->caps.wVoices == 32 && b->caps.wNotes == 32);
    assert(b->caps.wChannelMask == 0xffff && b->caps.dwSupport == (MIDICAPS_VOLUME | MIDICAPS_LRVOLUME));
    assert(!memcmp(b->caps.szPname, u"Microsoft GS Wavetable Synth", sizeof(u"Microsoft GS Wavetable Synth")));
    assert(send(1, MODM_GETDEVCAPS, PTR(&b->caps), sizeof(b->caps), 0) == MMSYSERR_BADDEVICEID);
    assert(!MSG(GETVOLUME, &b->vol, 0, 0) && b->vol == 0xffffffff);
    assert(!MSG(SETVOLUME, 0x80004000, 0, 0));
    b->desc.hMidi = (HANDLE)0x1234; b->desc.dwCallback = PTR(&b->desc); b->desc.dwInstance = PTR(b);
    b->desc32.device = 0x1234; b->desc32.callback = 0xabcdef01; b->desc32.instance = 0xedcba987;
    desc = wow ? PTR(&b->desc32) : PTR(&b->desc);
    assert(MSG(OPEN, 0, 0, 0) == MMSYSERR_INVALPARAM && MSG(OPEN, desc, 1, 0) == MMSYSERR_INVALFLAG);
    setenv("FAKE_BAD_BANK", "1", 1); assert(MSG(OPEN, desc, 0, 0) == MMSYSERR_ERROR); unsetenv("FAKE_BAD_BANK");
    fail_start = 1; assert(MSG(OPEN, desc, 0, 0) == MMSYSERR_ERROR); fail_start = 0;
    assert(counts()[0] == 1 && counts()[1] == 1 && starts == stops && closes == stops);
    assert(!MSG(OPEN, desc, CALLBACK_FUNCTION, MOM_OPEN));
    assert(MSG(OPEN, desc, CALLBACK_FUNCTION, 0) == MMSYSERR_ALLOCATED);
    levels(16384/65535.f, 32768/65535.f);
    assert(!MSG(SETVOLUME, 0x0000ffff, 0, 0)); levels(1, 0);
    assert(!MSG(GETVOLUME, &b->vol, 0, 0) && b->vol == 0xffff);
    assert(!MSG(SETVOLUME, 0, 0, 0)); levels(0, 0);
    assert(!MSG(SETVOLUME, 0xffffffff, 0, 0)); levels(1, 1);
    setenv("FAKE_BAD_RENDER", "1", 1); levels(0, 0); unsetenv("FAKE_BAD_RENDER");
    assert(MSG(DATA, 0x4040, 0, 0) == MMSYSERR_INVALPARAM);
    assert(!MSG(DATA, 0x604092, 0, 0) && counts()[4] == 0x604092);
    assert(!MSG(DATA, 0xf8, 0, 0) && !MSG(DATA, 0x5041, 0, 0) && counts()[4] == 0x504192);
    assert(!MSG(DATA, 0xf6, 0, 0) && MSG(DATA, 0x5242, 0, 0) == MMSYSERR_INVALPARAM);
    memcpy(b->bytes, "\xf0\x7d\x01\xf7", 4);
    b->hdr.lpData = (char *)b->bytes; b->hdr.dwBufferLength = 4; b->hdr.dwUser = 555;
    b->hdr32.data = PTR32(b->bytes); b->hdr32.len = 4; b->hdr32.user = 555;
    hdr = wow ? PTR(&b->hdr32) : PTR(&b->hdr);
    size = wow ? offsetof(typeof(b->hdr32), offset) : offsetof(MIDIHDR, dwOffset);
    assert(MSG(PREPARE, hdr, size-1, 0) == MMSYSERR_INVALPARAM);
    assert(MSG(LONGDATA, hdr, size, 0) == MIDIERR_UNPREPARED);
    assert(!MSG(PREPARE, hdr, size, 0));
    if (wow) b->hdr32.flags |= MHDR_INQUEUE; else b->hdr.dwFlags |= MHDR_INQUEUE;
    assert(MSG(UNPREPARE, hdr, size, 0) == MIDIERR_STILLPLAYING);
    if (wow) b->hdr32.flags &= ~MHDR_INQUEUE; else b->hdr.dwFlags &= ~MHDR_INQUEUE;
    b->bytes[3] = 0;
    assert(MSG(LONGDATA, hdr, size, 0) == MMSYSERR_INVALPARAM);
    b->bytes[3] = 0xf7;
    assert(!MSG(LONGDATA, hdr, size, MOM_DONE) && counts()[3] == 1);
    assert((wow ? b->hdr32.flags : b->hdr.dwFlags) == (MHDR_PREPARED | MHDR_DONE));
    setenv("FAKE_UNKNOWN_SYSEX", "1", 1);
    assert(!MSG(LONGDATA, hdr, size, MOM_DONE) && counts()[3] == 2);
    unsetenv("FAKE_UNKNOWN_SYSEX");
    assert(!MSG(UNPREPARE, hdr, size, 0) && (wow ? b->hdr32.user : b->hdr.dwUser) == 555);
    expected_starts = starts + 1;
    disconnect(&stream, NULL, -2);
    for (int i = 0; starts < expected_starts && i < 1000; ++i) usleep(1000);
    assert(starts == expected_starts && counts()[0] == 2 && counts()[1] == 1);
    assert(!MSG(DATA, 0x307090, 0, 0));
    assert(!MSG(SETVOLUME, 0x22222222, 0, 0));
    assert(!MSG(RESET, 0, 0, 0) && counts()[2] == 1); levels(0x2222/65535.f, 0x2222/65535.f);
    assert(MSG(DATA, 0x4040, 0, 0) == MMSYSERR_INVALPARAM);
    assert(!MSG(CLOSE, 0, 0, MOM_CLOSE) && starts == stops && starts == closes && counts()[1] == 2);
    assert(MSG(DATA, 0x403090, 0, 0) == MMSYSERR_INVALHANDLE);
    assert(!MSG(OPEN, desc, CALLBACK_FUNCTION, MOM_OPEN) && counts()[0] == 3);
    fail_start = 1;
    expected_starts = starts + 1;
    disconnect(&stream, NULL, -2);
    for (int i = 0; starts < expected_starts && i < 1000; ++i) usleep(1000);
    assert(starts == expected_starts && MSG(DATA, 0x403090, 0, 0) == MMSYSERR_ERROR);
    assert(!MSG(CLOSE, 0, 0, MOM_CLOSE));
    fail_start = 0;
    assert(!MSG(OPEN, desc, CALLBACK_FUNCTION, MOM_OPEN));
    assert(!aaudio_midi_release(NULL) && !pthread_join(thread, NULL));
    assert(starts == stops && starts == closes && starts == mode_fallbacks && counts()[0] == counts()[1]);
    printf("PASS: %s MIDI lifecycle, callbacks, volume, ABI calls and route recovery\n", argv[1]);
    return 0;
}
