#pragma once

// Private helpers for both native D3D8 bridges. The including translation
// unit supplies its ABI and D3D8 COM declarations.
#include "umeshu_guest_bridge.hpp"
#include "umeshu_guest_d3d8_tokens.h"
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <cstring>

namespace umeshu::guest::d3d8 {

inline bool shader(const BridgeContext& ctx, const umeshu_d3d8_create_shader_params_t& p,
                   bool vertex, const DWORD*& decl, const DWORD*& func) {
    decl = func = nullptr;
    if (p.hdr.struct_size == sizeof(p)) {
        // Unsized legacy callers only operate on identity-mapped pointers.
        if (ctx.window_mode || ctx.check_guest64_shared) return false;
        return (!vertex || decodeGuestArrayConst(ctx, p.decl_ptr, 1, &decl)) &&
               ((vertex && !p.func_ptr) || decodeGuestArrayConst(ctx, p.func_ptr, 1, &func));
    }
    if (p.hdr.struct_size < sizeof(umeshu_d3d8_sized_shader_params_t)) return false;
    const auto& ext = reinterpret_cast<const umeshu_d3d8_sized_shader_params_t&>(p);
    auto stream = [&](uint64_t addr, uint32_t count, bool declaration, const DWORD*& out) {
        return count && count <= UMESHU_D3D8_TOKEN_LIMIT &&
               decodeGuestArrayConst(ctx, addr, count, &out) &&
               umeshu_d3d8_token_count(out, count, declaration) == count;
    };
    if (vertex && !stream(p.decl_ptr, ext.decl_dwords, true, decl)) return false;
    if (vertex && !p.func_ptr) return !ext.func_dwords;
    return stream(p.func_ptr, ext.func_dwords, false, func);
}

inline bool constants(const BridgeContext& ctx, const umeshu_d3d8_shader_const_params_t& p,
                      const void*& data) {
    uint64_t bytes;
    return p.constant_count <= UINT32_MAX - p.start_register &&
           checkedMulU64(p.constant_count, 16, &bytes) &&
           decodeGuestSpanConst(ctx, p.data_ptr, bytes, &data);
}

struct Draw {
    const uint8_t* vertices = nullptr;
    const uint8_t* indices = nullptr;
    uint64_t vertex_bytes = 0;
    uint64_t index_bytes = 0;

    bool decode(const BridgeContext& ctx, const umeshu_d3d8_draw_params_t& p, bool indexed) {
        uint64_t count = 0;
        if (!computeD3D9PrimitiveElementCount(p.primitive_type, p.primitive_count, &count)
            || count > UINT32_MAX || !p.vertex_stride) return false;
        if (indexed) {
            if (p.index_format != UMESHU_D3D8_FMT_INDEX16 && p.index_format != UMESHU_D3D8_FMT_INDEX32)
                return false;
            const uint64_t stride = p.index_format == UMESHU_D3D8_FMT_INDEX32 ? 4 : 2;
            if (!p.num_vertices || !checkedMulU64(count, stride, &index_bytes) ||
                !decodeGuestArrayConst(ctx, p.index_data_ptr, index_bytes, &indices) ||
                !checkedAddU64(p.min_vertex_index, p.num_vertices, &count) || count > UINT32_MAX)
                return false;
        }
        return checkedMulU64(count, p.vertex_stride, &vertex_bytes) &&
               decodeGuestArrayConst(ctx, p.vertex_data_ptr, vertex_bytes, &vertices);
    }
};

struct Rows {
    uint32_t bytes = 0, count = 0, pitch = 0;

    uint64_t span() const {
        if (!count || !bytes || pitch < bytes) return 0;
        // All factors are 32-bit and bytes <= pitch.
        return uint64_t(count - 1) * pitch + bytes;
    }

