// Test the installed Unix module with exactly the dependency directory Wine will use.
// This binary does not link a renderer or instantiate a Metal device.
#include "umeshu_dxmt_abi.h"
#include "wine_unix_entry.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const std::string mode = argv[2];
    const bool reject = mode == "mock" || mode == "metal" || mode == "missing-library";
    for (auto* key : {"WINEMETAL", "DXGI", "D3D11", "D3D10CORE", "D3D9", "D3D8"}) {
        unsetenv((std::string("UMESHU_DXMT_NATIVE_") + key + "_DYLIB").c_str());
    }
    setenv("UMESHU_DXMT_NATIVE_DIR", argv[1], 1);
    const auto path = std::string(argv[1]) + "/dxmt_native.so";
    if (mode == "missing-library") {
        setenv("UMESHU_DXMT_NATIVE_BACKEND", "auto", 1);
        // A regular file cannot contain a library. A fallback search here would
        // incorrectly mask a missing D3D9 implementation in the selected runtime.
        setenv("UMESHU_DXMT_NATIVE_D3D9_DYLIB", (path + "/d3d9.dylib").c_str(), 1);
    } else {
        setenv("UMESHU_DXMT_NATIVE_BACKEND", argv[2], 1);
    }
    void* image = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!image) {
        std::fprintf(stderr, "DXMT: %s\n", dlerror());
        return 1;
    }
    auto* wow64 = static_cast<const wine_unixlib_entry_t*>(dlsym(image, "__wine_unix_call_wow64_funcs"));
    if (!wow64 || !wow64[UMESHU_DXMT_UNIX_DISPATCH]) {
        std::fprintf(stderr, "DXMT: missing Wine WoW64 dispatch table\n");
        return 1;
    }
    umeshu_dxmt_ping_info_params_t ping{};
    ping.hdr.abi_version = UMESHU_DXMT_ABI_VERSION;
    ping.hdr.opcode = UMESHU_DXMT_OP_PING_INFO;
    ping.hdr.struct_size = sizeof(ping);
    const auto status = wow64[UMESHU_DXMT_UNIX_DISPATCH](&ping);
    std::printf("DXMT Wine WoW64 PING_INFO (%s): status=%#x hresult=%#x backend=%.*s type=%u bits=%u\n",
                argv[2], unsigned(status), unsigned(ping.hdr.hresult), int(sizeof(ping.backend_name)),
                ping.backend_name, ping.backend_type, ping.host_ptr_bits);
    if (status != WINE_STATUS_SUCCESS || ping.host_ptr_bits != 64) return 1;
    if (reject) return ping.hdr.hresult >= 0 || ping.backend_type != UMESHU_DXMT_BACKEND_NONE;
    return ping.hdr.hresult != 0 || ping.backend_type != UMESHU_DXMT_BACKEND_DXMT_NATIVE;
}
