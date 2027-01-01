/* Deterministic end-to-end execution test of the REAL
 * upstream/wine/dlls/winecoreaudio.drv/{coreaudio.c,coremidi.c}
 * WoW64 bridge inside a real mmap-backed 4 GiB-aligned high-address guest window.
 *
 * Links coreaudio.o + coremidi.o against in-process CoreAudio/AudioUnit/CoreMIDI mocks
 * (using only real CoreFoundation) so every stream, wrap-around, RT callback, and CoreMIDI
 * out/in/notify_wait path runs deterministically even in sandboxed/headless environments.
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

#define COREFOUNDATION_CFPLUGINCOM_SEPARATE 1
#include <CoreFoundation/CoreFoundation.h>
#include <CoreAudio/CoreAudio.h>
#include <AudioUnit/AudioUnit.h>
#include <AudioToolbox/AudioToolbox.h>
#include <CoreMIDI/MIDIServices.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "mmsystem.h"
#include "mmddk.h"
#include "mmdeviceapi.h"
#include "audioclient.h"
#include "devpkey.h"
#include "wine/debug.h"
#include "wine/unixlib.h"
#include "../mmdevapi/unixlib.h"
#include "umeshu_guest.h"

extern const unixlib_entry_t __wine_unix_call_funcs[];
extern const unixlib_entry_t __wine_unix_call_wow64_funcs[];

/* --- Live layout provider & atomic real-time callback guard --- */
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

