#pragma once

// Include after the DXVK or DXMT D3D10 wire and COM definitions.
#include "umeshu_guest_bridge.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace umeshu::guest::d3d10 {

inline bool initialData(const BridgeContext& ctx, const umeshu_d3d10_create_texture2d_params_t& p,
                        std::vector<UMESHU_D3D10_SUBRESOURCE_DATA>& out) {
    if (!p.initial_data_count && !p.initial_data_ptr) return true;
    const auto& d = p.desc;
    const auto levels = computeFullMipLevels(d.width, d.height, 1);
    const auto mips = d.mip_levels ? d.mip_levels : levels;
    if (!d.width || !d.height || !d.array_size || mips > levels ||
        p.initial_data_count > 65536 || uint64_t(mips) * d.array_size != p.initial_data_count)
        return false;
    const umeshu_d3d11_subresource_data_t* src = nullptr;
    if (!decodeGuestArrayConst(ctx, p.initial_data_ptr, p.initial_data_count, &src)) return false;
    out.resize(p.initial_data_count);
    for (uint32_t i = 0; i < p.initial_data_count; ++i) {
        const uint32_t mip = i % mips;
        const auto data = src[i];
        uint64_t bytes = 0;
        if (!computeDxgiSubresourceUploadSpan(d.format, std::max(1u, d.width >> mip),
                std::max(1u, d.height >> mip), 1, data.sys_mem_pitch, data.sys_mem_slice_pitch, &bytes) ||
            !decodeGuestSpanConst(ctx, data.sys_mem_ptr, bytes, &out[i].pSysMem)) return false;
        out[i].SysMemPitch = data.sys_mem_pitch;
        out[i].SysMemSlicePitch = data.sys_mem_slice_pitch;
    }
    return true;
}

inline bool inputLayout(const BridgeContext& ctx, const umeshu_d3d10_create_input_layout_params_t& p,
                        const umeshu_d3d11_input_element_desc_t** elements, const void** code) {
    if (p.num_elements > 32 || !decodeGuestArrayConst(ctx, p.elements_ptr, p.num_elements, elements) ||
        !decodeGuestSpanConst(ctx, p.bytecode_ptr, p.bytecode_length, code)) return false;
    for (uint32_t i = 0; i < p.num_elements; ++i) {
        const auto& name = (*elements)[i].semantic_name;
        if (!hasNulTerminator(name, sizeof(name))) return false;
    }
    return true;
}

inline bool bufferUpload(const BridgeContext& ctx, const umeshu_d3d10_update_subresource_params_t& p,
                         uint32_t width, const void** src, uint32_t& start, uint32_t& bytes) {
    start = p.has_dst_box ? p.dst_box.left : 0;
    const auto end = p.has_dst_box ? p.dst_box.right : width;
    if (p.dst_subresource || start >= end || end > width) return false;
    bytes = end - start;
    return decodeGuestSpanConst(ctx, p.src_data_ptr, bytes, src);
}

inline bool mipSize(uint32_t& w, uint32_t& h, uint32_t levels, uint32_t layers, uint32_t sub) {
    const uint32_t full = computeFullMipLevels(w, h, 1);
    if (!levels) levels = full;
    if (!w || !h || levels > full || sub >= uint64_t(levels) * layers) return false;
    w = std::max(1u, w >> (sub % levels));
    h = std::max(1u, h >> (sub % levels));
    return true;
}

inline bool textureUpload(const BridgeContext& ctx, const umeshu_d3d10_update_subresource_params_t& p,
                          uint32_t format, uint32_t& w, uint32_t& h, const void** src) {
    if (p.has_dst_box) {
        const auto& b = p.dst_box;
        if (b.left >= b.right || b.right > w || b.top >= b.bottom || b.bottom > h ||
            b.front || b.back != 1) return false;
        w = b.right - b.left;
        h = b.bottom - b.top;
    }
    uint64_t bytes = 0;
    return computeDxgiSubresourceUploadSpan(format, w, h, 1, p.src_row_pitch, p.src_depth_pitch, &bytes) &&
           decodeGuestSpanConst(ctx, p.src_data_ptr, bytes, src);
}

inline bool queryOutput(const BridgeContext& ctx, const umeshu_d3d10_query_get_data_params_t& p, void** dst) {
    *dst = nullptr;
    if (!p.data_size) return true; // poll only
    return decodeGuestSpan(ctx, p.data_ptr, p.data_size, true, dst);
}

