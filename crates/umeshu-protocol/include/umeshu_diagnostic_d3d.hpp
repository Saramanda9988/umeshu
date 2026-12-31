#pragma once

// Native D3D backends define UMESHU_D3D_OPCODE(name) to select their ABI.
// Keep their independently named opcode constants as the source of truth.
#include "umeshu_diagnostic_unix.h"
#include <atomic>

static inline void umeshu_report_d3d_failure(const char *backend, uint32_t opcode, int32_t hr)
{
    uint16_t kind;
    const char *operation;
    switch (opcode) {
#define UMESHU_FAILURE(name, type) case UMESHU_D3D_OPCODE(name): kind = UMESHU_DIAG_##type; operation = #name; break
        UMESHU_FAILURE(PING_INFO, GRAPHICS_FAILED);
        UMESHU_FAILURE(DXGI_CREATE_FACTORY, GRAPHICS_FAILED);
        UMESHU_FAILURE(DXGI_FACTORY_CREATE_SWAPCHAIN, GRAPHICS_FAILED);
        UMESHU_FAILURE(D3D11_CREATE_DEVICE, GRAPHICS_FAILED);
        UMESHU_FAILURE(D3D10_CREATE_DEVICE, GRAPHICS_FAILED);
        UMESHU_FAILURE(D3D9_CREATE_DEVICE, GRAPHICS_FAILED);
        UMESHU_FAILURE(D3D8_CREATE_DEVICE, GRAPHICS_FAILED);
        UMESHU_FAILURE(D3D8_DEV_CREATE_SWAPCHAIN, GRAPHICS_FAILED);
        UMESHU_FAILURE(DXGI_SWAPCHAIN_PRESENT, PRESENT_FAILED);
        UMESHU_FAILURE(D3D9_DEV_PRESENT, PRESENT_FAILED);
        UMESHU_FAILURE(D3D9_SC_PRESENT, PRESENT_FAILED);
        UMESHU_FAILURE(D3D8_DEV_PRESENT, PRESENT_FAILED);
        UMESHU_FAILURE(D3D8_SC_PRESENT, PRESENT_FAILED);
#undef UMESHU_FAILURE
        default: return;
    }
    // Device loss can repeat on every frame. Keep the first of each run of
    // identical failures and leave the ordinary success path untouched.
    static std::atomic<uint64_t> last{0};
    const uint64_t key = (uint64_t(opcode) << 32) | uint32_t(hr);
    if (last.exchange(key, std::memory_order_relaxed) != key)
        umeshu_diagnostic_send(kind, uint32_t(hr), 0, backend, operation);
}
