#include "handle_table.hpp"
#include "wsi_modes.hpp"
#include "present.hpp"
#include "umeshu_dxvk_abi.h"
#include "umeshu_dxvk_d3d11_defs.h"
#include "wine_unix_entry.hpp"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

using namespace umeshu::dxvk_native;

static void testHandleTableLifecycleAndConcurrency() {
    HandleTable table;
    std::atomic<int> destroyed{0};

    int* a = new int(42);
    umeshu_dxvk_handle_t h1 = table.insert(
        UMESHU_DXVK_KIND_D3D11_BUFFER, a,
        [&destroyed](void* p) {
            delete static_cast<int*>(p);
            destroyed.fetch_add(1, std::memory_order_relaxed);
        });
    assert(h1 != UMESHU_DXVK_HANDLE_INVALID);
    assert(umeshu_dxvk_handle_kind(h1) == UMESHU_DXVK_KIND_D3D11_BUFFER);

    // Wrong kind must fail lookup
    assert(table.lookup(h1, UMESHU_DXVK_KIND_D3D11_TEXTURE2D) == nullptr);
    auto obj = table.lookup(h1, UMESHU_DXVK_KIND_D3D11_BUFFER);
    assert(obj != nullptr && *static_cast<int*>(obj->ptr) == 42);
    obj.reset();

    assert(table.addRef(h1) == 2);
    uint32_t rc = 99;
    assert(table.release(h1, &rc) && rc == 1);
    assert(destroyed.load() == 0);
    assert(table.release(h1, &rc) && rc == 0);
    assert(destroyed.load() == 1);

    // Double release and stale lookup must fail deterministically
    assert(!table.release(h1, &rc));
    assert(table.lookup(h1) == nullptr);

    // Slot reuse must increment generation so old h1 stays invalid
    int* b = new int(99);
    umeshu_dxvk_handle_t h2 = table.insert(
        UMESHU_DXVK_KIND_D3D11_BUFFER, b,
        [&destroyed](void* p) {
            delete static_cast<int*>(p);
            destroyed.fetch_add(1, std::memory_order_relaxed);
        });
    assert(umeshu_dxvk_handle_slot(h2) == umeshu_dxvk_handle_slot(h1));
    assert(umeshu_dxvk_handle_gen(h2) != umeshu_dxvk_handle_gen(h1));
    assert(table.lookup(h1) == nullptr);
    assert(table.lookup(h2) != nullptr);
    assert(table.release(h2, nullptr));
    assert(destroyed.load() == 2);

    // Multi-threaded insert / lookup / addRef / release stress test
    constexpr int kThreads = 4;
    constexpr int kIters = 500;
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; t++) {
        threads.emplace_back([&table, &destroyed, t]() {
            for (int i = 0; i < kIters; i++) {
                int* val = new int(t * 10000 + i);
                auto h = table.insert(
                    UMESHU_DXVK_KIND_D3D11_TEXTURE2D, val,
                    [&destroyed](void* p) {
                        delete static_cast<int*>(p);
                        destroyed.fetch_add(1, std::memory_order_relaxed);
                    });
                assert(h != UMESHU_DXVK_HANDLE_INVALID);
                assert(table.addRef(h) == 2);
                auto looked = table.lookup(h, UMESHU_DXVK_KIND_D3D11_TEXTURE2D);
                assert(looked && *static_cast<int*>(looked->ptr) == t * 10000 + i);
                looked.reset();
                uint32_t rem = 0;
                assert(table.release(h, &rem) && rem == 1);
                assert(table.release(h, &rem) && rem == 0);
            }
        });
    }
    for (auto& th : threads) th.join();

    HandleStats st = table.stats();
    assert(st.live_handles == 0);
    assert(st.created_total == st.destroyed_total);
    assert(destroyed.load() == 2 + kThreads * kIters);
}

static void testWineUnixDispatchTable() {
    // Verify Wine unixlib tables export the dispatch entry point cleanly.
    assert(__wine_unix_call_funcs[UMESHU_DXVK_UNIX_DISPATCH] != nullptr);
    assert(__wine_unix_call_wow64_funcs[UMESHU_DXVK_UNIX_DISPATCH] != nullptr);

    umeshu_dxvk_ping_info_params_t ping{};
    ping.hdr.abi_version = UMESHU_DXVK_ABI_VERSION;
    ping.hdr.opcode = UMESHU_DXVK_OP_PING_INFO;
    ping.hdr.struct_size = sizeof(ping);

    wine_ntstatus_t st = __wine_unix_call_wow64_funcs[UMESHU_DXVK_UNIX_DISPATCH](&ping);
    assert(st == WINE_STATUS_SUCCESS);
    assert(ping.hdr.hresult == S_OK);
    assert(ping.backend_type == UMESHU_DXVK_BACKEND_MOCK);
    assert(ping.host_ptr_bits == sizeof(void*) * 8u);
    assert(std::strlen(ping.backend_name) > 0);
}

static void testFullscreenModes() {
    FullscreenModes modes;
    assert(!modes.current());
    modes.set(1, 800, 600, 0);
    modes.set(2, 1920, 1080, 59940);
    assert(modes.current()->refresh == 59940 && modes.find(1)->refresh == 60000);
    modes.set(1, 640, 480, 75000);
    assert(modes.current()->width == 640 && modes.find(2)->height == 1080);
    modes.set(2, 0, 0, 0);
    assert(!modes.find(2) && modes.current()->refresh == 75000);
    modes.set(2, 1024, 768, 60000);
    modes.set(2, 0, 0, 0);
    assert(modes.current()->height == 480);
    modes.set(1, 0, 0, 0);
    assert(!modes.current());
}

static void testNativeRegion() {
    NativeDirtyRegion storage;
    umeshu_d3d_dirty_region_t dirty{1, 0, {3, 4, 13, 15}};
    assert(storage.pack(dirty));
    assert(storage.header.nCount == 1 && storage.header.nRgnSize == sizeof(RECT));
    assert(storage.rect.left == 3 && storage.rect.bottom == 15);
    assert(!std::memcmp(&storage.header.rcBound, &storage.rect, sizeof(RECT)));
    dirty.bounds.right = 0;
    assert(!storage.pack(dirty));
}

int main() {
    testFullscreenModes();
    testNativeRegion();
    setenv("UMESHU_DXVK_NATIVE_BACKEND", "mock", 1);
    testHandleTableLifecycleAndConcurrency();
    testWineUnixDispatchTable();
    std::printf("test_native_backend: OK\n");
    return 0;
}