// A resource owns its outstanding mappings. A second session can reuse the
// same numeric handle without inheriting a pointer from another handle table.
class Maps {
    struct Mapping {
        void* data = nullptr;
        uint64_t bounce = 0;
        size_t bytes = 0;
        uint64_t instance = 0, generation = 0;
        bool owned = false;
        bool write = false;
        void* resource = nullptr;
        uint32_t sub = 0;
        void (*unmap)(void*, uint32_t) = nullptr;
        ~Mapping() { if (unmap) unmap(resource, sub); }
    };

    std::mutex mutex;
    std::unordered_map<uint32_t, Mapping> active;
public:
    template<typename Object, typename Counters, typename Acquire>
    static int32_t map(Object& obj, const BridgeContext& ctx, umeshu_d3d10_map_params_t& p,
                       Counters& counters, Acquire acquire, void (*unmap)(void*, uint32_t) = nullptr) {
        p.used_bounce = 0;
        p.direct_ptr = p.required_bytes = 0;
        if (p.map_type < UMESHU_D3D10_MAP_READ || p.map_type > UMESHU_D3D10_MAP_WRITE_NO_OVERWRITE)
            return E_INVALIDARG;
        auto maps = std::atomic_load(&obj.d3d10_maps);
        if (!maps) {
            auto fresh = std::make_shared<Maps>();
            if (std::atomic_compare_exchange_strong(&obj.d3d10_maps, &maps, fresh)) maps = fresh;
        }
        std::lock_guard<std::mutex> guard(maps->mutex);
        // Reserve the record before calling the driver. Erasing it on any
        // later failure also releases the native mapping exactly once.
        const auto reserved = maps->active.try_emplace(p.subresource);
        auto it = reserved.first;
        if (!reserved.second) return E_INVALIDARG;
        auto& m = it->second;
        auto fail = [&](int32_t hr) {
            maps->active.erase(it);
            return hr;
        };
        const auto hr = acquire(m.data, p.row_pitch, p.required_bytes);
        if (FAILED(hr)) return fail(hr);
        m.unmap = unmap;
        m.resource = obj.ptr;
        m.sub = p.subresource;
        m.instance = ctx.layout.instance_id;
        m.generation = ctx.layout.generation;
        m.owned = ctx.has_live_owner;
        m.write = p.map_type != UMESHU_D3D10_MAP_READ;
        if (!m.data || !p.required_bytes || p.required_bytes > SIZE_MAX ||
            (ctx.translate_guest32 && p.required_bytes > UINT32_MAX)) return fail(E_INVALIDARG);
        m.bytes = static_cast<size_t>(p.required_bytes);
        if (!p.force_bounce && encodeHostSpan32(ctx, m.data, m.bytes, &p.direct_ptr)) {
            counters.map_direct.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }
        p.used_bounce = 1;
        if (!p.bounce_ptr || p.bounce_capacity < m.bytes) return fail(E_OUTOFMEMORY);
        void* dst = nullptr;
        if (!decodeGuestSpan(ctx, p.bounce_ptr, m.bytes, true, &dst)) return fail(E_INVALIDARG);
        m.bounce = p.bounce_ptr;
        // Preserve untouched ranges for WRITE_NO_OVERWRITE and ordinary WRITE.
        if (p.map_type != UMESHU_D3D10_MAP_WRITE_DISCARD) std::memmove(dst, m.data, m.bytes);
        counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }

    template<typename Object>
    static int32_t unmap(Object& obj, const BridgeContext& ctx, uint32_t sub) {
        auto maps = std::atomic_load(&obj.d3d10_maps);
        if (!maps) return E_INVALIDARG;
        std::lock_guard<std::mutex> guard(maps->mutex);
        auto it = maps->active.find(sub);
        if (it == maps->active.end()) return E_INVALIDARG;
        const auto& m = it->second;
        bool valid = checkLiveInstance(ctx, m.instance, m.generation, m.owned);
        if (valid && m.write && m.bounce) {
            const void* src = nullptr;
            valid = decodeGuestSpanConst(ctx, m.bounce, m.bytes, &src);
            if (valid) std::memmove(m.data, src, m.bytes);
        }
        maps->active.erase(it);
        return valid ? S_OK : E_INVALIDARG;
    }
};

} // namespace umeshu::guest::d3d10
