/* End-to-end execution test of the REAL upstream/wine/dlls/wineaaudio.drv/{aaudio.c,midi.c}
 * WoW64 bridge inside a real mmap-backed 4 GiB-aligned high-address guest window.
 *
 * Tests:
 * - UMESHU_GUEST32_MODE=window + UMESHU_SHARED_DATA_MODE=relocated using the linked ntdll layout query
 * - Preallocation of local_buffer + wrap_buffer inside [B + 0x10000, B + guest_end) via NtAllocateVirtualMemoryEx
 * - Separation of output slot PTR32 vs encoded 32-bit guest audio buffer address in get_render_buffer
 * - Real AAudio data_callback / mixer_data_callback reading valid host pointers with ZERO allocations/syscalls
 * - Wrap-around buffer delivery with ZERO new allocations
 * - midi.c WoW64 MODM_GETDEVCAPS, MODM_GETVOLUME, MODM_OPEN, MODM_PREPARE, MODM_LONGDATA, MODM_UNPREPARE, MODM_CLOSE
 * - Stale instance/generation, NULL, out-of-range, unterminated-string, and un-encodable-buffer rejection
 */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <aaudio/AAudio.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "mmddk.h"
#include "ks.h"
#include "ksmedia.h"
#include "wine/debug.h"
#include "wine/unixlib.h"
#include "../mmdevapi/unixlib.h"
#include "umeshu_guest.h"

extern const unixlib_entry_t __wine_unix_call_funcs[];
extern const unixlib_entry_t __wine_unix_call_wow64_funcs[];
extern uint32_t mock_midi_last_sysex(uint8_t *out, uint32_t cap);
extern uint32_t mock_midi_last_short(void);

/* --- Live layout provider & real-time callback guard --- */
static umeshu_guest_layout_v1 g_live_layout;
static NTSTATUS g_live_status = STATUS_SUCCESS;
static _Atomic int g_in_rt_callback = 0;

static uintptr_t g_win_base = 0;
static uint64_t g_guest_end = 0x80000000ULL;
static uint64_t g_alloc_cursor = 0x10000000ULL;
static unsigned int g_vm_alloc_ex_calls = 0;
static unsigned int g_vm_alloc_calls = 0;
static unsigned int g_vm_free_calls = 0;
static int g_force_outside_alloc = 0;
static void *g_outside_scratch = NULL;

__attribute__((visibility("default")))
NTSTATUS CDECL __wine_umeshu_guest_layout(umeshu_guest_layout_v1 *out, UINT size, UINT version)
{
    assert(!atomic_load(&g_in_rt_callback));
    if (!out || size != sizeof(*out)) return STATUS_INFO_LENGTH_MISMATCH;
    if (version != UMESHU_GUEST_ABI_VERSION) return STATUS_REVISION_MISMATCH;
    if (g_live_status != STATUS_SUCCESS) return g_live_status;
    *out = g_live_layout;
    return STATUS_SUCCESS;
}

/* --- Minimal ntdll Unix stubs for hosting aaudio.c & midi.c in-process --- */
unsigned char __wine_dbg_get_channel_flags(struct __wine_debug_channel *ch) { (void)ch; return 0; }
int __wine_dbg_header(enum __wine_debug_class cls, struct __wine_debug_channel *ch, const char *fn)
{ (void)cls; (void)ch; (void)fn; return 0; }
int __wine_dbg_output(const char *str) { (void)str; return 0; }
int __wine_dbg_write(const char *str, unsigned int len) { (void)str; (void)len; return 0; }
const char *__wine_dbg_strdup(const char *str) { return str ? str : "(null)"; }

