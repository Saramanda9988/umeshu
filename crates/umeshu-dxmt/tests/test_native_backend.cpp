#include "handle_table.hpp"
#include "backend_iface.hpp"
#include "call_sizes.hpp"
#include "proxy_common.h"
#include "umeshu_dxmt_d3d10_abi.h"
#include "umeshu_dxmt_d3d9_abi.h"
#include "wsi_modes.hpp"
#include "present.hpp"
#include "umeshu_dxmt_abi.h"
#include "umeshu_dxmt_d3d11_defs.h"
#include "wine_unix_entry.hpp"

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

using namespace umeshu::dxmt_native;

static void testHandleTableLifecycleAndConcurrency() {
    HandleTable table;
    std::atomic<int> destroyed{0};

    int* a = new int(42);
    umeshu_dxmt_handle_t h1 = table.insert(
        UMESHU_DXMT_KIND_D3D11_BUFFER, a,
        [&destroyed](void* p) {
            delete static_cast<int*>(p);
            destroyed.fetch_add(1, std::memory_order_relaxed);
        });
    assert(h1 != UMESHU_DXMT_HANDLE_INVALID);
    assert(umeshu_dxmt_handle_kind(h1) == UMESHU_DXMT_KIND_D3D11_BUFFER);

    // Wrong kind must fail lookup
    assert(table.lookup(h1, UMESHU_DXMT_KIND_D3D11_TEXTURE2D) == nullptr);
    auto obj = table.lookup(h1, UMESHU_DXMT_KIND_D3D11_BUFFER);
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
    umeshu_dxmt_handle_t h2 = table.insert(
        UMESHU_DXMT_KIND_D3D11_BUFFER, b,
        [&destroyed](void* p) {
            delete static_cast<int*>(p);
            destroyed.fetch_add(1, std::memory_order_relaxed);
        });
    assert(umeshu_dxmt_handle_slot(h2) == umeshu_dxmt_handle_slot(h1));
    assert(umeshu_dxmt_handle_gen(h2) != umeshu_dxmt_handle_gen(h1));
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
                    UMESHU_DXMT_KIND_D3D11_TEXTURE2D, val,
                    [&destroyed](void* p) {
                        delete static_cast<int*>(p);
                        destroyed.fetch_add(1, std::memory_order_relaxed);
                    });
                assert(h != UMESHU_DXMT_HANDLE_INVALID);
                assert(table.addRef(h) == 2);
                auto looked = table.lookup(h, UMESHU_DXMT_KIND_D3D11_TEXTURE2D);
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
    assert(__wine_unix_call_funcs[UMESHU_DXMT_UNIX_DISPATCH] != nullptr);
    assert(__wine_unix_call_wow64_funcs[UMESHU_DXMT_UNIX_DISPATCH] != nullptr);

    umeshu_dxmt_ping_info_params_t ping{};
    ping.hdr.abi_version = UMESHU_DXMT_ABI_VERSION;
    ping.hdr.opcode = UMESHU_DXMT_OP_PING_INFO;
    ping.hdr.struct_size = sizeof(ping);

    wine_ntstatus_t st = __wine_unix_call_wow64_funcs[UMESHU_DXMT_UNIX_DISPATCH](&ping);
    assert(st == WINE_STATUS_SUCCESS);
    assert(ping.hdr.hresult == S_OK);
    assert(ping.backend_type == UMESHU_DXMT_BACKEND_MOCK);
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

static void testBouncePool() {
    assert(fitsGuestAddress(0xfffff000, 4096));
    assert(!fitsGuestAddress(0xfffff000, 4097));
    assert(!fitsGuestAddress(0x100000000ULL, 1));
    // Active mappings remain pinned when all 64 idle cache slots are occupied.
    for (unsigned i = 1; i <= 80; ++i) {
        size_t capacity = 0;
        auto* ptr = static_cast<unsigned char*>(umeshu_bounce_acquire(i, 0, 4100, &capacity));
        assert(ptr && capacity >= 4100);
        ptr[4099] = i;
    }
    for (unsigned i = 1; i <= 80; ++i) {
        auto* ptr = static_cast<unsigned char*>(umeshu_bounce_acquire(i, 0, 4100, nullptr));
        assert(ptr && ptr[4099] == i);
        umeshu_bounce_unlock(i, 0);
        umeshu_bounce_unlock(i, 0);
    }
    for (unsigned i = 1; i <= 80; ++i) umeshu_bounce_release_for_resource(i);
}

