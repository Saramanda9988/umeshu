/* Contract tests for umeshu_guest_media.h:
 * - Versioned ntdll layout query
 * - UMESHU_GUEST32_MODE=window + UMESHU_SHARED_DATA_MODE=relocated validation
 * - Pointer/buffer/string/WAVEFORMATEX/array/encode/decode/strided-video checks
 * - Multi-instance and generation-reuse isolation in mmap-backed 4 GiB windows
 */
#include <assert.h>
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
#include "wingdi.h"
#include "winternl.h"
#include "mmreg.h"
#include "umeshu_guest_media.h"

static umeshu_guest_layout_v1 g_live_layout;
static NTSTATUS g_live_status = STATUS_SUCCESS;
static unsigned int g_query_calls = 0;

/* Test implementation of the native ntdll import. */
__attribute__((visibility("default")))
NTSTATUS CDECL __wine_umeshu_guest_layout(umeshu_guest_layout_v1 *out, UINT size, UINT version)
{
    ++g_query_calls;
    if (!out || size != sizeof(*out)) return STATUS_INFO_LENGTH_MISMATCH;
    if (version != UMESHU_GUEST_ABI_VERSION) return STATUS_REVISION_MISMATCH;
    if (g_live_status != STATUS_SUCCESS) return g_live_status;
    *out = g_live_layout;
    return STATUS_SUCCESS;
}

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

static void make_window_layout(umeshu_guest_layout_v1 *l, uint64_t id, uint64_t gen,
                               uintptr_t base, uint64_t guest_end, uint64_t shared, uint32_t page)
{
    memset(l, 0, sizeof(*l));
    l->abi_version = UMESHU_GUEST_ABI_VERSION;
    l->struct_size = sizeof(*l);
    l->instance_id = id;
    l->generation = gen;
    l->base = (uint64_t)base;
    l->guest_end = guest_end;
    l->shared_data = shared;
    l->guest_bits = 32;
    l->guest32_mode = UMESHU_GUEST_WINDOW;
    l->shared_data_mode = UMESHU_GUEST_RELOCATED;
    l->host_page_size = page;
    l->guest_page_size = 4096;
    l->allocation_granularity = 65536;
    assert(umeshu_guest_validate(l) == UMESHU_GUEST_OK);
}

