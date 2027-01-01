// SPDX-License-Identifier: MIT
// Exercise the genuine non-DXMT_NATIVE tables in the staged Unix library.
// Only the window test substitutes an owner for an initialized Windows PE.
#include "umeshu_guest.h"
#include "winemetal_thunks.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>

using Call = uint32_t (*)(void*);
using Table = Call const*;

#ifdef TEST_OWNER
static umeshu_guest_layout_v1 owner;
extern "C" int32_t __wine_umeshu_guest_layout(umeshu_guest_layout_v1* result, uint32_t size, uint32_t abi) {
    assert(result && size == sizeof(owner) && abi == UMESHU_GUEST_ABI_VERSION);
    *result = owner;
    return 0;
}
#endif

static void* load(const char* file) {
    void* lib = dlopen(file, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        std::fprintf(stderr, "dlopen %s: %s\n", file, dlerror());
        std::abort();
    }
    return lib;
}

static void read_device(Table table, char* host, uint64_t guest) {
    // Indices and structures match src/winemetal/winemetal_thunks.c.
    unixcall_generic_obj_ret devices{};
    assert(table[4](&devices) == 0 && devices.ret);
    unixcall_generic_obj_uint64_ret count{devices.ret, 0};
    assert(table[3](&count) == 0 && count.ret);
    unixcall_generic_obj_uint64_obj_ret first{devices.ret, 0, 0};
    assert(table[2](&first) == 0 && first.ret);
    unixcall_generic_obj_obj_ret name{first.ret, 0};
    assert(table[7](&name) == 0 && name.ret);
    unixcall_nsstring_getcstring copy{name.ret, guest, 128, WMTUTF8StringEncoding, 0};
    assert(table[8](&copy) == 0 && copy.ret && host[0]);
    assert(copy.buffer_ptr == guest);
    std::printf("WineMetal device: %s\n", host);
#ifdef TEST_OWNER
    if (guest != uintptr_t(host)) {
        copy.buffer_ptr = UINT32_MAX - 3;
        assert(table[8](&copy) == 0xc0000005u);
        ++owner.abi_version;
        assert(table[4](&devices) == 0xc0000059u);
        --owner.abi_version;
    }
#endif
    assert(table[1](&devices) == 0);
}

int main(int argc, char** argv) {
    assert(argc == 5);
    @autoreleasepool {
        load(argv[1]);
        load(argv[2]);
        auto lib = load(argv[3]);
        auto native = reinterpret_cast<Table>(dlsym(lib, "__wine_unix_call_funcs"));
        auto wow = reinterpret_cast<Table>(dlsym(lib, "__wine_unix_call_wow64_funcs"));
        assert(native && wow && native != wow && native[4] != wow[4]);
        char title[128]{};
        read_device(native, title, uintptr_t(title));
#ifdef TEST_OWNER
        const auto size = size_t(sysconf(_SC_PAGESIZE));
        auto buffer = static_cast<char*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
        assert(buffer != MAP_FAILED);
        uint64_t base = uintptr_t(buffer) & ~(UMESHU_GUEST_WINDOW_SIZE - 1);
        uint64_t guest = uintptr_t(buffer) - base;
        assert(base && guest && guest + 128 <= UMESHU_GUEST_WINDOW_SIZE);
        owner = {1, sizeof(owner), 42, 1, base, UMESHU_GUEST_WINDOW_SIZE, UMESHU_GUEST_SHARED_ADDRESS,
                 32, UMESHU_GUEST_WINDOW, UMESHU_GUEST_FIXED, uint32_t(size), 4096, 65536};
        read_device(wow, buffer, guest);
        assert(std::strcmp(title, buffer) == 0);
        assert(munmap(buffer, size) == 0);
        std::puts("WineMetal synthetic window: name, range and ABI checks passed");
#else
        unixcall_generic_obj_ret devices{};
        const uint32_t expected = !std::strcmp(argv[4], "uninitialized") ? 0xc00000a3u :
                                  !std::strcmp(argv[4], "legacy") ? 0 : 0xc00000bbu;
        uint32_t result = wow[4](&devices);
        std::printf("WineMetal %s: %#x\n", argv[4], result);
        assert(result == expected);
        if (result == 0) assert(devices.ret && wow[1](&devices) == 0);
        else assert(!devices.ret);
#endif
    }
}
