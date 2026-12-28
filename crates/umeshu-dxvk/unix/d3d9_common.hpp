#pragma once

#include "backend_iface.hpp"
#include "umeshu_dxvk_d3d9_abi.h"
#include "umeshu_dxvk_d3d9_defs.h"

#include <algorithm>
#include <cstring>
#include <chrono>
#include <thread>

namespace umeshu::dxvk_native {

// DXVK's headless WSI has no physical scanout. Model the final 5% of
// each refresh interval as blanking, using the same phase for both APIs.
inline HRESULT d3d9RasterStatus(umeshu_d3d9_raster_params_t& p, uint32_t height, uint32_t hz, bool wait) {
    using namespace std::chrono;
    if (!height) return UMESHU_D3DERR_INVALIDCALL;
    if (!hz || hz > 1000) hz = 60;
    const auto period = nanoseconds(1000000000 / hz);
    const auto active = period * 95 / 100;
    const auto now = steady_clock::now();
    const auto phase = duration_cast<nanoseconds>(now.time_since_epoch()) % period;
    if (wait) {
        std::this_thread::sleep_until(now + (active - phase) + (phase >= active ? period : nanoseconds(0)));
    } else {
        p.in_vblank = phase >= active;
        p.scan_line = p.in_vblank ? 0 : uint32_t(phase.count() * height / active.count());
    }
    return UMESHU_D3D_OK;
}

inline bool isPlanar420(uint32_t format) {
    switch (format) {
        case UMESHU_D3DFMT_NV12:
        case UMESHU_D3DFMT_YV12:
        case UMESHU_D3DFMT_I420:
        case UMESHU_D3DFMT_IYUV:
        case UMESHU_D3DFMT_IMC1:
        case UMESHU_D3DFMT_IMC2:
        case UMESHU_D3DFMT_IMC3:
        case UMESHU_D3DFMT_IMC4:
            return true;
        default:
            return false;
    }
}

inline bool isBlockCompressedFormat(uint32_t fmt) {
    return fmt == UMESHU_D3DFMT_DXT1 || fmt == UMESHU_D3DFMT_DXT2 ||
           fmt == UMESHU_D3DFMT_DXT3 || fmt == UMESHU_D3DFMT_DXT4 ||
           fmt == UMESHU_D3DFMT_DXT5;
}

inline uint32_t computeD3D9RowBytes(uint32_t fmt, uint32_t width, uint32_t fallback_pitch) {
    switch (fmt) {
        case UMESHU_D3DFMT_DXT1:
            return ((width + 3u) / 4u) * 8u;
        case UMESHU_D3DFMT_DXT2:
        case UMESHU_D3DFMT_DXT3:
        case UMESHU_D3DFMT_DXT4:
        case UMESHU_D3DFMT_DXT5:
            return ((width + 3u) / 4u) * 16u;
        case UMESHU_D3DFMT_A8:
        case UMESHU_D3DFMT_L8:
            return width;
        case UMESHU_D3DFMT_R5G6B5:
        case UMESHU_D3DFMT_X1R5G5B5:
        case UMESHU_D3DFMT_A1R5G5B5:
        case UMESHU_D3DFMT_A4R4G4B4:
        case UMESHU_D3DFMT_A8L8:
        case UMESHU_D3DFMT_D16_LOCKABLE:
        case UMESHU_D3DFMT_D16:
        case UMESHU_D3DFMT_D15S1:
            return width * 2u;
        case UMESHU_D3DFMT_R8G8B8:
            return width * 3u;
        case UMESHU_D3DFMT_A8R8G8B8:
        case UMESHU_D3DFMT_X8R8G8B8:
        case UMESHU_D3DFMT_A2B10G10R10:
        case UMESHU_D3DFMT_A8B8G8R8:
        case UMESHU_D3DFMT_X8B8G8R8:
        case UMESHU_D3DFMT_G16R16:
        case UMESHU_D3DFMT_A2R10G10B10:
        case UMESHU_D3DFMT_D32:
        case UMESHU_D3DFMT_D24S8:
        case UMESHU_D3DFMT_D24X8:
        case UMESHU_D3DFMT_D24X4S4:
        case UMESHU_D3DFMT_R32F:
            return width * 4u;
        case UMESHU_D3DFMT_A16B16G16R16:
        case UMESHU_D3DFMT_A16B16G16R16F:
            return width * 8u;
        case UMESHU_D3DFMT_A32B32G32R32F:
            return width * 16u;
        default:
            return fallback_pitch;
    }
}

struct D3D9PlaneCopy {
    uint64_t native_offset, guest_offset;
    uint32_t stride, bytes, rows;
};

struct D3D9RectCopyLayout {
    uint64_t required_bytes = 0;
    D3D9PlaneCopy planes[3]{};
    bool repack = false;
};

// Planar locks use the native surface origin. Guest planes start after the
// requested rows, while native chroma starts after the entire luma plane.
inline D3D9RectCopyLayout computeLockedRectLayout(
    uint32_t fmt, uint32_t width, uint32_t height, int32_t pitch, const umeshu_d3d9_rect_t* rect)
{
    if (pitch <= 0 || !width || !height) return {};
    uint32_t x = 0, y = 0, w = width, h = height;
    if (rect) {
        if (rect->left < 0 || rect->top < 0 || rect->right <= rect->left || rect->bottom <= rect->top ||
            uint32_t(rect->right) > width || uint32_t(rect->bottom) > height) return {};
        x = rect->left;
        y = rect->top;
        w = rect->right - x;
        h = rect->bottom - y;
    }
    const uint32_t stride = pitch;
    D3D9RectCopyLayout out;
    if (!isPlanar420(fmt)) {
        const uint32_t rows = isBlockCompressedFormat(fmt) ? (h + 3u) / 4u : h;
        // For formats with unknown texel size a partial row cannot safely
        // be copied at full pitch from a horizontally offset lock.
        const uint32_t bytes = rect ? computeD3D9RowBytes(fmt, w, w == width ? stride : 0) : stride;
        if (!bytes || bytes > stride) return {};
        out.required_bytes = uint64_t(stride) * rows;
        if (bytes != stride) out.planes[0] = {0, 0, stride, bytes, rows};
        return out;
    }

    // A chroma sample covers 2x2 luma pixels. Reject split samples except
    // at the right/bottom edge of an odd-sized surface.
    if ((stride & 1u) || stride < width || ((x | y) & 1u) ||
        ((w & 1u) && x + w != width) || ((h & 1u) && y + h != height)) return {};
    const uint32_t cw = (w + 1u) / 2u;
    const uint32_t ch = h / 2u + h % 2u;
    const uint64_t p = stride;
    const bool separate = fmt == UMESHU_D3DFMT_IMC1 || fmt == UMESHU_D3DFMT_IMC3;
    const bool side_by_side = fmt == UMESHU_D3DFMT_IMC2 || fmt == UMESHU_D3DFMT_IMC4;
    // IMC1/3 use two full-stride planes starting on 16-line boundaries.
    auto starts = [separate](uint64_t lines) { return separate ? (lines + 15) & ~uint64_t(15) : lines; };
    const uint64_t native_uv = p * starts(height);
    const uint64_t guest_uv = p * starts(h);
    out.required_bytes = guest_uv + p * (separate ? starts(ch) + ch : ch);
    out.repack = w != width || h != height;
    if (!out.repack) return out; // Whole surface, including padding.
    out.planes[0] = {p * y + x, 0, stride, w, h};
    if (fmt == UMESHU_D3DFMT_NV12) {
        out.planes[1] = {native_uv + p * (y / 2) + x, guest_uv, stride, 2 * cw, ch};
    } else {
        const uint32_t cs = separate || side_by_side ? stride : stride / 2;
        const uint64_t first = native_uv + uint64_t(cs) * (y / 2) + x / 2;
        const uint64_t native_step = side_by_side ? p / 2 : cs * starts((uint64_t(height) + 1) / 2);
        const uint64_t guest_step = side_by_side ? p / 2 : cs * starts(ch);
        out.planes[1] = {first, guest_uv, cs, cw, ch};
        out.planes[2] = {first + native_step, guest_uv + guest_step, cs, cw, ch};
    }
    return out;
}

inline void copyD3D9RectRows(void* native, void* guest, const D3D9RectCopyLayout& layout, bool write_back) {
    auto* host = static_cast<uint8_t*>(native);
    auto* pe = static_cast<uint8_t*>(guest);
    if (!layout.planes[0].rows) {
        std::memcpy(write_back ? host : pe, write_back ? pe : host, layout.required_bytes);
        return;
    }
    for (const auto& plane : layout.planes) {
        for (uint32_t row = 0; row < plane.rows; ++row) {
            const size_t offset = size_t(row) * plane.stride;
            auto* a = host + plane.native_offset + offset;
            auto* b = pe + plane.guest_offset + offset;
            std::memcpy(write_back ? a : b, write_back ? b : a, plane.bytes);
        }
    }
}

struct ActiveD3D9Lock {
    void* mapped_va;
    uint64_t bounce_ptr;
    uint64_t byte_size;
    uint32_t flags;
    bool used_bounce;
    D3D9RectCopyLayout layout{};

