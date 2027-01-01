#pragma once

#include "umeshu_dxmt_abi.h"
#include "handle_table.hpp"
#include "renderer.hpp"
#include "../../umeshu-guest/include/umeshu_guest_bridge.hpp"

#include <atomic>
#include <cstdint>
#include <memory>

namespace umeshu::dxmt_native {

inline bool fitsGuestAddress(uint64_t address, uint64_t bytes) {
    return umeshu::guest::fitsGuestSpanIdentity32(address, bytes);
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
    virtual int32_t dispatch(
        uint32_t opcode,
        void* params,
        HandleTable& handles,
        const umeshu::guest::BridgeContext& ctx) = 0;

    int32_t dispatch(uint32_t opcode, void* params, HandleTable& handles) {
        return dispatch(opcode, params, handles, umeshu::guest::makeNativeHostContext());
    }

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
std::unique_ptr<NativeBackend> createDxmtNativeBackend();

/* Shared helpers exported by backend_dxmt.cpp for D3D10 / D3D9 / D3D8 native sub-backends. */
void  registerWindowSizeHint(uint64_t hwnd, uint32_t width, uint32_t height);

// Resolved once, with lifetimes owned by the native backend. The D3D headers
// declare incompatible COM types and stay local to their respective modules.
struct DxmtFactories {
    void* create8;
    void* create9;
    void* create9ex;
    void* create10;
};

std::shared_ptr<ColorTexture> swapChainBuffer(HandleTable& handles, umeshu_dxmt_handle_t handle);

/* Modular sub-backend dispatchers (D3D10: 0x0400..0x04FF, D3D9: 0x0500..0x05FF, D3D8: 0x0600..0x06FF). */
int32_t dispatchD3D10Dxmt(const DxmtFactories& factories, uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters,
                          const umeshu::guest::BridgeContext& ctx = umeshu::guest::makeNativeHostContext());
int32_t dispatchD3D10State(uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters,
                           const umeshu::guest::BridgeContext& ctx = umeshu::guest::makeNativeHostContext());
int32_t dispatchD3D9Dxmt(const DxmtFactories& factories, uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters,
                         const umeshu::guest::BridgeContext& ctx = umeshu::guest::makeNativeHostContext());
int32_t dispatchD3D9State(uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters,
                          const umeshu::guest::BridgeContext& ctx = umeshu::guest::makeNativeHostContext());
int32_t dispatchD3D8Dxmt(const DxmtFactories& factories, uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters,
                         const umeshu::guest::BridgeContext& ctx = umeshu::guest::makeNativeHostContext());
int32_t dispatchD3D8State(uint32_t opcode, void* params, HandleTable& handles, BackendCounters& counters,
                          const umeshu::guest::BridgeContext& ctx = umeshu::guest::makeNativeHostContext());

} // namespace umeshu::dxmt_native
