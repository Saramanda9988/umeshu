/* End-to-end execution test of the REAL upstream/wine/dlls/winegstreamer/umeshu_media_unix.c
 * WoW64 bridge inside a real mmap-backed 4 GiB-aligned high-address guest window.
 *
 * Tests:
 * - UMESHU_GUEST32_MODE=window + UMESHU_SHARED_DATA_MODE=relocated using the linked ntdll layout query
 * - wg_transform_create / get_output_type / set_output_type / push_data / read_data / status / drain / flush / destroy
 * - wg_sample outer pointer + inner data validation (input length, output capacity, positive/negative stride)
 * - Out-of-range, tail-overflow, upper-32-bit, NULL, INT32_MIN stride, and stale instance/generation rejection
 * - Native 64-bit relocated mode check
 */
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "d3d9types.h"
#include "mferror.h"
#include "mfapi.h"
#include "unixlib.h"
#include "umeshu_guest.h"

extern const unixlib_entry_t __wine_unix_call_funcs[];
extern const unixlib_entry_t __wine_unix_call_wow64_funcs[];

static umeshu_guest_layout_v1 g_live_layout;
static NTSTATUS g_live_status = STATUS_SUCCESS;

__attribute__((visibility("default")))
NTSTATUS CDECL __wine_umeshu_guest_layout(umeshu_guest_layout_v1 *out, UINT size, UINT version)
{
    if (!out || size != sizeof(*out)) return STATUS_INFO_LENGTH_MISMATCH;
    if (version != UMESHU_GUEST_ABI_VERSION) return STATUS_REVISION_MISMATCH;
    if (g_live_status != STATUS_SUCCESS) return g_live_status;
    *out = g_live_layout;
    return STATUS_SUCCESS;
}

typedef ULONG PTR32;

struct wg_media_type32
{
    GUID major;
    UINT32 format_size;
    PTR32 format;
};

struct wg_transform_create_params32
{
    wg_transform_t transform;
    struct wg_media_type32 input_type;
    struct wg_media_type32 output_type;
    struct wg_transform_attrs attrs;
};

struct wg_transform_output_type_params32
{
    wg_transform_t transform;
    struct wg_media_type32 media_type;
};

struct wg_transform_sample_params32
{
    wg_transform_t transform;
    PTR32 sample;
    HRESULT result;
};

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

static void init_video_format(MFVIDEOFORMAT *vf, UINT32 w, UINT32 h, BOOL bottom_up)
{
    memset(vf, 0, sizeof(*vf));
    vf->dwSize = sizeof(*vf);
    vf->guidFormat = MFVideoFormat_ARGB32;
    vf->videoInfo.dwWidth = w;
    vf->videoInfo.dwHeight = h;
    vf->videoInfo.VideoFlags = bottom_up ? MFVideoFlag_BottomUpLinearRep : 0;
    vf->videoInfo.FramesPerSecond.Numerator = 30;
    vf->videoInfo.FramesPerSecond.Denominator = 1;
}