    void copyBack() const {
        if (!used_bounce || (flags & UMESHU_D3DLOCK_READONLY)) return;
        void* guest = reinterpret_cast<void*>(uintptr_t(bounce_ptr));
        if (layout.required_bytes) copyD3D9RectRows(mapped_va, guest, layout, true);
        else if (byte_size) std::memcpy(mapped_va, guest, byte_size);
    }
};

inline HRESULT prepareD3D9Lock(umeshu_d3d9_lock_rect_params_t& p, void* bits, int32_t pitch,
                              const D3D9RectCopyLayout& layout, ActiveD3D9Lock& lock, BackendCounters& counters) {
    if (!bits || !layout.required_bytes) return UMESHU_D3DERR_INVALIDCALL;
    p.pitch = pitch;
    p.required_bytes = layout.required_bytes;
    const uint64_t va = reinterpret_cast<uintptr_t>(bits);
    p.used_bounce = p.force_bounce || layout.repack || va > UINT32_MAX || p.required_bytes > (1ull << 32) - va;
    p.direct_ptr = p.used_bounce ? 0 : va;
    if (p.used_bounce) {
        if (!p.bounce_ptr || p.bounce_capacity < p.required_bytes) return E_OUTOFMEMORY;
        if (!(p.flags & UMESHU_D3DLOCK_DISCARD))
            copyD3D9RectRows(bits, reinterpret_cast<void*>(uintptr_t(p.bounce_ptr)), layout, false);
    }
    lock = {bits, p.bounce_ptr, p.required_bytes, p.flags, !!p.used_bounce, layout};
    (p.used_bounce ? counters.map_bounce : counters.map_direct).fetch_add(1, std::memory_order_relaxed);
    return UMESHU_D3D_OK;
}

} // namespace umeshu::dxvk_native