    void copy(void* dest, const void* src) const {
        for (uint32_t y = 0; y < count; ++y) {
            const size_t offset = size_t(y) * pitch;
            std::memmove(static_cast<uint8_t*>(dest) + offset, static_cast<const uint8_t*>(src) + offset, bytes);
        }
    }
};

inline bool bufferRows(const umeshu_d3d8_buf_lock_params_t& p, uint64_t size, Rows& rows) {
    if (p.offset_to_lock >= size || size > UINT32_MAX) return false;
    const uint32_t remaining = static_cast<uint32_t>(size) - p.offset_to_lock;
    if (p.size_to_lock > remaining) return false;
    const uint32_t length = p.size_to_lock ? p.size_to_lock : remaining;
    rows = {length, 1, length};
    return true;
}

inline bool rectRows(const umeshu_d3d8_lock_rect_params_t& p, uint32_t width, uint32_t height,
                     uint32_t format, Rows& rows, uint32_t& x_bytes, uint32_t& y_rows) {
    uint32_t left = 0, top = 0;
    if (p.has_rect) {
        const auto& r = p.rect;
        if (r.left < 0 || r.top < 0 || r.right <= r.left || r.bottom <= r.top ||
            uint32_t(r.right) > width || uint32_t(r.bottom) > height) return false;
        left = r.left;
        top = r.top;
        width = uint32_t(r.right) - left;
        height = uint32_t(r.bottom) - top;
    }
    uint32_t unit;
    switch (format) {
        case 28: case 41: case 50: case 52: unit = 1; break;
        case 23: case 24: case 25: case 26: case 27: case 29: case 30: case 40:
        case 51: case 60: case 61: case 70: case 73: case 80: unit = 2; break;
        case 20: unit = 3; break;
        case 21: case 22: case 31: case 32: case 33: case 34: case 35:
        case 62: case 63: case 64: case 67: case 71: case 75: case 77: case 79: unit = 4; break;
        case 0x31545844: case 0x32545844: case 0x33545844: case 0x34545844: case 0x35545844:
            // DXT1..5 store complete 4x4 blocks, including the smallest mip.
            if ((left | top) & 3u) return false;
            left /= 4;
            top /= 4;
            width = width / 4 + (width % 4 != 0);
            height = height / 4 + (height % 4 != 0);
            unit = format == 0x31545844 ? 8 : 16;
            break;
        default: return false; // Unknown storage geometry cannot be copied safely.
    }
    if (!width || !height || uint64_t(width) + left > INT32_MAX / unit) return false;
    x_bytes = left * unit;
    y_rows = top;
    rows = {width * unit, height, 0};
    return true;
}

// Lock state belongs to the generation-tagged object. Keep independent
// texture levels, and release outstanding native locks before the COM
// reference disappears, without touching any detached guest storage.
class Locks {
    using Unlock = int32_t (*)(void*, uint32_t);
    struct Active {
        void *native = nullptr, *bounce = nullptr;
        Rows rows{};
        uint64_t instance = 0, generation = 0;
        bool live = false, writable = false;
        Unlock unlock = nullptr;
    };
    void* object;
    std::mutex mutex;
    std::map<uint32_t, Active> active;

public:
    explicit Locks(void* obj) : object(obj) {}
    ~Locks() {
        for (auto& entry : active)
            if (entry.second.unlock) entry.second.unlock(object, entry.first);
    }

    template<class Params, class Counters, class Acquire>
    int32_t begin(const BridgeContext& ctx, uint32_t level, Params& p, Rows rows,
                  Counters& counters, Acquire acquire, Unlock unlock = nullptr) {
        p.direct_ptr = 0;
        // Reserve bookkeeping before entering COM. A failed allocation must
        // never strand a successful Lock or disturb another lock on this mip.
        std::lock_guard<std::mutex> guard(mutex);
        auto inserted = active.try_emplace(level);
        if (!inserted.second) return UMESHU_D3DERR_INVALIDCALL;
        auto it = inserted.first;
        auto& a = it->second;
        const int32_t hr = acquire(a.native, rows);
        if (hr < 0) {
            active.erase(it);
            return hr;
        }
        auto fail = [&](int32_t error) {
            active.erase(it);
            if (unlock) unlock(object, level);
            return error;
        };
        const auto bytes = rows.span();
        if (!a.native || !bytes || bytes > UINT32_MAX) return fail(UMESHU_D3DERR_INVALIDCALL);
        p.required_bytes = bytes;
        uint64_t address = 0;
        const bool direct = !p.force_bounce && encodeHostSpan32(ctx, a.native, bytes, &address);
        p.used_bounce = !direct;
        if (!direct) {
            if (!p.bounce_ptr || p.bounce_capacity < bytes) return fail(E_OUTOFMEMORY);
            if (!decodeGuestSpan(ctx, p.bounce_ptr, bytes, true, &a.bounce))
                return fail(UMESHU_D3DERR_INVALIDCALL);
            if (!(p.flags & UMESHU_D3D8_LOCK_DISCARD)) rows.copy(a.bounce, a.native);
        }
        a.rows = rows;
        a.instance = ctx.layout.instance_id;
        a.generation = ctx.layout.generation;
        a.live = ctx.has_live_owner;
        a.writable = !(p.flags & UMESHU_D3D8_LOCK_READONLY);
        a.unlock = unlock;
        p.direct_ptr = address;
        (direct ? counters.map_direct : counters.map_bounce).fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }

    int32_t end(const BridgeContext& ctx, uint32_t level) {
        std::lock_guard<std::mutex> guard(mutex);
        auto it = active.find(level);
        if (it == active.end()) return UMESHU_D3DERR_INVALIDCALL;
        const Active a = it->second;
        active.erase(it);
        const bool valid = checkLiveInstance(ctx, a.instance, a.generation, a.live);
        if (valid && a.bounce && a.writable) a.rows.copy(a.native, a.bounce);
        const int32_t hr = a.unlock ? a.unlock(object, level) : S_OK;
        return valid ? hr : UMESHU_D3DERR_INVALIDCALL;
    }
};

template<class Owner>
inline Locks& locks(Owner& owner) {
    auto state = std::atomic_load(&owner.d3d8_locks);
    if (!state) {
        auto initial = std::make_shared<Locks>(owner.ptr);
        if (std::atomic_compare_exchange_strong(&owner.d3d8_locks, &state, initial)) return *initial;
    }
    return *state;
}

template<class Surface, class Point>
inline bool copyArrays(const BridgeContext& ctx, const umeshu_d3d8_copy_rects_params_t& p,
                       const Surface*& rects, const Point*& points) {
    rects = nullptr;
    points = nullptr;
    if (!p.rect_count) return true;
    return decodeGuestArrayConst(ctx, p.src_rects_ptr, p.rect_count, &rects) &&
           (!p.dst_points_ptr || decodeGuestArrayConst(ctx, p.dst_points_ptr, p.rect_count, &points));
}

} // namespace umeshu::guest::d3d8
