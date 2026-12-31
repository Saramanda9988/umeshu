#pragma once

#include "umeshu_dxmt_abi.h"
#include "handle_table.hpp"
#include "renderer.hpp"

#include <atomic>
#include <cstdint>
#include <memory>

namespace umeshu::dxmt_native {

inline bool fitsGuestAddress(uint64_t address, uint64_t bytes) {
    return address && address <= UINT32_MAX && bytes <= (1ull << 32) - address;
}

struct BackendCounters {
    std::atomic<uint64_t> map_direct{0};
    std::atomic<uint64_t> map_bounce{0};
    std::atomic<uint64_t> present{0};
    std::atomic<uint64_t> draw{0};
};

class NativeBackend {
public:
    virtual ~NativeBackend() = default;

    virtual uint32_t backendType() const = 0;
    virtual const char* backendName() const = 0;
    virtual int32_t dispatch(uint32_t opcode, void* params, HandleTable& handles) = 0;

    BackendCounters& counters() { return m_counters; }
    const BackendCounters& counters() const { return m_counters; }

    uint64_t mapDirectCount() const { return m_counters.map_direct.load(std::memory_order_relaxed); }
    uint64_t mapBounceCount() const { return m_counters.map_bounce.load(std::memory_order_relaxed); }
    uint64_t presentCount() const   { return m_counters.present.load(std::memory_order_relaxed); }
    uint64_t drawCount() const      { return m_counters.draw.load(std::memory_order_relaxed); }

protected:
    BackendCounters m_counters;
};

std::unique_ptr<NativeBackend> createMockBackend();
std::unique_ptr<NativeBackend> createMetalBackend();
bool metalDeviceFound();
uint64_t completedMetalDraws();
uint64_t completedMetalPresents();
uint64_t completedMetalHostPresents();
uint64_t completedMetalHostZeroCopyPresents();
std::unique_ptr<NativeBackend> createDxmtNativeBackend();

/* Shared helpers exported by backend_dxmt.cpp for D3D10 / D3D9 / D3D8 native sub-backends. */
void  registerWindowSizeHint(uint64_t hwnd, uint32_t width, uint32_t height);
void  registerUmeshuWsiCallbacks(void* dxmt_lib_handle);
void* openDxmtNativeLibrary(const char* env_var, const char* const* candidates, size_t count);

std::shared_ptr<ColorTexture> swapChainBuffer(HandleTable& handles, umeshu_dxmt_handle_t handle);
std::unique_ptr<NativeBackend> createRenderBackend(std::unique_ptr<Renderer> renderer);

/* Modular sub-backend dispatchers (D3D10: 0x0400..0x04FF, D3D9: 0x0500..0x05FF, D3D8: 0x0600..0x06FF). */
int32_t dispatchD3D10Dxmt(uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters);
int32_t dispatchD3D10State(uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters, Renderer* renderer);
int32_t dispatchD3D9Dxmt(uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters);
int32_t dispatchD3D9State(uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters, Renderer* renderer);
int32_t dispatchD3D8Dxmt(uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters);
int32_t dispatchD3D8State(uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters, Renderer* renderer);

} // namespace umeshu::dxmt_native