static void testNativeLoaderFailureCleanup() {
    /* Missing d3d11 after dxgi succeeds must close dxgi and return nullptr cleanly. */
    setenv("UMESHU_DXMT_NATIVE_WINEMETAL_DYLIB", "/nonexistent/winemetal.dylib", 1);
    setenv("UMESHU_DXMT_NATIVE_DXGI_DYLIB", DXMT_FIXTURE, 1);
    setenv("UMESHU_DXMT_NATIVE_D3D11_DYLIB", "/nonexistent/d3d11.dylib", 1);
    assert(createDxmtNativeBackend() == nullptr);

#ifdef __APPLE__
    /* Opening a valid dylib that lacks DXGI/D3D11 symbols must fail isValid() and dlclose cleanly. */
    setenv("UMESHU_DXMT_NATIVE_DXGI_DYLIB", "/usr/lib/libSystem.B.dylib", 1);
    setenv("UMESHU_DXMT_NATIVE_D3D11_DYLIB", "/usr/lib/libSystem.B.dylib", 1);
    assert(createDxmtNativeBackend() == nullptr);
#endif
}

static void testNativeLoader() {
    testNativeLoaderFailureCleanup();
    for (auto key : {"UMESHU_DXMT_NATIVE_WINEMETAL_DYLIB", "UMESHU_DXMT_NATIVE_DXGI_DYLIB",
                     "UMESHU_DXMT_NATIVE_D3D11_DYLIB", "UMESHU_DXMT_NATIVE_D3D10CORE_DYLIB"})
        setenv(key, DXMT_FIXTURE, 1);
    auto backend = createDxmtNativeBackend();
    assert(backend && backend->backendType() == UMESHU_DXMT_BACKEND_DXMT_NATIVE);
    HandleTable table;
    int factory, adapter;
    umeshu_d3d10_create_device_params_t p{};
    p.factory = table.insert(UMESHU_DXMT_KIND_DXGI_FACTORY, &factory, nullptr);
    p.adapter = table.insert(UMESHU_DXMT_KIND_DXGI_ADAPTER, &adapter, nullptr);
    p.flags = 4;
    p.feature_level = 0xa100;
    assert(backend->dispatch(UMESHU_DXMT_OP_D3D10_CREATE_DEVICE, &p, table) == -1234);
}

static void testTruncatedCalls() {
    unsigned tested = 0;
    for (uint32_t opcode = 1; opcode <= UMESHU_DXMT_OP_D3D8_MAX; ++opcode) {
        umeshu_dxmt_call_header_t hdr{};
        if (minimumCallSize(opcode) <= sizeof(hdr)) continue;
        hdr.abi_version = UMESHU_DXMT_ABI_VERSION;
        hdr.opcode = opcode;
        hdr.struct_size = sizeof(hdr);
        assert(umeshu_dxmt_native_dispatch(&hdr) == E_INVALIDARG);
        ++tested;
    }
    assert(tested == 400);
}

int main() {
    testFullscreenModes();
    testNativeRegion();
    setenv("UMESHU_DXMT_NATIVE_BACKEND", "mock", 1);
    testHandleTableLifecycleAndConcurrency();
    testWineUnixDispatchTable();
    testTruncatedCalls();
    testBouncePool();
#ifdef __APPLE__
    auto metal = createMetalBackend();
    if (metal) {
        assert(metal->backendType() == UMESHU_DXMT_BACKEND_METAL_DIRECT);
        HandleTable table;
        umeshu_dxgi_create_factory_params_t p{};
        assert(metal->dispatch(UMESHU_DXMT_OP_DXGI_CREATE_FACTORY, &p, table) == S_OK);
        assert(table.release(p.out_factory, nullptr));
    } else {
        assert(!metalDeviceFound());
        std::puts("test_native_backend: SKIP Metal factory (No visible Metal device)");
    }
#endif
    testNativeLoader();
    std::printf("test_native_backend: OK\n");
    return 0;
}