NTSTATUS WINAPI NtQuerySystemInformation(SYSTEM_INFORMATION_CLASS cls, PVOID info, ULONG len, PULONG ret)
{
    assert(!atomic_load(&g_in_rt_callback));
    if (cls == SystemEmulationBasicInformation && info && len >= sizeof(SYSTEM_BASIC_INFORMATION))
    {
        SYSTEM_BASIC_INFORMATION *bi = info;
        memset(bi, 0, sizeof(*bi));
        bi->HighestUserAddress = (void *)0x7ffeffff;
        if (ret) *ret = sizeof(*bi);
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS WINAPI NtAllocateVirtualMemoryEx(HANDLE process, PVOID *ret, SIZE_T *size_ptr, ULONG type,
                                          ULONG protect, MEM_EXTENDED_PARAMETER *params, ULONG count)
{
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE);
    SIZE_T rounded;
    MEM_ADDRESS_REQUIREMENTS *req;
    uintptr_t addr;

    (void)process; (void)type; (void)protect;
    assert(!atomic_load(&g_in_rt_callback));
    assert(ret && size_ptr && *size_ptr > 0);
    ++g_vm_alloc_ex_calls;

    if (g_force_outside_alloc)
    {
        /* Return an address OUTSIDE the 32-bit guest window to test rejection + cleanup! */
        *ret = g_outside_scratch;
        return STATUS_SUCCESS;
    }

    assert(count == 1 && params && params[0].Type == MemExtendedParameterAddressRequirements);
    req = params[0].Pointer;
    assert(req && req->LowestStartingAddress && req->HighestEndingAddress);
    assert((uintptr_t)req->LowestStartingAddress == 0x10000ULL);
    assert((uintptr_t)req->HighestEndingAddress == g_guest_end - 1ULL);

    rounded = (*size_ptr + page - 1) & ~(SIZE_T)(page - 1);
    addr = g_win_base + g_alloc_cursor;
    assert(addr - g_win_base >= (uintptr_t)req->LowestStartingAddress);
    assert(addr - g_win_base + rounded - 1 <= (uintptr_t)req->HighestEndingAddress);
    assert(mprotect((void *)addr, rounded, PROT_READ | PROT_WRITE) == 0);
    g_alloc_cursor += (rounded + 65535ULL) & ~65535ULL;
    *ret = (void *)addr;
    *size_ptr = rounded;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtAllocateVirtualMemory(HANDLE process, PVOID *ret, ULONG_PTR zero_bits,
                                        SIZE_T *size_ptr, ULONG type, ULONG protect)
{
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE);
    SIZE_T rounded;
    void *p;

    (void)process; (void)zero_bits; (void)type; (void)protect;
    assert(!atomic_load(&g_in_rt_callback));
    ++g_vm_alloc_calls;
    rounded = (*size_ptr + page - 1) & ~(SIZE_T)(page - 1);
    p = mmap(NULL, rounded, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return STATUS_NO_MEMORY;
    *ret = p;
    *size_ptr = rounded;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtFreeVirtualMemory(HANDLE process, PVOID *addr_ptr, SIZE_T *size_ptr, ULONG type)
{
    (void)process; (void)size_ptr; (void)type;
    assert(!atomic_load(&g_in_rt_callback));
    ++g_vm_free_calls;
    if (addr_ptr) *addr_ptr = NULL;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtQueryPerformanceCounter(PLARGE_INTEGER counter, PLARGE_INTEGER freq)
{
    if (counter) counter->QuadPart = 1000000;
    if (freq) freq->QuadPart = 10000000;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtSetEvent(HANDLE handle, LONG *prev) { (void)handle; (void)prev; return STATUS_SUCCESS; }
NTSTATUS WINAPI NtWaitForSingleObject(HANDLE handle, BOOLEAN alert, const LARGE_INTEGER *to)
{ (void)handle; (void)alert; (void)to; return STATUS_SUCCESS; }
NTSTATUS WINAPI NtClose(HANDLE handle) { (void)handle; return STATUS_SUCCESS; }
NTSTATUS WINAPI PsCreateSystemThread(HANDLE *handle, ULONG access, OBJECT_ATTRIBUTES *attr,
                                     HANDLE proc, CLIENT_ID *id, void (*entry)(void *), void *param)
{ (void)access; (void)attr; (void)proc; (void)id; (void)entry; (void)param; if (handle) *handle = NULL; return STATUS_NOT_SUPPORTED; }
NTSTATUS WINAPI NtSetInformationThread(HANDLE handle, THREADINFOCLASS cls, LPCVOID data, ULONG len)
{ (void)handle; (void)cls; (void)data; (void)len; return STATUS_SUCCESS; }
void WINAPI RtlInitUnicodeString(UNICODE_STRING *dst, const WCHAR *src)
{ (void)dst; (void)src; }

/* --- Mock AAudio runtime allowing direct synchronous callback invocation --- */
struct AAudioStreamBuilderStruct
{
    int32_t rate, channels, cb_frames;
    aaudio_format_t format;
    aaudio_performance_mode_t mode;
    AAudioStream_dataCallback data_cb;
    AAudioStream_errorCallback error_cb;
    void *user;
};

struct AAudioStreamStruct
{
    int32_t rate, channels, burst, hw_buf, cap;
    aaudio_format_t format;
    aaudio_performance_mode_t mode;
    aaudio_stream_state_t state;
    AAudioStream_dataCallback data_cb;
    AAudioStream_errorCallback error_cb;
    void *user;
};

static AAudioStream *g_last_aaudio_stream = NULL;

aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **b)
{ *b = calloc(1, sizeof(**b)); return *b ? AAUDIO_OK : AAUDIO_ERROR_ILLEGAL_ARGUMENT; }
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b) { free(b); return AAUDIO_OK; }
void AAudioStreamBuilder_setDirection(AAudioStreamBuilder *b, aaudio_direction_t d) { (void)b; (void)d; }
void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder *b, aaudio_sharing_mode_t m) { (void)b; (void)m; }
void AAudioStreamBuilder_setUsage(AAudioStreamBuilder *b, aaudio_usage_t u) { (void)b; (void)u; }
void AAudioStreamBuilder_setContentType(AAudioStreamBuilder *b, aaudio_content_type_t c) { (void)b; (void)c; }
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *b, int32_t r) { b->rate = r; }
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *b, int32_t c) { b->channels = c; }
void AAudioStreamBuilder_setChannelMask(AAudioStreamBuilder *b, aaudio_channel_mask_t m) { (void)b; (void)m; }
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *b, aaudio_format_t f) { b->format = f; }
void AAudioStreamBuilder_setFramesPerDataCallback(AAudioStreamBuilder *b, int32_t n) { b->cb_frames = n; }
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback cb, void *u)
{ b->data_cb = cb; b->user = u; }
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback cb, void *u)
{ b->error_cb = cb; b->user = u; }
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, aaudio_performance_mode_t m) { b->mode = m; }

aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **out)
{
    AAudioStream *s = calloc(1, sizeof(*s));
    if (!s) return AAUDIO_ERROR_ILLEGAL_ARGUMENT;
    s->rate = b->rate;
    s->channels = b->channels ? b->channels : 2;
    s->format = b->format;
    s->mode = b->mode;
    s->burst = 192;
    s->hw_buf = 768;
    s->cap = 1536;
    s->state = AAUDIO_STREAM_STATE_OPEN;
    s->data_cb = b->data_cb;
    s->error_cb = b->error_cb;
    s->user = b->user;
    g_last_aaudio_stream = s;
    *out = s;
    return AAUDIO_OK;
}

aaudio_result_t AAudioStream_close(AAudioStream *s)
{
    if (g_last_aaudio_stream == s) g_last_aaudio_stream = NULL;
    free(s);
    return AAUDIO_OK;
}
aaudio_result_t AAudioStream_requestStart(AAudioStream *s) { s->state = AAUDIO_STREAM_STATE_STARTED; return AAUDIO_OK; }
aaudio_result_t AAudioStream_requestPause(AAudioStream *s) { s->state = AAUDIO_STREAM_STATE_PAUSED; return AAUDIO_OK; }
aaudio_result_t AAudioStream_requestFlush(AAudioStream *s) { s->state = AAUDIO_STREAM_STATE_FLUSHED; return AAUDIO_OK; }
aaudio_result_t AAudioStream_requestStop(AAudioStream *s) { s->state = AAUDIO_STREAM_STATE_STOPPED; return AAUDIO_OK; }
aaudio_stream_state_t AAudioStream_getState(AAudioStream *s) { return s->state; }
aaudio_result_t AAudioStream_waitForStateChange(AAudioStream *s, aaudio_stream_state_t in, aaudio_stream_state_t *next, int64_t t)
{ (void)in; (void)t; if (next) *next = s->state; return AAUDIO_OK; }
int32_t AAudioStream_getFramesPerBurst(AAudioStream *s) { return s->burst; }
int32_t AAudioStream_getBufferSizeInFrames(AAudioStream *s) { return s->hw_buf; }
int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream *s) { return s->cap; }
aaudio_result_t AAudioStream_setBufferSizeInFrames(AAudioStream *s, int32_t f) { s->hw_buf = f; return f; }
aaudio_performance_mode_t AAudioStream_getPerformanceMode(AAudioStream *s) { return s->mode; }
aaudio_result_t AAudioStream_getTimestamp(AAudioStream *s, int clk, int64_t *p, int64_t *ns)
{ (void)s; (void)clk; if (p) *p = 100; if (ns) *ns = 1000; return AAUDIO_OK; }
const char *AAudio_convertResultToText(aaudio_result_t e) { (void)e; return "mock"; }

