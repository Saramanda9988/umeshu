#ifndef UMESHU_D3D_CACHE_TEST_H
#define UMESHU_D3D_CACHE_TEST_H

#include <pthread.h>

static const struct {
    RGNDATAHEADER header;
    RECT rect;
} test_region = {{sizeof(RGNDATAHEADER), 1, 1, sizeof(RECT), {1, 2, 20, 21}}, {1, 2, 20, 21}};

static int32_t check_dirty_dispatch(void* params) {
#ifdef UMESHU_DXMT_D3D8_ABI_H
    const umeshu_d3d8_present_call_params_t* p = params;
#else
    const umeshu_d3d9_present_call_params_t* p = params;
#endif
    assert(p->hdr.struct_size == sizeof(*p) && p->dirty.present);
    assert(!memcmp(&p->dirty.bounds, &test_region.rect, sizeof(RECT)));
    return umeshu_dxmt_native_dispatch(params);
}

static void test_malformed_region(void) {
    umeshu_d3d_dirty_region_t dirty = {0};
    RGNDATAHEADER h = test_region.header;
    h.nCount = UINT32_MAX;
    umeshu_pack_dirty_region(&dirty, (const RGNDATA*)&h);
    assert(!dirty.present);
    h.nCount = 2;
    umeshu_pack_dirty_region(&dirty, (const RGNDATA*)&h);
    assert(!dirty.present);
    h.nCount = 1;
    h.rcBound.right = h.rcBound.left;
    umeshu_pack_dirty_region(&dirty, (const RGNDATA*)&h);
    assert(!dirty.present);
    h = test_region.header;
    h.dwSize--;
    umeshu_pack_dirty_region(&dirty, (const RGNDATA*)&h);
    assert(!dirty.present);
}

static unsigned dispatches;
static uint32_t fail_opcode;
static void (*after_dispatch)(void);

static void* run_concurrent_call(void* unused) {
    (void)unused;
    after_dispatch();
    return NULL;
}

static int32_t count_dispatch(void* params) {
    ++dispatches;
    if (fail_opcode && ((umeshu_dxmt_call_header_t*)params)->opcode == fail_opcode)
        return E_FAIL;
    int32_t hr = umeshu_dxmt_native_dispatch(params);
    if (after_dispatch) {
        /* Interleave at a deterministic point without racing the mock's state.
         * The worker has no dispatch override and must be able to take the lock. */
        pthread_t worker;
        assert(pthread_create(&worker, NULL, run_concurrent_call, NULL) == 0);
        assert(pthread_join(worker, NULL) == 0);
        after_dispatch = NULL;
    }
    return hr;
}

#define EXPECT_CALLS(count, call) do { \
    dispatches = 0; \
    assert((call) == S_OK); \
    assert(dispatches == (count)); \
} while (0)

static uint64_t live_handles(void) {
    umeshu_dxmt_stats_params_t stats = {0};
    assert(umeshu_proxy_call(UMESHU_DXMT_OP_GET_STATS, &stats, sizeof(stats)) == S_OK);
    return stats.live_handles;
}

#endif