int main(void)
{
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE);
    uintptr_t win_base = reserve_aligned_window();
    void *shared = mmap(NULL, page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    const uint64_t guest_end = 0x80000000ULL;
    const PTR32 g_in_fmt = 0x01000000u;
    const PTR32 g_out_fmt = 0x01001000u;
    const PTR32 g_probe_fmt = 0x01002000u;
    const PTR32 g_sample_in = 0x01003000u;
    const PTR32 g_sample_out = 0x01004000u;
    const PTR32 g_in_buf = 0x01010000u;
    const PTR32 g_out_buf = 0x01020000u;
    const PTR32 g_tail_buf = (PTR32)(guest_end - 16u);
    MFVIDEOFORMAT *in_vf, *out_vf, *probe_vf;
    struct wg_sample *s_in, *s_out;
    uint8_t *in_bytes, *out_bytes;
    struct wg_transform_create_params32 create32;
    struct wg_transform_output_type_params32 get_out32;
    struct wg_transform_sample_params32 push32, read32;
    struct wg_transform_get_status_params status_p;
    wg_transform_t handle;
    uint32_t i;

    assert(shared != MAP_FAILED);
    assert((uintptr_t)shared >= UMESHU_GUEST_WINDOW_SIZE);

    /* Commit working pages inside the high-address 4 GiB guest window. */
    assert(mprotect((void *)(win_base + 0x01000000ULL), 0x40000, PROT_READ | PROT_WRITE) == 0);
    assert(mprotect((void *)(win_base + guest_end - page), page, PROT_READ | PROT_WRITE) == 0);

    assert(setenv("UMESHU_GUEST32_MODE", "window", 1) == 0);
    assert(setenv("UMESHU_SHARED_DATA_MODE", "relocated", 1) == 0);

    memset(&g_live_layout, 0, sizeof(g_live_layout));
    g_live_layout.abi_version = UMESHU_GUEST_ABI_VERSION;
    g_live_layout.struct_size = sizeof(g_live_layout);
    g_live_layout.instance_id = 5001;
    g_live_layout.generation = 1;
    g_live_layout.base = (uint64_t)win_base;
    g_live_layout.guest_end = guest_end;
    g_live_layout.shared_data = (uint64_t)(uintptr_t)shared;
    g_live_layout.guest_bits = 32;
    g_live_layout.guest32_mode = UMESHU_GUEST_WINDOW;
    g_live_layout.shared_data_mode = UMESHU_GUEST_RELOCATED;
    g_live_layout.host_page_size = page;
    g_live_layout.guest_page_size = 4096;
    g_live_layout.allocation_granularity = 65536;
    assert(umeshu_guest_validate(&g_live_layout) == UMESHU_GUEST_OK);

    /* 1. Initialize via WoW64 table (resolves mock libumeshu_media.dylib via WINEUNIXLIBDIR). */
    assert(__wine_unix_call_wow64_funcs[unix_wg_init_gstreamer](NULL) == STATUS_SUCCESS);
    /* The native helper runs in the same WoW64 process as the PE32 table. */
    assert(__wine_unix_call_funcs[unix_wg_init_gstreamer](NULL) == STATUS_SUCCESS);

    /* 2. Create 4x2 BGRA raw video transform in high-address guest window. */
    in_vf = (MFVIDEOFORMAT *)(win_base + g_in_fmt);
    out_vf = (MFVIDEOFORMAT *)(win_base + g_out_fmt);
    probe_vf = (MFVIDEOFORMAT *)(win_base + g_probe_fmt);
    init_video_format(in_vf, 4, 2, FALSE);
    init_video_format(out_vf, 4, 2, FALSE);

    /* Out-of-range format pointer must reject BEFORE touching memory. */
    memset(&create32, 0, sizeof(create32));
    create32.input_type.major = MFMediaType_Video;
    create32.input_type.format_size = sizeof(MFVIDEOFORMAT);
    create32.input_type.format = (PTR32)(guest_end - 8u);
    create32.output_type.major = MFMediaType_Video;
    create32.output_type.format_size = sizeof(MFVIDEOFORMAT);
    create32.output_type.format = g_out_fmt;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_create](&create32) == STATUS_ACCESS_VIOLATION);

    /* Valid creation */
    create32.input_type.format = g_in_fmt;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_create](&create32) == STATUS_SUCCESS);
    assert(create32.transform != 0);
    handle = create32.transform;

    /* 3. get_output_type: size probe (format=0, size=0), out-of-range probe, and valid read */
    memset(&get_out32, 0, sizeof(get_out32));
    get_out32.transform = handle;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_get_output_type](&get_out32) == STATUS_BUFFER_TOO_SMALL);
    assert(get_out32.media_type.format_size == sizeof(MFVIDEOFORMAT));

    get_out32.media_type.format = (PTR32)guest_end;
    get_out32.media_type.format_size = 0;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_get_output_type](&get_out32) == STATUS_ACCESS_VIOLATION);

    get_out32.media_type.format = g_probe_fmt;
    get_out32.media_type.format_size = sizeof(MFVIDEOFORMAT);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_get_output_type](&get_out32) == STATUS_SUCCESS);
    assert(probe_vf->videoInfo.dwWidth == 4 && probe_vf->videoInfo.dwHeight == 2);

    /* 4. Packed push_data + read_data round-trip with guest-window wg_sample and guest-window data */
    s_in = (struct wg_sample *)(win_base + g_sample_in);
    s_out = (struct wg_sample *)(win_base + g_sample_out);
    in_bytes = (uint8_t *)(win_base + g_in_buf);
    out_bytes = (uint8_t *)(win_base + g_out_buf);

    for (i = 0; i < 32; ++i) in_bytes[i] = (uint8_t)(i + 1);
    memset(s_in, 0, sizeof(*s_in));
    s_in->pts = 123456;
    s_in->duration = 333333;
    s_in->flags = WG_SAMPLE_FLAG_HAS_PTS | WG_SAMPLE_FLAG_HAS_DURATION | WG_SAMPLE_FLAG_SYNC_POINT;
    s_in->max_size = 32;
    s_in->size = 32;
    s_in->stride = 0;
    s_in->data = g_in_buf; /* 32-bit guest VA! */

    memset(&push32, 0, sizeof(push32));
    push32.transform = handle;
    push32.sample = g_sample_in;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_SUCCESS);
    assert(push32.result == S_OK);

    /* Size probe read_data (data=0, max_size=0) must return STATUS_BUFFER_TOO_SMALL with size=32 */
    memset(s_out, 0, sizeof(*s_out));
    s_out->data = 0;
    s_out->max_size = 0;
    memset(&read32, 0, sizeof(read32));
    read32.transform = handle;
    read32.sample = g_sample_out;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_read_data](&read32) == STATUS_BUFFER_TOO_SMALL);
    assert(s_out->size == 32 && s_out->data == 0);

    /* Real read_data into high-address guest window */
    memset(out_bytes, 0, 64);
    s_out->data = g_out_buf;
    s_out->max_size = 64;
    s_out->size = 0;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_read_data](&read32) == STATUS_SUCCESS);
    assert(read32.result == S_OK);
    assert(s_out->size == 32);
    assert(s_out->pts == 123456 && s_out->duration == 333333);
    /* Guest data pointer MUST remain the original 32-bit guest VA, never overwritten with host VA! */
    assert(s_out->data == g_out_buf);
    for (i = 0; i < 32; ++i) assert(out_bytes[i] == (uint8_t)((i + 1) ^ 0x5A));

    /* 5. Strided raw video input (stride=32 for 4x2 BGRA -> row_bytes=16, 2 rows = 64B)
     *    + negative bottom-up strided output (stride=-32 -> flips rows!) */
    memset(in_bytes, 0xEE, 64);
    for (i = 0; i < 16; ++i) in_bytes[i] = (uint8_t)(0x10 + i);      /* row 0 */
    for (i = 0; i < 16; ++i) in_bytes[32 + i] = (uint8_t)(0x40 + i); /* row 1 at offset 32 */
    memset(s_in, 0, sizeof(*s_in));
    s_in->pts = 200000;
    s_in->flags = WG_SAMPLE_FLAG_HAS_PTS;
    s_in->max_size = 64;
    s_in->size = 64;
    s_in->stride = 32;
    s_in->data = g_in_buf;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_SUCCESS);
    assert(push32.result == S_OK);

    memset(out_bytes, 0xCC, 64);
    memset(s_out, 0, sizeof(*s_out));
    s_out->data = g_out_buf;
    s_out->max_size = 64;
    s_out->stride = -32; /* bottom-up flip! */
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_read_data](&read32) == STATUS_SUCCESS);
    assert(read32.result == S_OK);
    assert(s_out->size == 64 && s_out->data == g_out_buf);
    /* Row 0 of input (0x10..0x1f) ^ 0x5A should land in bottom row (offset 32..47). */
    for (i = 0; i < 16; ++i) assert(out_bytes[32 + i] == (uint8_t)((0x10 + i) ^ 0x5A));
    /* Row 1 of input (0x40..0x4f) ^ 0x5A should land in top row (offset 0..15). */
    for (i = 0; i < 16; ++i) assert(out_bytes[i] == (uint8_t)((0x40 + i) ^ 0x5A));

    /* 6. Exhaustive negative checks on wg_sample outer + inner pointers, length, capacity, stride */
    /* 6a. Outer sample pointer out of window */
    push32.sample = (PTR32)(guest_end - 8u);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_ACCESS_VIOLATION);
    read32.sample = (PTR32)(guest_end - 8u);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_read_data](&read32) == STATUS_ACCESS_VIOLATION);
    push32.sample = g_sample_in;
    read32.sample = g_sample_out;

    /* 6b. Input data NULL with nonzero size */
    memset(s_in, 0, sizeof(*s_in));
    s_in->data = 0;
    s_in->size = 16;
    s_in->max_size = 16;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_ACCESS_VIOLATION);

    /* 6c. Input data with nonzero high 32 bits */
    s_in->data = UINT64_C(0x100000000) | g_in_buf;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_ACCESS_VIOLATION);

    /* 6d. Input data tail crossing guest_end */
    s_in->data = g_tail_buf;
    s_in->size = 32;
    s_in->max_size = 32;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_ACCESS_VIOLATION);

    /* 6e. Input size > max_size */
    s_in->data = g_in_buf;
    s_in->size = 64;
    s_in->max_size = 32;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_INVALID_PARAMETER);

    /* 6f. Input invalid stride: INT32_MIN, stride < row_bytes, and strided span > max_size */
    s_in->data = g_in_buf;
    s_in->size = 32;
    s_in->max_size = 64;
    s_in->stride = INT32_MIN;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_INVALID_PARAMETER);
    s_in->stride = 8; /* < row_bytes (16) */
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_INVALID_PARAMETER);
    s_in->stride = 48; /* needs 96 bytes > max_size (64) */
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_INVALID_PARAMETER);

    /* 6g. Output data NULL with nonzero max_size */
    memset(s_out, 0, sizeof(*s_out));
    s_out->data = 0;
    s_out->max_size = 32;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_read_data](&read32) == STATUS_ACCESS_VIOLATION);

    /* 6h. Output data tail crossing guest_end */
    s_out->data = g_tail_buf;
    s_out->max_size = 32;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_read_data](&read32) == STATUS_ACCESS_VIOLATION);

    /* 6i. Output invalid stride: INT32_MIN and stride < row_bytes */
    s_out->data = g_out_buf;
    s_out->max_size = 64;
    s_out->stride = INT32_MIN;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_read_data](&read32) == STATUS_INVALID_PARAMETER);
    s_out->stride = 12; /* < 16 */
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_read_data](&read32) == STATUS_INVALID_PARAMETER);

    /* 7. Instance isolation & generation reuse rejection */
    status_p.transform = handle;
    status_p.accepts_input = 0;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_get_status](&status_p) == STATUS_SUCCESS);
    assert(status_p.accepts_input == 1);

    /* Switch to another instance ID -> all calls on old handle must reject! */
    g_live_layout.instance_id = 5002;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_get_status](&status_p) == STATUS_INVALID_HANDLE);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_push_data](&push32) == STATUS_INVALID_HANDLE);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_read_data](&read32) == STATUS_INVALID_HANDLE);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_drain](&handle) == STATUS_INVALID_HANDLE);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_flush](&handle) == STATUS_INVALID_HANDLE);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_destroy](&handle) == STATUS_INVALID_HANDLE);

    /* Reused instance ID with bumped generation -> must also reject! */
    g_live_layout.instance_id = 5001;
    g_live_layout.generation = 2;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_get_status](&status_p) == STATUS_INVALID_HANDLE);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_destroy](&handle) == STATUS_INVALID_HANDLE);

    /* Restore owning instance -> drain, flush, destroy cleanly */
    g_live_layout.generation = 1;
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_drain](&handle) == STATUS_SUCCESS);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_flush](&handle) == STATUS_SUCCESS);
    assert(__wine_unix_call_wow64_funcs[unix_wg_transform_destroy](&handle) == STATUS_SUCCESS);

    /* 8. Unsupported muxer entries return STATUS_NOT_SUPPORTED without touching pointers */
    assert(__wine_unix_call_wow64_funcs[unix_wg_muxer_create](NULL) == STATUS_NOT_SUPPORTED);
    assert(__wine_unix_call_wow64_funcs[unix_wg_muxer_push_sample](NULL) == STATUS_NOT_SUPPORTED);

    assert(munmap(shared, page) == 0);
    assert(munmap((void *)win_base, (size_t)UMESHU_GUEST_WINDOW_SIZE) == 0);
    printf("PASS test_winegstreamer_bridge (window=0x%llx)\n", (unsigned long long)win_base);
    return 0;
}
