#pragma once

#include "backend_iface.hpp"
#include "umeshu_dxvk_d3d9_abi.h"
#include "umeshu_dxvk_d3d9_defs.h"

#include <algorithm>
#include <cstring>
#include "d3d_raster.hpp"

namespace umeshu::dxvk_native {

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

struct D3D9LockKey {
    umeshu_dxvk_handle_t handle = 0;
    uint32_t level = 0;
    bool operator==(const D3D9LockKey& o) const {
        return handle == o.handle && level == o.level;
    }
};

struct D3D9LockKeyHash {
    size_t operator()(const D3D9LockKey& k) const {
        const uint64_t mixed = (k.handle * 0x9E3779B97F4A7C15ULL) ^ (static_cast<uint64_t>(k.level) << 17);
        return static_cast<size_t>(mixed ^ (mixed >> 32));
    }
};

struct ActiveD3D9Lock {
    std::shared_ptr<BackendObject> owner_ref;
    void* mapped_va = nullptr;
    void* bounce_host = nullptr;
    uint64_t bounce_guest = 0;
    uint64_t byte_size = 0;
    uint64_t instance_id = 0;
    uint64_t generation = 0;
    uint32_t flags = 0;
    bool used_bounce = false;
    bool has_live_owner = false;
    D3D9RectCopyLayout layout{};

    bool matchesInstance(const umeshu::guest::BridgeContext& ctx) const {
        return umeshu::guest::checkLiveInstance(ctx, instance_id, generation, has_live_owner);
    }

    void copyBack() const {
        if (!used_bounce || (flags & UMESHU_D3DLOCK_READONLY) || !bounce_host || !mapped_va) return;
        if (layout.required_bytes) copyD3D9RectRows(mapped_va, bounce_host, layout, true);
        else if (byte_size) std::memcpy(mapped_va, bounce_host, static_cast<size_t>(byte_size));
    }
};

inline HRESULT prepareD3D9Lock(
    umeshu_d3d9_lock_rect_params_t& p,
    void* bits,
    int32_t pitch,
    const D3D9RectCopyLayout& layout,
    std::shared_ptr<BackendObject> owner_ref,
    const umeshu::guest::BridgeContext& ctx,
    ActiveD3D9Lock& lock,
    BackendCounters& counters)
{
    if (!bits || !layout.required_bytes) return UMESHU_D3DERR_INVALIDCALL;
    p.pitch = pitch;
    p.required_bytes = layout.required_bytes;

    uint64_t direct_guest = 0;
    const bool direct_ok = !p.force_bounce && !layout.repack &&
                           umeshu::guest::encodeHostSpan32(ctx, bits, layout.required_bytes, &direct_guest);
    p.used_bounce = direct_ok ? 0u : 1u;
    p.direct_ptr = direct_ok ? direct_guest : 0u;

    void* bounce_host = nullptr;
    if (p.used_bounce) {
        if (!p.bounce_ptr || p.bounce_capacity < p.required_bytes) return E_OUTOFMEMORY;
        if (!umeshu::guest::decodeGuestSpan(ctx, p.bounce_ptr, p.bounce_capacity, true, &bounce_host)) {
            return UMESHU_D3DERR_INVALIDCALL;
        }
        if (!(p.flags & UMESHU_D3DLOCK_DISCARD)) {
            copyD3D9RectRows(bits, bounce_host, layout, false);
        }
    }

    lock = ActiveD3D9Lock{};
    lock.owner_ref = std::move(owner_ref);
    lock.mapped_va = bits;
    lock.bounce_host = bounce_host;
    lock.bounce_guest = p.used_bounce ? p.bounce_ptr : 0u;
    lock.byte_size = p.required_bytes;
    lock.instance_id = ctx.layout.instance_id;
    lock.generation = ctx.layout.generation;
    lock.flags = p.flags;
    lock.used_bounce = (p.used_bounce != 0u);
    lock.has_live_owner = ctx.has_live_owner;
    lock.layout = layout;
    (p.used_bounce ? counters.map_bounce : counters.map_direct).fetch_add(1, std::memory_order_relaxed);
    return UMESHU_D3D_OK;
}

inline HRESULT prepareD3D9BufLock(
    umeshu_d3d9_buf_lock_params_t& p,
    void* mapped_va,
    uint64_t req,
    std::shared_ptr<BackendObject> owner_ref,
    const umeshu::guest::BridgeContext& ctx,
    ActiveD3D9Lock& lock,
    BackendCounters& counters)
{
    if (!mapped_va || req == 0u) return UMESHU_D3DERR_INVALIDCALL;
    p.required_bytes = req;

    uint64_t direct_guest = 0;
    const bool direct_ok = !p.force_bounce &&
                           umeshu::guest::encodeHostSpan32(ctx, mapped_va, req, &direct_guest);
    p.used_bounce = direct_ok ? 0u : 1u;
    p.direct_ptr = direct_ok ? direct_guest : 0u;

    void* bounce_host = nullptr;
    if (p.used_bounce) {
        if (!p.bounce_ptr || p.bounce_capacity < req) return E_OUTOFMEMORY;
        if (!umeshu::guest::decodeGuestSpan(ctx, p.bounce_ptr, p.bounce_capacity, true, &bounce_host)) {
            return UMESHU_D3DERR_INVALIDCALL;
        }
        if (!(p.flags & (UMESHU_D3DLOCK_DISCARD | UMESHU_D3DLOCK_NOOVERWRITE))) {
            std::memcpy(bounce_host, mapped_va, static_cast<size_t>(req));
        }
    }

    lock = ActiveD3D9Lock{};
    lock.owner_ref = std::move(owner_ref);
    lock.mapped_va = mapped_va;
    lock.bounce_host = bounce_host;
    lock.bounce_guest = p.used_bounce ? p.bounce_ptr : 0u;
    lock.byte_size = req;
    lock.instance_id = ctx.layout.instance_id;
    lock.generation = ctx.layout.generation;
    lock.flags = p.flags;
    lock.used_bounce = (p.used_bounce != 0u);
    lock.has_live_owner = ctx.has_live_owner;
    (p.used_bounce ? counters.map_bounce : counters.map_direct).fetch_add(1, std::memory_order_relaxed);
    return UMESHU_D3D_OK;
}

} // namespace umeshu::dxvk_native
