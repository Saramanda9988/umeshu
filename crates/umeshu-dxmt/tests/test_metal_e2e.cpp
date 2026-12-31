#include "backend_iface.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace umeshu::dxmt_native;

extern "C" {
int metal_proxy_e2e();
int metal_d3d10_e2e();
int metal_d3d9_e2e();
int metal_d3d8_e2e();
}

struct Frame {
    uint32_t hash;
    uint8_t corner[4], center[4];
};
static Frame frame;

extern "C" void record_metal_frame(uint32_t hash, const uint8_t* corner, const uint8_t* center) {
    frame.hash = hash;
    std::memcpy(frame.corner, corner, 4);
    std::memcpy(frame.center, center, 4);
}

int main(int argc, char** argv) {
    bool json = argc == 2 && !std::strcmp(argv[1], "--json");
    setenv("UMESHU_DXMT_NATIVE_BACKEND", "metal", 1);
    umeshu_dxmt_ping_info_params_t ping{};
    ping.hdr.abi_version = UMESHU_DXMT_ABI_VERSION;
    ping.hdr.opcode = UMESHU_DXMT_OP_PING_INFO;
    ping.hdr.struct_size = sizeof(ping);
    if (umeshu_dxmt_native_dispatch(&ping) || ping.backend_type != UMESHU_DXMT_BACKEND_METAL_DIRECT) {
        const char* reason = metalDeviceFound() ? "MSL or pipeline initialization failed" : "No visible Metal device";
        if (json) std::printf("{\"backend\":\"METAL_DIRECT\",\"ok\":false,\"frames\":[],\"error\":\"%s\"}\n", reason);
        else std::fprintf(stderr, "test_metal_e2e: %s (%s)\n", metalDeviceFound() ? "FAIL" : "SKIP", reason);
        return metalDeviceFound() ? 1 : 77;
    }
    const struct { const char* api; int (*run)(); } cases[] = {
        {"d3d11", metal_proxy_e2e}, {"d3d10", metal_d3d10_e2e},
        {"d3d9", metal_d3d9_e2e}, {"d3d8", metal_d3d8_e2e}
    };
    if (json) std::printf("{\"backend\":\"METAL_DIRECT\",\"device\":\"%s\",\"frames\":[", ping.backend_name);
    // Each pair draws identical geometry with the same input format.
    // Compare the entire frame, including edge pixels, without assuming
    // the GPU rounds interpolants exactly like the CPU.
    uint32_t reference = 0;
    for (const auto& test : cases) {
        auto draws = completedMetalDraws();
        auto presents = completedMetalPresents();
        frame = {};
        assert(test.run() == 0);
        draws = completedMetalDraws() - draws;
        presents = completedMetalPresents() - presents;
        assert(draws && presents && frame.hash);
        if ((&test - cases) % 2 == 0) reference = frame.hash;
        else assert(frame.hash == reference);
        const auto* c = frame.corner;
        const auto* p = frame.center;
        if (json) {
            std::printf("%s{\"api\":\"%s\",\"fnv1a32\":\"0x%08x\",\"corner_rgba\":[%u,%u,%u,%u],"
                        "\"center_rgba\":[%u,%u,%u,%u],\"gpu_draws\":%llu,\"gpu_presents\":%llu}",
                        &test == cases ? "" : ",", test.api, frame.hash, c[0], c[1], c[2], c[3],
                        p[0], p[1], p[2], p[3], (unsigned long long)draws, (unsigned long long)presents);
        } else {
            std::printf("test_metal_e2e: %s %s OK (fnv1a32=0x%08x, center_rgba=%u,%u,%u,%u)\n",
                        ping.backend_name, test.api, frame.hash, p[0], p[1], p[2], p[3]);
        }
    }
    if (json) std::puts("],\"ok\":true}");
}