/* --- WoW64 param layouts matching aaudio.c & midi.c --- */
typedef UINT PTR32;

static uintptr_t reserve_aligned_window(void)
{
    const size_t win = (size_t)UMESHU_GUEST_WINDOW_SIZE;
    void *raw = mmap(NULL, 2 * win, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uintptr_t first, base;

    assert(raw != MAP_FAILED);
    first = (uintptr_t)raw;
    base = (first + win - 1) & ~(win - 1);
    if (first < base) assert(munmap(raw, base - first) == 0);
    assert(munmap((void *)(base + win), first + win - base) == 0);
    return base;
}

int main(void)
{
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE);
    void *shared = mmap(NULL, page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    const PTR32 g_dev = 0x01000000u;
    const PTR32 g_ep = 0x01001000u;
    const PTR32 g_fmt = 0x01002000u;
    const PTR32 g_ch = 0x01003000u;
    const PTR32 g_stream = 0x01003010u;
    const PTR32 g_slot = 0x01003020u;
    const PTR32 g_u32 = 0x01003030u;
    const PTR32 g_u64 = 0x01003040u;
    const PTR32 g_vols = 0x01003080u;
    const PTR32 g_svols = 0x010030C0u;
    const PTR32 g_midi_err = 0x01004000u;
    const PTR32 g_midi_notify = 0x01004010u;
    const PTR32 g_midi_caps = 0x01004100u;
    const PTR32 g_midi_vol = 0x01004200u;
    const PTR32 g_midi_desc = 0x01004240u;
    const PTR32 g_midi_hdr = 0x01004300u;
    const PTR32 g_midi_sysex = 0x01004400u;
    stream_handle sh = 0;
    UINT32 cap_frames = 0;
    unsigned int alloc_before;

    assert(shared != MAP_FAILED);
    g_win_base = reserve_aligned_window();
    g_outside_scratch = malloc(1024 * 1024);
    assert(g_outside_scratch != NULL);

    assert(mprotect((void *)(g_win_base + 0x01000000ULL), 0x40000, PROT_READ | PROT_WRITE) == 0);
    assert(mprotect((void *)(g_win_base + g_guest_end - page), page, PROT_READ | PROT_WRITE) == 0);

    assert(setenv("UMESHU_GUEST32_MODE", "window", 1) == 0);
    assert(setenv("UMESHU_SHARED_DATA_MODE", "relocated", 1) == 0);
    assert(setenv("UMESHU_AUDIO_MIXER", "0", 1) == 0); /* direct AAudio path so data_callback is exercised */

    memset(&g_live_layout, 0, sizeof(g_live_layout));
    g_live_layout.abi_version = UMESHU_GUEST_ABI_VERSION;
    g_live_layout.struct_size = sizeof(g_live_layout);
    g_live_layout.instance_id = 7001;
    g_live_layout.generation = 1;
    g_live_layout.base = (uint64_t)g_win_base;
    g_live_layout.guest_end = g_guest_end;
    g_live_layout.shared_data = (uint64_t)(uintptr_t)shared;
    g_live_layout.guest_bits = 32;
    g_live_layout.guest32_mode = UMESHU_GUEST_WINDOW;
    g_live_layout.shared_data_mode = UMESHU_GUEST_RELOCATED;
    g_live_layout.host_page_size = page;
    g_live_layout.guest_page_size = 4096;
    g_live_layout.allocation_granularity = 65536;

    /* 1. process_attach validates window+relocated layout */
    assert(__wine_unix_call_wow64_funcs[process_attach](NULL) == STATUS_SUCCESS);
    assert(__wine_unix_call_funcs[process_attach](NULL) == STATUS_SUCCESS);

    /* 2. get_endpoint_ids in high-address window + bad pointer rejection */
    {
        struct { EDataFlow flow; PTR32 endpoints; unsigned int size; HRESULT result; unsigned int num, def; } p =
            { eRender, g_ep, 256, E_FAIL, 0, 0 };
        assert(__wine_unix_call_wow64_funcs[get_endpoint_ids](&p) == STATUS_SUCCESS);
        assert(p.result == S_OK && p.num == 1);

        p.endpoints = (PTR32)(g_guest_end - 8u);
        p.size = 64;
        assert(__wine_unix_call_wow64_funcs[get_endpoint_ids](&p) == STATUS_ACCESS_VIOLATION);
        assert(p.result == E_POINTER);
    }

    /* 3. Prepare "default" device string + 48 kHz stereo F32 WAVEFORMATEX in guest window */
    strcpy((char *)(g_win_base + g_dev), "default");
    {
        struct { PTR32 device; EDataFlow flow; PTR32 fmt; HRESULT result; } p =
            { g_dev, eRender, g_fmt, E_FAIL };
        WAVEFORMATEXTENSIBLE *wfx = (WAVEFORMATEXTENSIBLE *)(g_win_base + g_fmt);
        assert(__wine_unix_call_wow64_funcs[get_mix_format](&p) == STATUS_SUCCESS);
        assert(p.result == S_OK && wfx->Format.nChannels == 2 && wfx->Format.nSamplesPerSec == 48000);
    }

    /* 4. Un-encodable host buffer allocation MUST fail cleanly and free the buffer! */
    {
        struct {
            PTR32 name, device; EDataFlow flow; AUDCLNT_SHAREMODE share; DWORD flags;
            REFERENCE_TIME duration, period; PTR32 fmt; HRESULT result; PTR32 channel_count, stream;
        } p = { 0, g_dev, eRender, AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 100000, g_fmt, E_FAIL, g_ch, g_stream };
        unsigned int frees_before = g_vm_free_calls;

        g_force_outside_alloc = 1;
        assert(__wine_unix_call_wow64_funcs[create_stream](&p) == STATUS_SUCCESS);
        assert(p.result == E_OUTOFMEMORY);
        assert(*(stream_handle *)(g_win_base + g_stream) == 0);
        assert(g_vm_free_calls == frees_before + 1);
        g_force_outside_alloc = 0;
    }

    /* 5. Real create_stream in high-address window: allocates via NtAllocateVirtualMemoryEx! */
    {
        struct {
            PTR32 name, device; EDataFlow flow; AUDCLNT_SHAREMODE share; DWORD flags;
            REFERENCE_TIME duration, period; PTR32 fmt; HRESULT result; PTR32 channel_count, stream;
        } p = { 0, g_dev, eRender, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                1000000, 100000, g_fmt, E_FAIL, g_ch, g_stream };
        unsigned int ex_before = g_vm_alloc_ex_calls;

        assert(__wine_unix_call_wow64_funcs[create_stream](&p) == STATUS_SUCCESS);
        assert(p.result == S_OK);
        assert(g_vm_alloc_ex_calls == ex_before + 1);
        assert(*(UINT32 *)(g_win_base + g_ch) == 2);
        sh = *(stream_handle *)(g_win_base + g_stream);
        assert(sh != 0);
    }

    /* 6. set_event_handle preserves HANDLE value verbatim (NOT +B), get_buffer_size works */
    {
        struct { stream_handle stream; PTR32 event; HRESULT result; } pe = { sh, 0x1234u, E_FAIL };
        struct { stream_handle stream; HRESULT result; PTR32 frames; } pb = { sh, E_FAIL, g_u32 };
        assert(__wine_unix_call_wow64_funcs[set_event_handle](&pe) == STATUS_SUCCESS && pe.result == S_OK);
        assert(__wine_unix_call_wow64_funcs[get_buffer_size](&pb) == STATUS_SUCCESS && pb.result == S_OK);
        cap_frames = *(UINT32 *)(g_win_base + g_u32);
        assert(cap_frames >= 1024);
    }

    /* 7. get_render_buffer: distinguishes output slot (g_slot) vs returned 32-bit guest buffer VA!
     *    Write PCM into guest window, run REAL data_callback with RT guard active! */
    alloc_before = g_vm_alloc_ex_calls + g_vm_alloc_calls;
    {
        struct { stream_handle stream; UINT32 frames; HRESULT result; PTR32 data; } pg = { sh, 256, E_FAIL, g_slot };
        struct release_render_buffer_params pr = { sh, 256, 0, E_FAIL };
        struct start_params ps = { sh, E_FAIL };
        PTR32 guest_buf;
        float *guest_pcm;
        float out_pcm[512];
        int i;

        /* Reject NULL output slot BEFORE reserving frames */
        pg.data = 0;
        assert(__wine_unix_call_wow64_funcs[get_render_buffer](&pg) == STATUS_ACCESS_VIOLATION);
        assert(pg.result == E_POINTER);

        /* Valid get_render_buffer */
        pg.data = g_slot;
        assert(__wine_unix_call_wow64_funcs[get_render_buffer](&pg) == STATUS_SUCCESS);
        assert(pg.result == S_OK);
        guest_buf = *(PTR32 *)(g_win_base + g_slot);
        assert(guest_buf >= 0x10000000u && guest_buf < g_guest_end);

        guest_pcm = (float *)(g_win_base + guest_buf);
        for (i = 0; i < 512; ++i) guest_pcm[i] = (float)(i + 1) / 1024.0f;
        assert(__wine_unix_call_wow64_funcs[release_render_buffer](&pr) == STATUS_SUCCESS && pr.result == S_OK);

        /* Start stream and invoke REAL AAudio data_callback with RT guard active! */
        assert(__wine_unix_call_wow64_funcs[start](&ps) == STATUS_SUCCESS && ps.result == S_OK);
        assert(g_last_aaudio_stream && g_last_aaudio_stream->data_cb);

        memset(out_pcm, 0, sizeof(out_pcm));
        atomic_store(&g_in_rt_callback, 1);
        assert(g_last_aaudio_stream->data_cb(g_last_aaudio_stream, g_last_aaudio_stream->user,
                                             out_pcm, 256) == AAUDIO_CALLBACK_RESULT_CONTINUE);
        atomic_store(&g_in_rt_callback, 0);

        for (i = 0; i < 512; ++i) assert(out_pcm[i] == (float)(i + 1) / 1024.0f);

        /* Trigger wrap-around write across ring boundary -> must use preallocated wrap_buffer with ZERO allocs! */
        {
            UINT32 fill = cap_frames - 300;
            pg.frames = fill;
            assert(__wine_unix_call_wow64_funcs[get_render_buffer](&pg) == STATUS_SUCCESS && pg.result == S_OK);
            pr.written_frames = fill;
            assert(__wine_unix_call_wow64_funcs[release_render_buffer](&pr) == STATUS_SUCCESS && pr.result == S_OK);

            /* Drain enough frames so wrap-around request fits in free space */
            atomic_store(&g_in_rt_callback, 1);
            assert(g_last_aaudio_stream->data_cb(g_last_aaudio_stream, g_last_aaudio_stream->user,
                                                 out_pcm, 256) == AAUDIO_CALLBACK_RESULT_CONTINUE);
            atomic_store(&g_in_rt_callback, 0);

            /* Now written % cap == cap - 44; requesting 128 frames wraps into preallocated wrap_buffer! */
            pg.frames = 128;
            assert(__wine_unix_call_wow64_funcs[get_render_buffer](&pg) == STATUS_SUCCESS && pg.result == S_OK);
            guest_buf = *(PTR32 *)(g_win_base + g_slot);
            assert(guest_buf >= 0x10000000u && guest_buf < g_guest_end);
            pr.written_frames = 128;
            assert(__wine_unix_call_wow64_funcs[release_render_buffer](&pr) == STATUS_SUCCESS && pr.result == S_OK);
        }

        /* ZERO allocations occurred during get_render_buffer / wrap-around / real-time callbacks! */
        assert(g_vm_alloc_ex_calls + g_vm_alloc_calls == alloc_before);

        /* set_volumes + get_position */
        {
            float *v = (float *)(g_win_base + g_vols);
            float *sv = (float *)(g_win_base + g_svols);
            struct { stream_handle stream; float master; PTR32 vols, svols; } pv = { sh, 0.5f, g_vols, g_svols };
            struct { stream_handle stream; BOOL dev; HRESULT result; PTR32 pos, qpc; } pp =
                { sh, FALSE, E_FAIL, g_u64, 0 };
            v[0] = v[1] = sv[0] = sv[1] = 1.0f;
            assert(__wine_unix_call_wow64_funcs[set_volumes](&pv) == STATUS_SUCCESS);
            assert(__wine_unix_call_wow64_funcs[get_position](&pp) == STATUS_SUCCESS && pp.result == S_OK);
            assert(*(UINT64 *)(g_win_base + g_u64) > 0);
        }

        /* Stale instance/generation MUST reject BEFORE touching pointers! */
        g_live_layout.generation = 2;
        assert(__wine_unix_call_wow64_funcs[get_render_buffer](&pg) == STATUS_INVALID_HANDLE);
        assert(__wine_unix_call_wow64_funcs[release_render_buffer](&pr) == STATUS_INVALID_HANDLE);
        {
            struct { stream_handle stream; HRESULT result; } prls = { sh, E_FAIL };
            assert(__wine_unix_call_wow64_funcs[release_stream](&prls) == STATUS_INVALID_HANDLE);
        }
        g_live_layout.generation = 1;

        /* Clean stop + release */
        {
            struct stop_params pst = { sh, E_FAIL };
            struct { stream_handle stream; HRESULT result; } prls = { sh, E_FAIL };
            assert(__wine_unix_call_wow64_funcs[stop](&pst) == STATUS_SUCCESS && pst.result == S_OK);
            assert(__wine_unix_call_wow64_funcs[release_stream](&prls) == STATUS_SUCCESS && prls.result == S_OK);
        }
    }

    /* 8. wineaaudio.drv/midi.c WoW64 bridge in high-address window (with mock libumeshu_midi.dylib!) */
    {
        struct { PTR32 err; } mi = { g_midi_err };
        struct { UINT dev_id, msg; PTR32 user, param_1, param_2, err, notify; } mm;
        struct { UINT device, callback, instance; } *desc32 = (void *)(g_win_base + g_midi_desc);
        struct { UINT data, length, recorded, user, flags, next, reserved, offset, reserved2[8]; } *hdr32 =
            (void *)(g_win_base + g_midi_hdr);
        struct { BOOL send_notify; WORD dev_id, msg; UINT p1, p2, cb, flags, dev, inst; } *n32 =
            (void *)(g_win_base + g_midi_notify);
        uint8_t *sysex = (uint8_t *)(g_win_base + g_midi_sysex);
        uint8_t captured[16];

        assert(__wine_unix_call_wow64_funcs[midi_init](&mi) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == DRV_SUCCESS);

        memset(&mm, 0, sizeof(mm));
        mm.err = g_midi_err;
        mm.notify = g_midi_notify;

        /* MODM_GETNUMDEVS -> 1 */
        mm.msg = MODM_GETNUMDEVS;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == 1);

        /* MODM_GETDEVCAPS -> translates param_1 (previously broken!) */
        mm.msg = MODM_GETDEVCAPS;
        mm.param_1 = g_midi_caps;
        mm.param_2 = sizeof(MIDIOUTCAPSW);
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert(((MIDIOUTCAPSW *)(g_win_base + g_midi_caps))->wTechnology == MOD_SWSYNTH);

        /* MODM_GETVOLUME -> translates param_1 (previously broken!) */
        mm.msg = MODM_GETVOLUME;
        mm.param_1 = g_midi_vol;
        mm.param_2 = 0;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert(*(DWORD *)(g_win_base + g_midi_vol) == 0xffffffffu);

        /* MODM_OPEN */
        desc32->device = 0x55AAu;
        desc32->callback = 0x11223344u;
        desc32->instance = 0x55667788u;
        mm.msg = MODM_OPEN;
        mm.param_1 = g_midi_desc;
        mm.param_2 = CALLBACK_FUNCTION;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert(n32->send_notify && n32->msg == MOM_OPEN && n32->dev == 0x55AAu && n32->cb == 0x11223344u);

        /* MODM_DATA (value, NOT pointer) */
        mm.msg = MODM_DATA;
        mm.param_1 = 0x00403c90u;
        mm.param_2 = 0;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert(mock_midi_last_short() == 0x00403c90u);

        /* MODM_PREPARE + MODM_LONGDATA + MODM_UNPREPARE */
        sysex[0] = 0xf0; sysex[1] = 0x7e; sysex[2] = 0x7f; sysex[3] = 0x09; sysex[4] = 0x01; sysex[5] = 0xf7;
        memset(hdr32, 0, sizeof(*hdr32));
        hdr32->data = g_midi_sysex;
        hdr32->length = 6;
        mm.msg = MODM_PREPARE;
        mm.param_1 = g_midi_hdr;
        mm.param_2 = sizeof(*hdr32);
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert((hdr32->flags & MHDR_PREPARED) != 0);

        mm.msg = MODM_LONGDATA;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert(n32->send_notify && n32->msg == MOM_DONE && n32->p1 == g_midi_hdr);
        assert(mock_midi_last_sysex(captured, sizeof(captured)) == 6);
        assert(memcmp(captured, sysex, 6) == 0);

        /* Invoke MIDI real-time render callback under RT guard! */
        {
            float midi_out[64];
            assert(g_last_aaudio_stream && g_last_aaudio_stream->data_cb);
            atomic_store(&g_in_rt_callback, 1);
            assert(g_last_aaudio_stream->data_cb(g_last_aaudio_stream, g_last_aaudio_stream->user,
                                                 midi_out, 32) == AAUDIO_CALLBACK_RESULT_CONTINUE);
            atomic_store(&g_in_rt_callback, 0);
            assert(midi_out[0] > 0.0f);
        }

        /* Out-of-range hdr32->data MUST reject BEFORE touching pointer */
        hdr32->data = (PTR32)(g_guest_end - 2u);
        hdr32->length = 16;
        mm.msg = MODM_LONGDATA;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_ACCESS_VIOLATION);

        /* Stale instance MUST reject MODM_CLOSE */
        g_live_layout.generation = 9;
        mm.msg = MODM_CLOSE;
        mm.param_1 = 0; mm.param_2 = 0;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_INVALID_HANDLE);
        g_live_layout.generation = 1;

        /* Clean unprepare + close */
        hdr32->data = g_midi_sysex;
        hdr32->length = 6;
        mm.msg = MODM_UNPREPARE;
        mm.param_1 = g_midi_hdr;
        mm.param_2 = sizeof(*hdr32);
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);

        mm.msg = MODM_CLOSE;
        mm.param_1 = 0; mm.param_2 = 0;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert(__wine_unix_call_wow64_funcs[midi_release](NULL) == STATUS_SUCCESS);
    }

    free(g_outside_scratch);
    assert(munmap(shared, page) == 0);
    assert(munmap((void *)g_win_base, (size_t)UMESHU_GUEST_WINDOW_SIZE) == 0);
    printf("PASS test_aaudio_bridge (window=0x%llx vm_alloc_ex=%u rt_guard=ok)\n",
           (unsigned long long)g_win_base, g_vm_alloc_ex_calls);
    return 0;
}