static void test_linked_layout_and_config_matrix(uint32_t page, uintptr_t win_base, uintptr_t shared_view)
{
    umeshu_guest_layout_v1 out;

    /* 1. Development config: UMESHU_GUEST32_MODE=window, UMESHU_SHARED_DATA_MODE=relocated */
    assert(setenv("UMESHU_GUEST32_MODE", "window", 1) == 0);
    assert(setenv("UMESHU_SHARED_DATA_MODE", "relocated", 1) == 0);
    make_window_layout(&g_live_layout, 101, 1, win_base, 0x7fff0000ULL, shared_view, page);
    g_live_status = STATUS_SUCCESS;

    assert(umeshu_guest_media_get_layout(&out, 1) == STATUS_SUCCESS);
    assert(g_query_calls >= 1);
    assert(out.base == win_base);
    assert(out.guest_bits == 32);
    assert(out.guest32_mode == UMESHU_GUEST_WINDOW);
    assert(out.shared_data_mode == UMESHU_GUEST_RELOCATED);
    assert(umeshu_guest_media_is_window32(&out) == 1);

    /* Native helpers keep the process layout without interpreting host pointers as G. */
    assert(umeshu_guest_media_get_layout(&out, 0) == STATUS_SUCCESS);
    assert(out.guest_bits == 32 && out.base == win_base);

    /* 2. 64-bit relocated layout with UMESHU_GUEST32_MODE=window + UMESHU_SHARED_DATA_MODE=relocated */
    memset(&g_live_layout, 0, sizeof(g_live_layout));
    g_live_layout.abi_version = UMESHU_GUEST_ABI_VERSION;
    g_live_layout.struct_size = sizeof(g_live_layout);
    g_live_layout.instance_id = 102;
    g_live_layout.generation = 1;
    g_live_layout.base = 0;
    g_live_layout.guest_end = UINT64_C(0x00007ffffffe0000);
    g_live_layout.shared_data = shared_view;
    g_live_layout.guest_bits = 64;
    g_live_layout.guest32_mode = UMESHU_GUEST_IDENTITY;
    g_live_layout.shared_data_mode = UMESHU_GUEST_RELOCATED;
    g_live_layout.host_page_size = page;
    g_live_layout.guest_page_size = 4096;
    g_live_layout.allocation_granularity = 65536;
    assert(umeshu_guest_media_get_layout(&out, 0) == STATUS_SUCCESS);
    assert(umeshu_guest_media_is_window32(&out) == 0);
    assert(umeshu_guest_media_get_layout(&out, 1) == STATUS_REVISION_MISMATCH);

    /* 3. Only ntdll chooses the actual layout. Changing process environment
     * after initialization has no effect on the linked driver. */
    make_window_layout(&g_live_layout, 103, 1, win_base, 0x7fff0000ULL, shared_view, page);
    g_live_layout.base = 0;
    g_live_layout.guest32_mode = UMESHU_GUEST_IDENTITY;
    assert(umeshu_guest_media_get_layout(&out, 1) == STATUS_SUCCESS);
    assert(out.guest32_mode == UMESHU_GUEST_IDENTITY);

    make_window_layout(&g_live_layout, 104, 1, win_base, 0x7fff0000ULL, shared_view, page);
    g_live_layout.shared_data = UMESHU_GUEST_SHARED_ADDRESS;
    g_live_layout.shared_data_mode = UMESHU_GUEST_FIXED;
    assert(umeshu_guest_validate(&g_live_layout) == UMESHU_GUEST_OK);
    assert(umeshu_guest_media_get_layout(&out, 1) == STATUS_SUCCESS);
    assert(out.shared_data_mode == UMESHU_GUEST_FIXED);

    /* 4. Provider errors & invalid layouts must reject */
    make_window_layout(&g_live_layout, 105, 1, win_base, 0x7fff0000ULL, shared_view, page);
    g_live_status = STATUS_REVISION_MISMATCH;
    assert(umeshu_guest_media_get_layout(&out, 1) == STATUS_REVISION_MISMATCH);
    g_live_status = STATUS_DEVICE_NOT_READY;
    assert(umeshu_guest_media_get_layout(&out, 1) == STATUS_DEVICE_NOT_READY);
    g_live_status = STATUS_SUCCESS;
    g_live_layout.abi_version = 99;
    assert(umeshu_guest_media_get_layout(&out, 1) == STATUS_REVISION_MISMATCH);

    /* 5. The linked driver trusts a valid snapshot even when the environment is stale. */
    make_window_layout(&g_live_layout, 106, 1, win_base, 0x7fff0000ULL, shared_view, page);
    assert(setenv("UMESHU_GUEST32_MODE", "bogus", 1) == 0);
    assert(umeshu_guest_media_get_layout(&out, 1) == STATUS_SUCCESS && out.instance_id == 106);
    assert(setenv("UMESHU_GUEST32_MODE", "window", 1) == 0);
    assert(setenv("UMESHU_SHARED_DATA_MODE", "bogus", 1) == 0);
    assert(umeshu_guest_media_get_layout(&out, 1) == STATUS_SUCCESS && out.instance_id == 106);

    /* 6. Pure resolver with NULL query_fn (legacy Wine fallback vs high-address rejection) */
    assert(umeshu_guest_media_resolve_layout(NULL, 1, "window", "fixed", &out) == STATUS_NOT_SUPPORTED);
    assert(umeshu_guest_media_resolve_layout(NULL, 1, "identity", "relocated", &out) == STATUS_NOT_SUPPORTED);
    assert(umeshu_guest_media_resolve_layout(NULL, 1, "window", "relocated", &out) == STATUS_NOT_SUPPORTED);
    assert(umeshu_guest_media_resolve_layout(NULL, 0, "identity", "relocated", &out) == STATUS_NOT_SUPPORTED);
    assert(umeshu_guest_media_resolve_layout(NULL, 1, NULL, NULL, &out) == STATUS_SUCCESS);
    assert(out.base == 0 && out.guest_bits == 32 && out.guest32_mode == UMESHU_GUEST_IDENTITY);
    assert(umeshu_guest_media_resolve_layout(NULL, 1, "identity", "fixed", &out) == STATUS_SUCCESS);
    assert(out.base == 0 && out.guest_bits == 32);
    assert(umeshu_guest_media_resolve_layout(NULL, 0, "identity", "fixed", &out) == STATUS_SUCCESS);
    assert(out.base == 0 && out.guest_bits == 64);
}