/* --- Minimal ntdll Unix stubs --- */
unsigned char __wine_dbg_get_channel_flags(struct __wine_debug_channel *ch) { (void)ch; return 0; }
int __wine_dbg_header(enum __wine_debug_class cls, struct __wine_debug_channel *ch, const char *fn)
{ (void)cls; (void)ch; (void)fn; return 0; }
int __wine_dbg_output(const char *str) { (void)str; return 0; }
int __wine_dbg_write(const char *str, unsigned int len) { (void)str; (void)len; return 0; }
const char *__wine_dbg_strdup(const char *str) { return str ? str : "(null)"; }
DWORD ntdll_umbstowcs(const char *src, DWORD srclen, WCHAR *dst, DWORD dstlen)
{
    DWORD i, n = srclen < dstlen ? srclen : dstlen;
    for (i = 0; i < n; ++i) dst[i] = (unsigned char)src[i];
    return n;
}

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
        g_outside_scratch = calloc(1, *size_ptr);
        assert(g_outside_scratch != NULL);
        *ret = g_outside_scratch;
        return STATUS_SUCCESS;
    }

    assert(count == 1 && params && params[0].Type == MemExtendedParameterAddressRequirements);
    req = params[0].Pointer;
    assert(req != NULL);
    assert((uintptr_t)req->LowestStartingAddress == 0x10000ULL);
    assert((uintptr_t)req->HighestEndingAddress == g_guest_end - 1ULL);

    rounded = (*size_ptr + page - 1) & ~(SIZE_T)(page - 1);
    addr = g_win_base + g_alloc_cursor;
    assert(addr - g_win_base >= (uintptr_t)req->LowestStartingAddress);
    assert(addr - g_win_base + rounded - 1 <= (uintptr_t)req->HighestEndingAddress);
    assert(mprotect((void *)addr, rounded, PROT_READ | PROT_WRITE) == 0);
    memset((void *)addr, 0, rounded);
    g_alloc_cursor += rounded + 0x10000ULL;
    *ret = (void *)addr;
    *size_ptr = rounded;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtAllocateVirtualMemory(HANDLE process, PVOID *ret, ULONG_PTR zero_bits, SIZE_T *size_ptr,
                                        ULONG type, ULONG protect)
{
    (void)process; (void)zero_bits; (void)type; (void)protect;
    assert(!atomic_load(&g_in_rt_callback));
    ++g_vm_alloc_calls;
    *ret = calloc(1, *size_ptr);
    assert(*ret != NULL);
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtFreeVirtualMemory(HANDLE process, PVOID *addr, SIZE_T *size, ULONG type)
{
    (void)process; (void)size; (void)type;
    assert(!atomic_load(&g_in_rt_callback));
    ++g_vm_free_calls;
    if (addr && *addr == g_outside_scratch && g_outside_scratch)
    {
        free(g_outside_scratch);
        g_outside_scratch = NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtSetEvent(HANDLE handle, LONG *prev)
{
    (void)handle;
    if (prev) *prev = 0;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtQueryPerformanceCounter(LARGE_INTEGER *counter, LARGE_INTEGER *freq)
{
    if (counter) counter->QuadPart = 1000000;
    if (freq) freq->QuadPart = 10000000;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtClose(HANDLE handle)
{
    (void)handle;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtDelayExecution(BOOLEAN alertable, const LARGE_INTEGER *delay)
{
    (void)alertable; (void)delay;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtWaitForSingleObject(HANDLE handle, BOOLEAN alertable, const LARGE_INTEGER *timeout)
{
    (void)handle; (void)alertable; (void)timeout;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtSetInformationThread(HANDLE handle, THREADINFOCLASS cls, LPCVOID data, ULONG length)
{
    (void)handle; (void)cls; (void)data; (void)length;
    return STATUS_SUCCESS;
}

void WINAPI RtlInitUnicodeString(UNICODE_STRING *target, PCWSTR source)
{
    size_t len = 0;
    if (source) while (source[len]) ++len;
    target->Length = (USHORT)(len * sizeof(WCHAR));
    target->MaximumLength = (USHORT)((len + 1) * sizeof(WCHAR));
    target->Buffer = (PWSTR)source;
}

NTSTATUS WINAPI PsCreateSystemThread(HANDLE *handle, ULONG access, OBJECT_ATTRIBUTES *attr,
                                     HANDLE process, CLIENT_ID *id, void (WINAPI *start)(void *), void *arg)
{
    (void)access; (void)attr; (void)process; (void)id; (void)start; (void)arg;
    if (handle) *handle = (HANDLE)(uintptr_t)0x1;
    return STATUS_SUCCESS;
}

/* --- Mock CoreAudio / AudioUnit / AudioToolbox / CoreMIDI --- */
static const AudioDeviceID MOCK_DEV_OUT = 101;
static const AudioDeviceID MOCK_DEV_IN = 102;
static UInt32 g_period_frames = 256;

struct mock_unit
{
    int is_capture;
    AURenderCallbackStruct cb;
    AudioStreamBasicDescription fmt;
    int started;
};

static struct mock_unit *g_last_render_unit = NULL;
static struct mock_unit *g_last_capture_unit = NULL;
static float g_capture_source_val = 0.25f;

OSStatus AudioObjectGetPropertyDataSize(AudioObjectID obj, const AudioObjectPropertyAddress *addr,
                                        UInt32 qsize, const void *qdata, UInt32 *out_size)
{
    (void)qsize; (void)qdata;
    if (obj == kAudioObjectSystemObject && addr->mSelector == kAudioHardwarePropertyDevices)
    {
        *out_size = 2 * sizeof(AudioDeviceID);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyStreamConfiguration)
    {
        *out_size = sizeof(AudioBufferList);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyPreferredChannelLayout)
        return -1; /* force fallback to StreamConfiguration */
    if (addr->mSelector == kAudioDevicePropertyStreams)
    {
        *out_size = sizeof(AudioStreamID);
        return noErr;
    }
    return -1;
}

OSStatus AudioObjectGetPropertyData(AudioObjectID obj, const AudioObjectPropertyAddress *addr,
                                    UInt32 qsize, const void *qdata, UInt32 *io_size, void *out)
{
    (void)qsize;
    if (obj == kAudioObjectSystemObject)
    {
        if (addr->mSelector == kAudioHardwarePropertyDefaultOutputDevice)
        {
            *(AudioDeviceID *)out = MOCK_DEV_OUT;
            *io_size = sizeof(AudioDeviceID);
            return noErr;
        }
        if (addr->mSelector == kAudioHardwarePropertyDefaultInputDevice)
        {
            *(AudioDeviceID *)out = MOCK_DEV_IN;
            *io_size = sizeof(AudioDeviceID);
            return noErr;
        }
        if (addr->mSelector == kAudioHardwarePropertyDevices)
        {
            AudioDeviceID *devs = out;
            devs[0] = MOCK_DEV_OUT;
            devs[1] = MOCK_DEV_IN;
            *io_size = 2 * sizeof(AudioDeviceID);
            return noErr;
        }
        if (addr->mSelector == kAudioHardwarePropertyTranslateUIDToDevice && qdata)
        {
            CFStringRef uid = *(const CFStringRef *)qdata;
            if (CFStringCompare(uid, CFSTR("mock-coreaudio-in"), 0) == kCFCompareEqualTo)
                *(AudioDeviceID *)out = MOCK_DEV_IN;
            else
                *(AudioDeviceID *)out = MOCK_DEV_OUT;
            *io_size = sizeof(AudioDeviceID);
            return noErr;
        }
        return -1;
    }

    if (addr->mSelector == kAudioDevicePropertyStreamConfiguration)
    {
        AudioBufferList *bl = out;
        bl->mNumberBuffers = 1;
        bl->mBuffers[0].mNumberChannels =
            ((obj == MOCK_DEV_OUT && addr->mScope == kAudioDevicePropertyScopeOutput) ||
             (obj == MOCK_DEV_IN && addr->mScope == kAudioDevicePropertyScopeInput)) ? 2 : 0;
        bl->mBuffers[0].mDataByteSize = 0;
        bl->mBuffers[0].mData = NULL;
        *io_size = sizeof(AudioBufferList);
        return noErr;
    }
    if (addr->mSelector == kAudioObjectPropertyName)
    {
        *(CFStringRef *)out = (obj == MOCK_DEV_IN) ?
            CFSTR("Mock CoreAudio Input") : CFSTR("Mock CoreAudio Output");
        CFRetain(*(CFStringRef *)out);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyDeviceUID)
    {
        *(CFStringRef *)out = (obj == MOCK_DEV_IN) ?
            CFSTR("mock-coreaudio-in") : CFSTR("mock-coreaudio-out");
        CFRetain(*(CFStringRef *)out);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyNominalSampleRate)
    {
        *(Float64 *)out = 48000.0;
        *io_size = sizeof(Float64);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyBufferFrameSizeRange)
    {
        AudioValueRange *r = out;
        r->mMinimum = 128.0;
        r->mMaximum = 2048.0;
        *io_size = sizeof(*r);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyBufferFrameSize)
    {
        *(UInt32 *)out = g_period_frames;
        *io_size = sizeof(UInt32);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyStreams)
    {
        *(AudioStreamID *)out = 1;
        *io_size = sizeof(AudioStreamID);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyLatency || addr->mSelector == kAudioStreamPropertyLatency)
    {
        *(UInt32 *)out = 64;
        *io_size = sizeof(UInt32);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyTransportType)
    {
        *(UInt32 *)out = kAudioDeviceTransportTypeUSB;
        *io_size = sizeof(UInt32);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyModelUID)
    {
        *(CFStringRef *)out = CFSTR("MockUSB:1234:5678");
        CFRetain(*(CFStringRef *)out);
        *io_size = sizeof(CFStringRef);
        return noErr;
    }
    if (addr->mSelector == kAudioDevicePropertyDataSource)
    {
        *(UInt32 *)out = 'ispk';
        *io_size = sizeof(UInt32);
        return noErr;
    }
    return -1;
}

OSStatus AudioObjectSetPropertyData(AudioObjectID obj, const AudioObjectPropertyAddress *addr,
                                    UInt32 qsize, const void *qdata, UInt32 size, const void *data)
{
    (void)obj; (void)qsize; (void)qdata;
    if (addr->mSelector == kAudioDevicePropertyBufferFrameSize && size == sizeof(UInt32))
    {
        g_period_frames = *(const UInt32 *)data;
        return noErr;
    }
    return noErr;
}

AudioComponent AudioComponentFindNext(AudioComponent comp, const AudioComponentDescription *desc)
{
    (void)comp; (void)desc;
    return (AudioComponent)(uintptr_t)0x1234;
}

OSStatus AudioComponentInstanceNew(AudioComponent comp, AudioComponentInstance *out)
{
    struct mock_unit *u = calloc(1, sizeof(*u));
    (void)comp;
    assert(u != NULL);
    u->fmt.mSampleRate = 48000.0;
    u->fmt.mFormatID = kAudioFormatLinearPCM;
    u->fmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    u->fmt.mBytesPerPacket = 8;
    u->fmt.mFramesPerPacket = 1;
    u->fmt.mBytesPerFrame = 8;
    u->fmt.mChannelsPerFrame = 2;
    u->fmt.mBitsPerChannel = 32;
    *out = (AudioComponentInstance)u;
    return noErr;
}

OSStatus AudioComponentInstanceDispose(AudioComponentInstance inst)
{
    struct mock_unit *u = (struct mock_unit *)inst;
    if (u == g_last_render_unit) g_last_render_unit = NULL;
    if (u == g_last_capture_unit) g_last_capture_unit = NULL;
    free(u);
    return noErr;
}

OSStatus AudioUnitGetProperty(AudioUnit unit, AudioUnitPropertyID id, AudioUnitScope scope,
                              AudioUnitElement elem, void *out, UInt32 *io_size)
{
    struct mock_unit *u = (struct mock_unit *)unit;
    (void)scope; (void)elem;
    if (id == kAudioUnitProperty_StreamFormat && *io_size >= sizeof(AudioStreamBasicDescription))
    {
        *(AudioStreamBasicDescription *)out = u->fmt;
        *io_size = sizeof(AudioStreamBasicDescription);
        return noErr;
    }
    return -1;
}

OSStatus AudioUnitSetProperty(AudioUnit unit, AudioUnitPropertyID id, AudioUnitScope scope,
                              AudioUnitElement elem, const void *data, UInt32 size)
{
    struct mock_unit *u = (struct mock_unit *)unit;
    (void)size;
    if (id == kAudioOutputUnitProperty_EnableIO && scope == kAudioUnitScope_Input && elem == 1)
        u->is_capture = *(const UInt32 *)data != 0;
    else if (id == kAudioUnitProperty_StreamFormat && data && size >= sizeof(AudioStreamBasicDescription))
        u->fmt = *(const AudioStreamBasicDescription *)data;
    else if (id == kAudioUnitProperty_SetRenderCallback && data && size >= sizeof(AURenderCallbackStruct))
    {
        u->cb = *(const AURenderCallbackStruct *)data;
        g_last_render_unit = u;
    }
    else if (id == kAudioOutputUnitProperty_SetInputCallback && data && size >= sizeof(AURenderCallbackStruct))
    {
        u->cb = *(const AURenderCallbackStruct *)data;
        g_last_capture_unit = u;
    }
    return noErr;
}

OSStatus AudioUnitInitialize(AudioUnit unit) { (void)unit; return noErr; }
OSStatus AudioOutputUnitStart(AudioUnit unit) { ((struct mock_unit *)unit)->started = 1; return noErr; }
OSStatus AudioOutputUnitStop(AudioUnit unit) { ((struct mock_unit *)unit)->started = 0; return noErr; }

OSStatus AudioUnitRender(AudioUnit unit, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *ts,
                         UInt32 bus, UInt32 nframes, AudioBufferList *data)
{
    float *samples;
    UInt32 i, count;
    (void)unit; (void)flags; (void)ts; (void)bus;
    assert(data && data->mNumberBuffers == 1 && data->mBuffers[0].mData);
    samples = data->mBuffers[0].mData;
    count = nframes * 2;
    for (i = 0; i < count; ++i) samples[i] = g_capture_source_val;
    return noErr;
}

OSStatus AudioConverterNew(const AudioStreamBasicDescription *in, const AudioStreamBasicDescription *out,
                           AudioConverterRef *conv)
{
    (void)in; (void)out;
    *conv = (AudioConverterRef)(uintptr_t)0x5678;
    return noErr;
}

OSStatus AudioConverterDispose(AudioConverterRef conv) { (void)conv; return noErr; }

OSStatus AudioConverterFillComplexBuffer(AudioConverterRef conv, AudioConverterComplexInputDataProc proc,
                                         void *user, UInt32 *io_packets, AudioBufferList *out_data,
                                         AudioStreamPacketDescription *pkt_desc)
{
    AudioBufferList in_list;
    UInt32 in_packets = *io_packets;
    OSStatus sc;
    (void)pkt_desc;
    memset(&in_list, 0, sizeof(in_list));
    in_list.mNumberBuffers = 1;
    sc = proc(conv, &in_packets, &in_list, NULL, user);
    if (sc != noErr) return sc;
    if (in_list.mNumberBuffers > 0 && in_list.mBuffers[0].mData && out_data->mBuffers[0].mData)
    {
        UInt32 bytes = in_list.mBuffers[0].mDataByteSize;
        if (bytes > out_data->mBuffers[0].mDataByteSize) bytes = out_data->mBuffers[0].mDataByteSize;
        memcpy(out_data->mBuffers[0].mData, in_list.mBuffers[0].mData, bytes);
    }
    *io_packets = in_packets;
    return noErr;
}

/* --- Mock CoreMIDI + AUGraph synth --- */
const CFStringRef kMIDIPropertyName = CFSTR("name");
static MIDIReadProc g_midi_read_proc = NULL;
static void *g_midi_src_refcon = NULL;
static Float32 g_synth_vol = 0.0f;
static uint8_t g_last_sysex[64];
static UInt32 g_last_sysex_len = 0;

OSStatus MIDIClientCreate(CFStringRef name, MIDINotifyProc notify, void *ref, MIDIClientRef *out)
{ (void)name; (void)notify; (void)ref; *out = (MIDIClientRef)1; return noErr; }
OSStatus MIDIClientDispose(MIDIClientRef client) { (void)client; return noErr; }
ItemCount MIDIGetNumberOfDestinations(void) { return 0; }
ItemCount MIDIGetNumberOfSources(void) { return 1; }
MIDIEndpointRef MIDIGetDestination(ItemCount idx) { (void)idx; return 0; }
MIDIEndpointRef MIDIGetSource(ItemCount idx) { (void)idx; return (MIDIEndpointRef)10; }
OSStatus MIDIInputPortCreate(MIDIClientRef c, CFStringRef n, MIDIReadProc proc, void *ref, MIDIPortRef *out)
{ (void)c; (void)n; (void)ref; g_midi_read_proc = proc; *out = (MIDIPortRef)2; return noErr; }
OSStatus MIDIOutputPortCreate(MIDIClientRef c, CFStringRef n, MIDIPortRef *out)
{ (void)c; (void)n; *out = (MIDIPortRef)3; return noErr; }
OSStatus MIDIObjectGetStringProperty(MIDIObjectRef obj, CFStringRef prop, CFStringRef *out)
{ (void)obj; (void)prop; *out = CFSTR("Mock MIDI Input"); CFRetain(*out); return noErr; }
OSStatus MIDIPortConnectSource(MIDIPortRef port, MIDIEndpointRef src, void *connRefCon)
{ (void)port; (void)src; g_midi_src_refcon = connRefCon; return noErr; }
MIDIPacket *MIDIPacketListInit(MIDIPacketList *list) { list->numPackets = 0; return &list->packet[0]; }
MIDIPacket *MIDIPacketListAdd(MIDIPacketList *list, ByteCount size, MIDIPacket *cur, MIDITimeStamp ts,
                              ByteCount nData, const Byte *data)
{
    (void)size;
    cur->timeStamp = ts;
    cur->length = (UInt16)nData;
    memcpy(cur->data, data, nData);
    list->numPackets++;
    return cur;
}
OSStatus MIDISend(MIDIPortRef port, MIDIEndpointRef dest, const MIDIPacketList *list)
{ (void)port; (void)dest; (void)list; return noErr; }

OSStatus NewAUGraph(AUGraph *out) { *out = (AUGraph)(uintptr_t)0x9001; return noErr; }
OSStatus AUGraphAddNode(AUGraph g, const AudioComponentDescription *d, AUNode *out)
{ (void)g; (void)d; *out = 1; return noErr; }
OSStatus AUGraphOpen(AUGraph g) { (void)g; return noErr; }
OSStatus AUGraphConnectNodeInput(AUGraph g, AUNode sn, UInt32 so, AUNode dn, UInt32 di)
{ (void)g; (void)sn; (void)so; (void)dn; (void)di; return noErr; }
OSStatus AUGraphNodeInfo(AUGraph g, AUNode n, AudioComponentDescription *d, AudioUnit *out)
{ (void)g; (void)n; (void)d; *out = (AudioUnit)(uintptr_t)0x9002; return noErr; }
OSStatus AUGraphInitialize(AUGraph g) { (void)g; return noErr; }
OSStatus AUGraphStart(AUGraph g) { (void)g; return noErr; }
OSStatus AUGraphStop(AUGraph g) { (void)g; return noErr; }
OSStatus DisposeAUGraph(AUGraph g) { (void)g; return noErr; }
OSStatus MusicDeviceMIDIEvent(MusicDeviceComponent c, UInt32 st, UInt32 d1, UInt32 d2, UInt32 off)
{ (void)c; (void)st; (void)d1; (void)d2; (void)off; return noErr; }
OSStatus MusicDeviceSysEx(MusicDeviceComponent c, const UInt8 *data, UInt32 len)
{
    (void)c;
    g_last_sysex_len = len < sizeof(g_last_sysex) ? len : (UInt32)sizeof(g_last_sysex);
    memcpy(g_last_sysex, data, g_last_sysex_len);
    return noErr;
}
OSStatus AudioUnitSetParameter(AudioUnit u, AudioUnitParameterID id, AudioUnitScope s,
                               AudioUnitElement e, AudioUnitParameterValue v, UInt32 off)
{ (void)u; (void)id; (void)s; (void)e; (void)off; g_synth_vol = v; return noErr; }
OSStatus AudioUnitGetParameter(AudioUnit u, AudioUnitParameterID id, AudioUnitScope s,
                               AudioUnitElement e, AudioUnitParameterValue *out)
{ (void)u; (void)id; (void)s; (void)e; *out = g_synth_vol; return noErr; }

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

typedef UINT PTR32;

int main(void)
{
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE);
    void *shared_raw = mmap(NULL, 131072, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uintptr_t shared;
    const PTR32 g_ep = 0x01000000u;
    const PTR32 g_fmt = 0x01004000u;
    const PTR32 g_def_p = 0x01004100u;
    const PTR32 g_min_p = 0x01004108u;
    const PTR32 g_ch = 0x01004120u;
    const PTR32 g_stream = 0x01004130u;
    const PTR32 g_slot = 0x01004140u;
    const PTR32 g_u32 = 0x01004150u;
    const PTR32 g_u32_2 = 0x01004158u;
    const PTR32 g_u64 = 0x01004160u;
    const PTR32 g_pv = 0x01004200u;
    const PTR32 g_pv_buf = 0x01004240u;
    const PTR32 g_pv_sz = 0x01004280u;
    const PTR32 g_guid = 0x01004290u;
    const PTR32 g_midi_err = 0x01005000u;
    const PTR32 g_midi_notify = 0x01005010u;
    const PTR32 g_midi_caps = 0x01005100u;
    const PTR32 g_midi_vol = 0x01005200u;
    const PTR32 g_midi_desc = 0x01005240u;
    const PTR32 g_midi_hdr = 0x01005300u;
    const PTR32 g_midi_sysex = 0x01005400u;
    const PTR32 g_midi_quit = 0x01005500u;

    assert(shared_raw != MAP_FAILED);
    shared = ((uintptr_t)shared_raw + 65535u) & ~(uintptr_t)65535u;
    assert(shared >= UMESHU_GUEST_WINDOW_SIZE);

    g_win_base = reserve_aligned_window();
    assert(mprotect((void *)(g_win_base + 0x01000000ULL), 0x40000, PROT_READ | PROT_WRITE) == 0);
    assert(mprotect((void *)(g_win_base + g_guest_end - page), page, PROT_READ | PROT_WRITE) == 0);

    memset(&g_live_layout, 0, sizeof(g_live_layout));
    g_live_layout.abi_version = UMESHU_GUEST_ABI_VERSION;
    g_live_layout.struct_size = sizeof(g_live_layout);
    g_live_layout.instance_id = 9001;
    g_live_layout.generation = 1;
    g_live_layout.base = (uint64_t)g_win_base;
    g_live_layout.guest_end = g_guest_end;
    g_live_layout.shared_data = (uint64_t)shared;
    g_live_layout.guest_bits = 32;
    g_live_layout.guest32_mode = UMESHU_GUEST_WINDOW;
    g_live_layout.shared_data_mode = UMESHU_GUEST_RELOCATED;
    g_live_layout.host_page_size = page;
    g_live_layout.guest_page_size = 4096;
    g_live_layout.allocation_granularity = 65536;
    assert(umeshu_guest_validate(&g_live_layout) == UMESHU_GUEST_OK);

    /* 1. process_attach */
    assert(__wine_unix_call_wow64_funcs[process_attach](NULL) == STATUS_SUCCESS);
    assert(__wine_unix_call_funcs[process_attach](NULL) == STATUS_SUCCESS);

    /* 2. Render stream: enumerate -> mix format -> period -> prop_value -> create_stream ->
     *    get_render_buffer -> RT ca_render_cb -> wrap-around zero-alloc -> stale instance -> release */
    {
        struct { EDataFlow flow; PTR32 endpoints; unsigned int size; HRESULT result; unsigned int num, def; } ep =
            { eRender, g_ep, 8192, E_FAIL, 0, 0 };
        struct endpoint *eps;
        PTR32 dev_guest;
        struct { PTR32 device; EDataFlow flow; PTR32 fmt; HRESULT result; } mf;
        struct { PTR32 device; EDataFlow flow; HRESULT result; PTR32 def_p, min_p; } dp;
        struct { PTR32 device; EDataFlow flow; PTR32 guid, prop; HRESULT result; PTR32 value, buffer, buffer_size; } pv;
        struct {
            PTR32 name, device; EDataFlow flow; AUDCLNT_SHAREMODE share; DWORD flags;
            REFERENCE_TIME duration, period; PTR32 fmt; HRESULT result; PTR32 channel_count, stream;
        } cs;
        stream_handle sh;
        UINT32 buf_frames;
        unsigned int allocs_after_create;
        PTR32 guest_buf1, guest_buf2;
        float *host_buf1, *host_buf2;

        assert(__wine_unix_call_wow64_funcs[get_endpoint_ids](&ep) == STATUS_SUCCESS);
        assert(ep.result == S_OK && ep.num == 1);
        eps = (struct endpoint *)(g_win_base + g_ep);
        dev_guest = g_ep + eps[0].device;

        mf = (typeof(mf)){ dev_guest, eRender, g_fmt, E_FAIL };
        assert(__wine_unix_call_wow64_funcs[get_mix_format](&mf) == STATUS_SUCCESS && mf.result == S_OK);
        dp = (typeof(dp)){ dev_guest, eRender, E_FAIL, g_def_p, g_min_p };
        assert(__wine_unix_call_wow64_funcs[get_device_period](&dp) == STATUS_SUCCESS && dp.result == S_OK);

        /* get_prop_value with DEVPKEY_Device_InstanceId exercises VT_LPWSTR writeback in high window */
        {
            static const PROPERTYKEY dev_inst_key =
                { { 0x78c34fc8, 0x104a, 0x4aca, { 0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57 } }, 256 };
            struct { VARTYPE vt; WORD r1, r2, r3; UINT pwszVal; UINT pad; } *pv32 =
                (void *)(g_win_base + g_pv);
            *(GUID *)(g_win_base + g_guid) = dev_inst_key.fmtid;
            *(PROPERTYKEY *)(g_win_base + g_pv_buf) = dev_inst_key;
            *(unsigned int *)(g_win_base + g_pv_sz) = 256;
            pv = (typeof(pv)){ dev_guest, eRender, g_guid, g_pv_buf, E_FAIL, g_pv, g_pv_buf + 0x100u, g_pv_sz };
            assert(__wine_unix_call_wow64_funcs[get_prop_value](&pv) == STATUS_SUCCESS && pv.result == S_OK);
            assert(pv32->vt == VT_LPWSTR && pv32->pwszVal == g_pv_buf + 0x100u);
        }

        /* Outside-window allocation failure must fail create_stream cleanly and free */
        memset(&cs, 0, sizeof(cs));
        cs.device = dev_guest;
        cs.flow = eRender;
        cs.share = AUDCLNT_SHAREMODE_SHARED;
        cs.duration = 400000; /* 40ms -> 1920 frames */
        cs.period = *(REFERENCE_TIME *)(g_win_base + g_def_p);
        cs.fmt = g_fmt;
        cs.channel_count = g_ch;
        cs.stream = g_stream;

        g_force_outside_alloc = 1;
        assert(__wine_unix_call_wow64_funcs[create_stream](&cs) == STATUS_SUCCESS);
        assert(cs.result == E_OUTOFMEMORY);
        assert(g_outside_scratch == NULL);
        g_force_outside_alloc = 0;

        /* Valid render stream creation preallocates local_buffer + tmp_buffer in one Ex call */
        assert(__wine_unix_call_wow64_funcs[create_stream](&cs) == STATUS_SUCCESS && cs.result == S_OK);
        sh = *(stream_handle *)(g_win_base + g_stream);
        assert(sh != 0 && g_vm_alloc_ex_calls == 2 && g_vm_alloc_calls == 0);
        allocs_after_create = g_vm_alloc_ex_calls + g_vm_alloc_calls;

        {
            struct { stream_handle stream; HRESULT result; PTR32 frames; } bs = { sh, E_FAIL, g_u32 };
            assert(__wine_unix_call_wow64_funcs[get_buffer_size](&bs) == STATUS_SUCCESS && bs.result == S_OK);
            buf_frames = *(UINT32 *)(g_win_base + g_u32);
            assert(buf_frames >= 512);
        }

        /* Start stream and write first chunk near end of ring */
        {
            struct start_params sp = { sh, E_FAIL };
            struct { stream_handle stream; UINT32 frames; HRESULT result; PTR32 data; } gb =
                { sh, buf_frames - 128, E_FAIL, g_slot };
            struct release_render_buffer_params rb = { sh, buf_frames - 128, 0, E_FAIL };
            uint32_t i;

            assert(__wine_unix_call_wow64_funcs[start](&sp) == STATUS_SUCCESS && sp.result == S_OK);
            assert(__wine_unix_call_wow64_funcs[get_render_buffer](&gb) == STATUS_SUCCESS && gb.result == S_OK);
            guest_buf1 = *(PTR32 *)(g_win_base + g_slot);
            assert(guest_buf1 >= 0x10000000u && guest_buf1 < g_guest_end);
            host_buf1 = (float *)(g_win_base + guest_buf1);
            for (i = 0; i < (buf_frames - 128) * 2; ++i) host_buf1[i] = 0.5f;
            assert(__wine_unix_call_wow64_funcs[release_render_buffer](&rb) == STATUS_SUCCESS && rb.result == S_OK);
        }

        /* Fire REAL ca_render_cb under atomic RT callback guard -> ZERO allocs/syscalls/layout queries! */
        {
            float out_pcm[1024];
            AudioBufferList abl;
            AudioUnitRenderActionFlags flags = 0;
            AudioTimeStamp ts;
            UInt32 drain_frames = 512;

            assert(g_last_render_unit && g_last_render_unit->cb.inputProc);
            memset(out_pcm, 0, sizeof(out_pcm));
            memset(&ts, 0, sizeof(ts));
            abl.mNumberBuffers = 1;
            abl.mBuffers[0].mNumberChannels = 2;
            abl.mBuffers[0].mDataByteSize = drain_frames * 8;
            abl.mBuffers[0].mData = out_pcm;

            atomic_store(&g_in_rt_callback, 1);
            assert(g_last_render_unit->cb.inputProc(
                g_last_render_unit->cb.inputProcRefCon, &flags, &ts, 0, drain_frames, &abl) == noErr);
            atomic_store(&g_in_rt_callback, 0);
            assert(out_pcm[0] == 0.5f && out_pcm[drain_frames * 2 - 1] == 0.5f);
        }

        /* Request 256 frames wrapping past buf_frames -> uses preallocated tmp_buffer with ZERO new allocs! */
        {
            struct { stream_handle stream; UINT32 frames; HRESULT result; PTR32 data; } gb =
                { sh, 256, E_FAIL, g_slot };
            struct release_render_buffer_params rb = { sh, 256, 0, E_FAIL };
            struct { stream_handle stream; HRESULT result; } rs = { sh, E_FAIL };

            assert(__wine_unix_call_wow64_funcs[get_render_buffer](&gb) == STATUS_SUCCESS && gb.result == S_OK);
            guest_buf2 = *(PTR32 *)(g_win_base + g_slot);
            assert(guest_buf2 >= 0x10000000u && guest_buf2 < g_guest_end);
            assert(guest_buf2 != guest_buf1); /* tmp_buffer lives directly after local_buffer */
            host_buf2 = (float *)(g_win_base + guest_buf2);
            host_buf2[0] = 0.75f;
            host_buf2[256 * 2 - 1] = 0.75f;
            assert(__wine_unix_call_wow64_funcs[release_render_buffer](&rb) == STATUS_SUCCESS && rb.result == S_OK);
            assert(g_vm_alloc_ex_calls + g_vm_alloc_calls == allocs_after_create);

            /* Stale instance/generation rejection */
            g_live_layout.generation = 2;
            assert(__wine_unix_call_wow64_funcs[get_render_buffer](&gb) == STATUS_INVALID_HANDLE);
            assert(__wine_unix_call_wow64_funcs[release_stream](&rs) == STATUS_INVALID_HANDLE);
            g_live_layout.generation = 1;

            assert(__wine_unix_call_wow64_funcs[release_stream](&rs) == STATUS_SUCCESS && rs.result == S_OK);
        }
    }

    /* 3. Capture stream: create -> RT ca_capture_cb -> get_capture_buffer + wrap-around zero-alloc -> release */
    {
        struct { EDataFlow flow; PTR32 endpoints; unsigned int size; HRESULT result; unsigned int num, def; } ep =
            { eCapture, g_ep, 8192, E_FAIL, 0, 0 };
        struct endpoint *eps;
        PTR32 dev_guest;
        struct { PTR32 device; EDataFlow flow; PTR32 fmt; HRESULT result; } mf;
        struct {
            PTR32 name, device; EDataFlow flow; AUDCLNT_SHAREMODE share; DWORD flags;
            REFERENCE_TIME duration, period; PTR32 fmt; HRESULT result; PTR32 channel_count, stream;
        } cs;
        stream_handle sh;
        unsigned int allocs_after_create;
        AudioUnitRenderActionFlags flags = 0;
        AudioTimeStamp ts;

        assert(__wine_unix_call_wow64_funcs[get_endpoint_ids](&ep) == STATUS_SUCCESS && ep.result == S_OK && ep.num == 1);
        eps = (struct endpoint *)(g_win_base + g_ep);
        dev_guest = g_ep + eps[0].device;
        mf = (typeof(mf)){ dev_guest, eCapture, g_fmt, E_FAIL };
        assert(__wine_unix_call_wow64_funcs[get_mix_format](&mf) == STATUS_SUCCESS && mf.result == S_OK);

        memset(&cs, 0, sizeof(cs));
        cs.device = dev_guest;
        cs.flow = eCapture;
        cs.share = AUDCLNT_SHAREMODE_SHARED;
        cs.duration = 400000;
        cs.period = *(REFERENCE_TIME *)(g_win_base + g_def_p);
        cs.fmt = g_fmt;
        cs.channel_count = g_ch;
        cs.stream = g_stream;

        assert(__wine_unix_call_wow64_funcs[create_stream](&cs) == STATUS_SUCCESS && cs.result == S_OK);
        sh = *(stream_handle *)(g_win_base + g_stream);
        allocs_after_create = g_vm_alloc_ex_calls + g_vm_alloc_calls;

        {
            struct start_params sp = { sh, E_FAIL };
            assert(__wine_unix_call_wow64_funcs[start](&sp) == STATUS_SUCCESS && sp.result == S_OK);
        }

        /* Invoke REAL ca_capture_cb 3x under RT guard so capture_resample has > 2*period frames */
        assert(g_last_capture_unit && g_last_capture_unit->cb.inputProc);
        memset(&ts, 0, sizeof(ts));
        atomic_store(&g_in_rt_callback, 1);
        for (int k = 0; k < 3; ++k)
            assert(g_last_capture_unit->cb.inputProc(
                g_last_capture_unit->cb.inputProcRefCon, &flags, &ts, 1, 256, NULL) == noErr);
        atomic_store(&g_in_rt_callback, 0);

        {
            struct { stream_handle stream; HRESULT result; PTR32 data, frames, flags, devpos, qpcpos; } gc =
                { sh, E_FAIL, g_slot, g_u32, g_u32_2, g_u64, 0 };
            struct release_capture_buffer_params rc = { sh, 0, E_FAIL };
            struct { stream_handle stream; HRESULT result; } rs = { sh, E_FAIL };
            PTR32 cap_buf;
            float *cap_host;

            /* NULL data slot rejected before touching capture ring */
            gc.data = 0;
            assert(__wine_unix_call_wow64_funcs[get_capture_buffer](&gc) == STATUS_ACCESS_VIOLATION);

            gc.data = g_slot;
            assert(__wine_unix_call_wow64_funcs[get_capture_buffer](&gc) == STATUS_SUCCESS && gc.result == S_OK);
            cap_buf = *(PTR32 *)(g_win_base + g_slot);
            assert(cap_buf >= 0x10000000u && cap_buf < g_guest_end);
            assert(*(UINT32 *)(g_win_base + g_u32) == 256);
            cap_host = (float *)(g_win_base + cap_buf);
            assert(cap_host[0] == g_capture_source_val);
            rc.done = 256;
            assert(__wine_unix_call_wow64_funcs[release_capture_buffer](&rc) == STATUS_SUCCESS && rc.result == S_OK);
            assert(g_vm_alloc_ex_calls + g_vm_alloc_calls == allocs_after_create);

            assert(__wine_unix_call_wow64_funcs[release_stream](&rs) == STATUS_SUCCESS && rs.result == S_OK);
        }
    }

    /* 4. CoreMIDI out + in + real midi_in_read_proc RT callback + midi_notify_wait */
    {
        struct { PTR32 err; } mi = { g_midi_err };
        struct { UINT dev_id, msg, user, param_1, param_2; PTR32 err, notify; } mm;
        struct { PTR32 quit, notify; } mw = { g_midi_quit, g_midi_notify };
        struct { PTR32 hMidi; UINT cb, inst, devNode, cIds; MIDIOPENSTRMID rgIds; } *desc32 =
            (void *)(g_win_base + g_midi_desc);
        struct { PTR32 lpData; UINT len, rec, user, flags; PTR32 next; UINT res, off, res2[8]; } *hdr32 =
            (void *)(g_win_base + g_midi_hdr);
        struct { BOOL send_notify; WORD dev_id, msg; UINT p1, p2, cb, flags; PTR32 dev; UINT inst; } *n32 =
            (void *)(g_win_base + g_midi_notify);
        uint8_t *sysex = (uint8_t *)(g_win_base + g_midi_sysex);

        assert(__wine_unix_call_wow64_funcs[midi_init](&mi) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == DRV_SUCCESS);

        memset(&mm, 0, sizeof(mm));
        mm.err = g_midi_err;
        mm.notify = g_midi_notify;

        /* MIDI OUT: caps, open, volume, sysex, close */
        mm.msg = MODM_GETDEVCAPS;
        mm.param_1 = g_midi_caps;
        mm.param_2 = sizeof(MIDIOUTCAPSW);
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert(((MIDIOUTCAPSW *)(g_win_base + g_midi_caps))->wTechnology == MOD_SYNTH);

        memset(desc32, 0, sizeof(*desc32));
        desc32->hMidi = 0x7788u;
        desc32->cb = 0x11223344u;
        desc32->inst = 0x55667788u;
        mm.msg = MODM_OPEN;
        mm.param_1 = g_midi_desc;
        mm.param_2 = CALLBACK_FUNCTION;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert(n32->send_notify && n32->msg == MOM_OPEN && n32->dev == 0x7788u);

        mm.msg = MODM_SETVOLUME;
        mm.param_1 = 0x80008000u;
        mm.param_2 = 0;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);

        mm.msg = MODM_GETVOLUME;
        mm.param_1 = g_midi_vol;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert(*(UINT *)(g_win_base + g_midi_vol) != 0);

        sysex[0] = 0xf0; sysex[1] = 0x7e; sysex[2] = 0x7f; sysex[3] = 0x09; sysex[4] = 0x01; sysex[5] = 0xf7;
        memset(hdr32, 0, sizeof(*hdr32));
        hdr32->lpData = g_midi_sysex;
        hdr32->len = 6;
        mm.msg = MODM_PREPARE;
        mm.param_1 = g_midi_hdr;
        mm.param_2 = sizeof(*hdr32);
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);

        mm.msg = MODM_LONGDATA;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);
        assert(g_last_sysex_len == 6 && g_last_sysex[0] == 0xf0 && g_last_sysex[5] == 0xf7);
        assert(n32->send_notify && n32->msg == MOM_DONE && n32->p1 == g_midi_hdr);

        mm.msg = MODM_UNPREPARE;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);

        mm.msg = MODM_CLOSE;
        mm.param_1 = 0; mm.param_2 = 0;
        assert(__wine_unix_call_wow64_funcs[midi_out_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);

        /* MIDI IN: caps, open, prepare, addbuffer, start, REAL midi_in_read_proc RT callback, notify_wait */
        mm.dev_id = 0;
        mm.msg = MIDM_GETDEVCAPS;
        mm.param_1 = g_midi_caps;
        mm.param_2 = sizeof(MIDIINCAPSW);
        assert(__wine_unix_call_wow64_funcs[midi_in_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);

        desc32->hMidi = 0x99aau;
        mm.msg = MIDM_OPEN;
        mm.param_1 = g_midi_desc;
        mm.param_2 = CALLBACK_FUNCTION;
        assert(__wine_unix_call_wow64_funcs[midi_in_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);

        memset(sysex, 0, 16);
        memset(hdr32, 0, sizeof(*hdr32));
        hdr32->lpData = g_midi_sysex;
        hdr32->len = 16;
        mm.msg = MIDM_PREPARE;
        mm.param_1 = g_midi_hdr;
        mm.param_2 = sizeof(*hdr32);
        assert(__wine_unix_call_wow64_funcs[midi_in_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);

        mm.msg = MIDM_ADDBUFFER;
        assert(__wine_unix_call_wow64_funcs[midi_in_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);

        mm.msg = MIDM_START;
        mm.param_1 = 0; mm.param_2 = 0;
        assert(__wine_unix_call_wow64_funcs[midi_in_message](&mm) == STATUS_SUCCESS);
        assert(*(UINT *)(g_win_base + g_midi_err) == MMSYSERR_NOERROR);

        /* Fire REAL midi_in_read_proc under RT guard with SysEx packet */
        {
            MIDIPacketList pktlist;
            const Byte in_sysex[4] = { 0xf0, 0x01, 0x02, 0xf7 };
            memset(&pktlist, 0, sizeof(pktlist));
            pktlist.numPackets = 1;
            pktlist.packet[0].length = 4;
            memcpy(pktlist.packet[0].data, in_sysex, 4);

            assert(g_midi_read_proc && g_midi_src_refcon);
            atomic_store(&g_in_rt_callback, 1);
            g_midi_read_proc(&pktlist, NULL, g_midi_src_refcon);
            atomic_store(&g_in_rt_callback, 0);
        }

        /* midi_notify_wait translates back hdr32 VA and copies bytes recorded + flags */
        assert(__wine_unix_call_wow64_funcs[midi_notify_wait](&mw) == STATUS_SUCCESS);
        assert(*(BOOL *)(g_win_base + g_midi_quit) == FALSE);
        assert(n32->send_notify && n32->msg == MIM_LONGDATA && n32->p1 == g_midi_hdr);
        assert(hdr32->rec == 4 && (hdr32->flags & MHDR_DONE) != 0);
        assert(sysex[0] == 0xf0 && sysex[1] == 0x01 && sysex[2] == 0x02 && sysex[3] == 0xf7);

        /* Close MIDI IN + release */
        mm.msg = MIDM_STOP;
        assert(__wine_unix_call_wow64_funcs[midi_in_message](&mm) == STATUS_SUCCESS);
        mm.msg = MIDM_CLOSE;
        assert(__wine_unix_call_wow64_funcs[midi_in_message](&mm) == STATUS_SUCCESS);
        assert(__wine_unix_call_wow64_funcs[midi_release](NULL) == STATUS_SUCCESS);
    }

    assert(munmap(shared_raw, 131072) == 0);
    assert(munmap((void *)g_win_base, (size_t)UMESHU_GUEST_WINDOW_SIZE) == 0);
    printf("PASS test_coreaudio_mock_bridge (window=0x%llx vm_alloc_ex=%u rt_guard=ok render+capture+coremidi=ok)\n",
           (unsigned long long)g_win_base, g_vm_alloc_ex_calls);
    return 0;
}
