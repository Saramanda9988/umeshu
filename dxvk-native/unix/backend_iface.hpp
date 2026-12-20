#pragma once

#include "umeshu_dxvk_abi.h"
#include "handle_table.hpp"

#include <atomic>
#include <memory>

namespace umeshu::dxvk_native {

class NativeBackend {
public:
    virtual ~NativeBackend() = default;

    virtual uint32_t backendType() const = 0;
    virtual const char* backendName() const = 0;
    virtual int32_t dispatch(uint32_t opcode, void* params, HandleTable& handles) = 0;

    uint64_t mapDirectCount() const { return m_map_direct_count.load(std::memory_order_relaxed); }
    uint64_t mapBounceCount() const { return m_map_bounce_count.load(std::memory_order_relaxed); }
    uint64_t presentCount() const   { return m_present_count.load(std::memory_order_relaxed); }
    uint64_t drawCount() const      { return m_draw_count.load(std::memory_order_relaxed); }

protected:
    std::atomic<uint64_t> m_map_direct_count{0};
    std::atomic<uint64_t> m_map_bounce_count{0};
    std::atomic<uint64_t> m_present_count{0};
    std::atomic<uint64_t> m_draw_count{0};
};

std::unique_ptr<NativeBackend> createMockBackend();
std::unique_ptr<NativeBackend> createDxvkNativeBackend();

} // namespace umeshu::dxvk_native