static void test_translation_and_bounds(uint32_t page, uintptr_t win_base, uintptr_t shared_view)
{
    umeshu_guest_layout_v1 l;
    const uint64_t guest_end = 0x80000000ULL;
    void *ptr = NULL;
    const char *cstr = NULL;
    const WCHAR *wstr = NULL;
    const WAVEFORMATEX *wf = NULL;
    uint32_t encoded = 0;
    uint32_t vid_bytes = 0;
    umeshu_guest_media_owner owner;
    char *tail_page;

    make_window_layout(&l, 200, 1, win_base, guest_end, shared_view, page);

    /* Commit the last host page before guest_end to test exact boundary strings & structs. */
    tail_page = (char *)(win_base + guest_end - page);
    assert(mprotect(tail_page, page, PROT_READ | PROT_WRITE) == 0);
    memset(tail_page, 'A', page);

    /* Required pointer: NULL is rejected (never becomes win_base). */
    assert(umeshu_guest_media_decode_required32(&l, 0, 4, &ptr) == UMESHU_GUEST_OUT_OF_RANGE);
    assert(ptr == NULL);

    /* Optional pointer: NULL maps to NULL cleanly. */
    assert(umeshu_guest_media_decode_optional32(&l, 0, 4, &ptr) == UMESHU_GUEST_OK);
    assert(ptr == NULL);

    /* Span overflow and tail out-of-range */
    assert(umeshu_guest_media_decode_required32(&l, 0xfffffff0ULL, 32, &ptr) == UMESHU_GUEST_OUT_OF_RANGE);
    assert(umeshu_guest_media_decode_required32(&l, guest_end - 8, 16, &ptr) == UMESHU_GUEST_OUT_OF_RANGE);
    assert(umeshu_guest_media_decode_required32(&l, guest_end - 8, 8, &ptr) == UMESHU_GUEST_OK);
    assert((uintptr_t)ptr == win_base + guest_end - 8);
    assert(umeshu_guest_media_decode_required32(&l, UINT64_C(0x100001000), 4, &ptr) == UMESHU_GUEST_OUT_OF_RANGE);

    /* Variable-length buffer */
    assert(umeshu_guest_media_decode_buffer32(&l, 0, 0, 0, &ptr) == UMESHU_GUEST_OK && ptr == NULL);
    assert(umeshu_guest_media_decode_buffer32(&l, guest_end - 4, 0, 0, &ptr) == UMESHU_GUEST_OK && ptr == NULL);
    assert(umeshu_guest_media_decode_buffer32(&l, guest_end, 0, 0, &ptr) == UMESHU_GUEST_OUT_OF_RANGE);
    assert(umeshu_guest_media_decode_buffer32(&l, 0, 16, 0, &ptr) == UMESHU_GUEST_OUT_OF_RANGE);
    assert(umeshu_guest_media_decode_buffer32(&l, 0, 16, 1, &ptr) == UMESHU_GUEST_OK && ptr == NULL);

    /* Array overflow */
    assert(umeshu_guest_media_decode_array32(&l, guest_end - 16, UINT64_MAX / 2, 4, 0, &ptr) == UMESHU_GUEST_OVERFLOW);

    /* Bounded C string: unterminated hitting guest_end is rejected without reading past guest_end! */
    assert(umeshu_guest_media_decode_cstr32(&l, guest_end - 8, 0, 64, &cstr) == UMESHU_GUEST_OUT_OF_RANGE);
    tail_page[page - 1] = '\0';
    assert(umeshu_guest_media_decode_cstr32(&l, guest_end - 8, 0, 64, &cstr) == UMESHU_GUEST_OK);
    assert(strlen(cstr) == 7);

    /* Bounded WCHAR string: unterminated and odd trailing byte rejected */
    memset(tail_page + page - 8, 0x41, 8);
    assert(umeshu_guest_media_decode_wstr32(&l, guest_end - 1, 0, 64, &wstr) == UMESHU_GUEST_OUT_OF_RANGE);
    assert(umeshu_guest_media_decode_wstr32(&l, guest_end - 8, 0, 64, &wstr) == UMESHU_GUEST_OUT_OF_RANGE);
    tail_page[page - 2] = 0;
    tail_page[page - 1] = 0;
    assert(umeshu_guest_media_decode_wstr32(&l, guest_end - 8, 0, 64, &wstr) == UMESHU_GUEST_OK);
    assert(wstr[3] == 0);

    /* WAVEFORMATEX vs WAVEFORMATEXTENSIBLE tail boundary */
    {
        WAVEFORMATEX *w_pcm = (WAVEFORMATEX *)(tail_page + page - sizeof(WAVEFORMATEX));
        memset(w_pcm, 0, sizeof(*w_pcm));
        w_pcm->wFormatTag = WAVE_FORMAT_PCM;
        assert(umeshu_guest_media_decode_waveformat32(&l, guest_end - sizeof(WAVEFORMATEX), &wf) == UMESHU_GUEST_OK);
        w_pcm->wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        /* Extensible format at guest_end - sizeof(WAVEFORMATEX) crosses guest_end -> must reject! */
        assert(umeshu_guest_media_decode_waveformat32(&l, guest_end - sizeof(WAVEFORMATEX), &wf) == UMESHU_GUEST_OUT_OF_RANGE);

        WAVEFORMATEXTENSIBLE *w_ext = (WAVEFORMATEXTENSIBLE *)(tail_page + page - sizeof(WAVEFORMATEXTENSIBLE));
        memset(w_ext, 0, sizeof(*w_ext));
        w_ext->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        assert(umeshu_guest_media_decode_waveformat32(&l, guest_end - sizeof(WAVEFORMATEXTENSIBLE), &wf) == UMESHU_GUEST_OK);
    }

    /* Encode host -> 32-bit guest span */
    assert(umeshu_guest_media_encode_span32(&l, NULL, 16, &encoded) == UMESHU_GUEST_OK && encoded == 0);
    assert(umeshu_guest_media_encode_span32(&l, (void *)win_base, 16, &encoded) == UMESHU_GUEST_OUT_OF_RANGE);
    assert(umeshu_guest_media_encode_span32(&l, tail_page + page - 16, 16, &encoded) == UMESHU_GUEST_OK);
    assert(encoded == (uint32_t)(guest_end - 16));
    assert(umeshu_guest_media_encode_span32(&l, tail_page + page - 16, 32, &encoded) == UMESHU_GUEST_OUT_OF_RANGE);
    assert(umeshu_guest_media_encode_span32(&l, &l, sizeof(l), &encoded) == UMESHU_GUEST_OUT_OF_RANGE);

    /* Strided video byte span checks */
    assert(umeshu_guest_media_video_span_bytes(640, 480, 4, 0, 0, 0, 0, &vid_bytes) == STATUS_SUCCESS);
    assert(vid_bytes == 640u * 480u * 4u);
    assert(umeshu_guest_media_video_span_bytes(640, -480, 4, 0, 0, 0, -2624, &vid_bytes) == STATUS_SUCCESS);
    assert(vid_bytes == 2624u * 480u);
    assert(umeshu_guest_media_video_span_bytes(640, 480, 4, 0, 0, 0, INT32_MIN, &vid_bytes) == STATUS_INVALID_PARAMETER);
    assert(umeshu_guest_media_video_span_bytes(640, 480, 4, 0, 0, 0, 1000, &vid_bytes) == STATUS_INVALID_PARAMETER);
    assert(umeshu_guest_media_video_span_bytes(1920, 1080, 1, 1, 0, 0, 2048, &vid_bytes) == STATUS_SUCCESS);
    assert(vid_bytes == 2048u * 1080u + 2048u * 540u);
    assert(umeshu_guest_media_video_span_bytes(1920, 1080, 1, 0, 1, 0, 2048, &vid_bytes) == STATUS_SUCCESS);
    assert(vid_bytes == 2048u * 1080u + 1024u * 540u * 2u);
    assert(umeshu_guest_media_video_span_bytes(65536, 65536, 4, 0, 0, 0, 0, &vid_bytes) == STATUS_INTEGER_OVERFLOW);

    /* Owner instance/generation isolation */
    umeshu_guest_media_owner_bind(&owner, &l);
    assert(umeshu_guest_media_owner_check(&owner, &l) == STATUS_SUCCESS);
    l.generation = 2;
    assert(umeshu_guest_media_owner_check(&owner, &l) == STATUS_INVALID_HANDLE);
    l.generation = 1;
    l.instance_id = 201;
    assert(umeshu_guest_media_owner_check(&owner, &l) == STATUS_INVALID_HANDLE);
    umeshu_guest_media_owner_bind(&owner, NULL);
    assert(umeshu_guest_media_owner_check(&owner, &l) == STATUS_INVALID_HANDLE);
}

int main(void)
{
    uint32_t page = (uint32_t)sysconf(_SC_PAGESIZE);
    uintptr_t win_base = reserve_aligned_window();
    void *shared_raw = mmap(NULL, 131072, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uintptr_t shared;

    assert(shared_raw != MAP_FAILED);
    shared = ((uintptr_t)shared_raw + 65535u) & ~(uintptr_t)65535u;
    assert(shared >= UMESHU_GUEST_WINDOW_SIZE);

    test_linked_layout_and_config_matrix(page, win_base, shared);
    test_translation_and_bounds(page, win_base, shared);

    assert(munmap(shared_raw, 131072) == 0);
    assert(munmap((void *)win_base, (size_t)UMESHU_GUEST_WINDOW_SIZE) == 0);
    printf("PASS test_guest_media_contract (host_page=%u layout_queries=%u)\n", page, g_query_calls);
    return 0;
}
