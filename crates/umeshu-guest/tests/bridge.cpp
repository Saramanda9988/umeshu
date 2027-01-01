// SPDX-License-Identifier: MIT
// The provider is loaded RTLD_LOCAL. Only the driver includes bridge code.
#include "umeshu_guest.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef UMESHU_TEST_OWNER
static uint64_t generation = 1;

extern "C" void advance_instance() { ++generation; }

extern "C" int32_t __wine_umeshu_guest_layout(umeshu_guest_layout_v1* out, uint32_t n, uint32_t abi) {
    assert(n == sizeof(*out) && abi == UMESHU_GUEST_ABI_VERSION);
    *out = {generation == 3 ? 0u : abi, n, 12, generation, UINT64_C(0x1000000000),
            UMESHU_GUEST_WINDOW_SIZE, UMESHU_GUEST_SHARED_ADDRESS, 32, UMESHU_GUEST_WINDOW,
            UMESHU_GUEST_FIXED, 4096, 4096, 65536};
    return 0;
}
#else
#include "umeshu_guest_bridge.hpp"

int main(int argc, char** argv) {
    using namespace umeshu::guest;
    assert(argc >= 2);
    assert(!isNtdllImageName("malformed-ntdll.so"));
    assert(isNtdllImageName("ntdll.dylib"));
    assert(isNtdllImageName("/data/app/lib/arm64/libwine_ntdll.so"));
    BridgeContext ctx{};
    assert(resolveCallContext(CallOrigin::NativeHost, ctx).ok());
    assert(!ctx.has_live_owner);
    if (!std::strcmp(argv[1], "missing")) {
        auto r = resolveCallContext(CallOrigin::WineWow64, ctx);
        if (std::getenv("UMESHU_GUEST32_MODE")) {
            assert(!r.ok() && r.ntstatus == kNtStatusProcedureNotFound);
        } else {
            assert(r.ok() && !ctx.has_live_owner && ctx.layout.base == 0);
        }
        return 0;
    }
    void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        std::fprintf(stderr, "loading local provider failed: %s\n", dlerror());
        return 1;
    }
    assert(!dlsym(RTLD_DEFAULT, "__wine_umeshu_guest_layout"));
    auto fn = resolveWineGuestLayoutFn();
    assert(fn && fn == reinterpret_cast<WineGuestLayoutFn>(dlsym(lib, "__wine_umeshu_guest_layout")));
    if (argc > 2 && !std::strcmp(argv[2], "wine")) {
        // Real ntdll before process initialization must reject the query.
        auto result = resolveCallContext(CallOrigin::WineWow64, ctx);
        assert(!result.ok() && uint32_t(result.ntstatus) == 0xc00000a3u);
        std::puts("Wine RTLD_LOCAL export resolved; uninitialized layout refused");
        return 0;
    }
    auto advance = reinterpret_cast<void (*)()>(dlsym(lib, "advance_instance"));
    assert(advance);
    assert(resolveCallContext(CallOrigin::WineWow64, ctx).ok());
    assert(ctx.window_mode && checkLiveInstance(ctx, 12, 1, true));
    // The launch request cannot change during a Wine process. The instance
    // itself can change and the next call must observe its generation.
    assert(setenv("UMESHU_GUEST32_MODE", "identity", 1) == 0);
    advance();
    assert(resolveCallContext(CallOrigin::WineWow64, ctx).ok());
    assert(!checkLiveInstance(ctx, 12, 1, true) && checkLiveInstance(ctx, 12, 2, true));
    advance();
    auto invalid = resolveCallContext(CallOrigin::WineWow64, ctx);
    assert(!invalid.ok() && invalid.ntstatus == kNtStatusRevisionMismatch);
    assert(!ctx.has_live_owner);
    dlclose(lib);
}
#endif
