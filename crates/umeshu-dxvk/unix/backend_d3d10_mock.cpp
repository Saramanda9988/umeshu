#include "backend_iface.hpp"
#include "umeshu_dxvk_d3d10_abi.h"
#include "umeshu_dxvk_d3d10_defs.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace umeshu::dxvk_native {

namespace {

uint32_t bytesPerPixel10(uint32_t format) {
    switch (format) {
        case UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM:
        case UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case UMESHU_DXGI_FORMAT_B8G8R8A8_UNORM:
        case UMESHU_DXGI_FORMAT_D24_UNORM_S8_UINT:
        case UMESHU_DXGI_FORMAT_R32_UINT:
            return 4u;
        case UMESHU_DXGI_FORMAT_R16_UINT:
            return 2u;
        case UMESHU_DXGI_FORMAT_R32G32_FLOAT:
            return 8u;
        case UMESHU_DXGI_FORMAT_R32G32B32_FLOAT:
            return 12u;
        case UMESHU_DXGI_FORMAT_R32G32B32A32_FLOAT:
            return 16u;
        default:
            return 4u;
    }
}

uint8_t floatToUnorm8(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    return static_cast<uint8_t>(std::lround(v * 255.0f));
}

bool isReadMap10(uint32_t map_type) {
    return map_type == UMESHU_D3D10_MAP_READ || map_type == UMESHU_D3D10_MAP_READ_WRITE;
}

bool isWriteMap10(uint32_t map_type) {
    return map_type == UMESHU_D3D10_MAP_WRITE ||
           map_type == UMESHU_D3D10_MAP_READ_WRITE ||
           map_type == UMESHU_D3D10_MAP_WRITE_DISCARD ||
           map_type == UMESHU_D3D10_MAP_WRITE_NO_OVERWRITE;
}

struct MockD3D10Buffer {
    umeshu_d3d10_buffer_desc_t desc{};
    std::vector<uint8_t> data;
};

struct MockD3D10TexData {
    umeshu_d3d11_texture2d_desc_t desc{};
    uint32_t row_pitch = 0;
    std::vector<uint8_t> pixels;
};

struct MockD3D10Texture2D {
    std::shared_ptr<MockD3D10TexData> tex;
};

struct MockD3D10Rtv {
    std::shared_ptr<MockD3D10TexData> tex;
    umeshu_d3d11_rtv_desc_t desc{};
};

struct MockD3D10Dsv {
    std::shared_ptr<MockD3D10TexData> tex;
    umeshu_d3d10_dsv_desc_t desc{};
};

struct MockD3D10Srv {
    std::shared_ptr<BackendObject> resource_obj;
    umeshu_d3d11_srv_desc_t desc{};
};

struct MockD3D10Shader {
    std::vector<uint8_t> bytecode;
};

struct MockD3D10InputLayout {
    std::vector<umeshu_d3d11_input_element_desc_t> elements;
};

struct MockD3D10State {
    uint32_t tag = 0;
};

struct MockD3D10Query {
    umeshu_d3d11_query_desc_t desc{};
    bool ended = false;
};

struct MockD3D10Device {
    uint32_t feature_level = UMESHU_D3D10_FEATURE_LEVEL_10_0;
    uint32_t flags = 0;
    std::shared_ptr<BackendObject> rtvs[8];
    uint32_t num_rtvs = 0;
    std::shared_ptr<BackendObject> dsv;
    std::shared_ptr<BackendObject> vb[16];
    uint32_t vb_stride[16]{};
    uint32_t vb_offset[16]{};
    std::shared_ptr<BackendObject> ib;
    uint32_t ib_format = 0;
    uint32_t ib_offset = 0;
    std::shared_ptr<BackendObject> input_layout;
    std::shared_ptr<BackendObject> vs;
    std::shared_ptr<BackendObject> ps;
    std::shared_ptr<BackendObject> gs;
    uint32_t topology = UMESHU_D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    umeshu_d3d10_viewport_t viewports[16]{};
    uint32_t num_viewports = 0;
};

struct ActiveMockMap10 {
    void*    host_ptr = nullptr;
    uint64_t bounce_ptr = 0;
    uint64_t byte_size = 0;
    uint32_t map_type = 0;
    bool     used_bounce = false;
};

struct MockD3D10Globals {
    std::mutex mutex;
    std::unordered_map<uint64_t, ActiveMockMap10> active_maps;
    /* Weak cache so SwapChain::GetBuffer shares pixel data while alive without leaking handles. */
    std::unordered_map<umeshu_dxvk_handle_t, std::weak_ptr<MockD3D10TexData>> sc_backbuffers;
};

MockD3D10Globals& mockD3D10Globals() {
    static MockD3D10Globals g;
    return g;
}

uint64_t mapKey10(umeshu_dxvk_handle_t resource, uint32_t subresource) {
    return resource ^ (static_cast<uint64_t>(subresource) * 0x9E3779B97F4A7C15ULL);
}

float edgeFunc10(float ax, float ay, float bx, float by, float cx, float cy) {
    return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
}

void rasterizeTriangleVerts(
    MockD3D10TexData* rt,
    const umeshu_d3d10_viewport_t& vp,
    const uint8_t* vb_data,
    size_t vb_size,
    uint32_t stride,
    uint32_t offset,
    uint32_t idx0,
    uint32_t idx1,
    uint32_t idx2)
{
    if (!rt || !vb_data || stride < 12) return;
    struct Vert {
        float x, y, z;
        float r, g, b, a;
    };
    const uint32_t indices[3] = { idx0, idx1, idx2 };
    Vert v[3];
    for (int i = 0; i < 3; i++) {
        const size_t base = static_cast<size_t>(offset) + static_cast<size_t>(indices[i]) * stride;
        if (base + 12 > vb_size) return;
        std::memcpy(&v[i].x, vb_data + base, 12);
        if (stride >= 32 && base + 32 <= vb_size) {
            std::memcpy(&v[i].r, vb_data + base + 16, 16);
        } else if (stride >= 28 && base + 28 <= vb_size) {
            std::memcpy(&v[i].r, vb_data + base + 12, 16);
        } else {
            v[i].r = 1.0f; v[i].g = 0.0f; v[i].b = 0.0f; v[i].a = 1.0f;
        }
    }

    const float vp_w = vp.width > 0 ? static_cast<float>(vp.width) : static_cast<float>(rt->desc.width);
    const float vp_h = vp.height > 0 ? static_cast<float>(vp.height) : static_cast<float>(rt->desc.height);
    const float vp_x = static_cast<float>(vp.top_left_x);
    const float vp_y = static_cast<float>(vp.top_left_y);

    float sx[3], sy[3];
    for (int i = 0; i < 3; i++) {
        sx[i] = vp_x + (v[i].x * 0.5f + 0.5f) * vp_w;
        sy[i] = vp_y + (0.5f - v[i].y * 0.5f) * vp_h;
    }

    float area = edgeFunc10(sx[0], sy[0], sx[1], sy[1], sx[2], sy[2]);
    if (std::fabs(area) < 1e-6f) return;
    const bool flip = area < 0.0f;
    if (flip) area = -area;

    const int min_x = std::max(0, static_cast<int>(std::floor(std::min({sx[0], sx[1], sx[2]}))));
    const int max_x = std::min(static_cast<int>(rt->desc.width) - 1,
                               static_cast<int>(std::ceil(std::max({sx[0], sx[1], sx[2]}))));
    const int min_y = std::max(0, static_cast<int>(std::floor(std::min({sy[0], sy[1], sy[2]}))));
    const int max_y = std::min(static_cast<int>(rt->desc.height) - 1,
                               static_cast<int>(std::ceil(std::max({sy[0], sy[1], sy[2]}))));

    const bool bgra = rt->desc.format == UMESHU_DXGI_FORMAT_B8G8R8A8_UNORM;
    for (int y = min_y; y <= max_y; y++) {
        for (int x = min_x; x <= max_x; x++) {
            const float px = static_cast<float>(x) + 0.5f;
            const float py = static_cast<float>(y) + 0.5f;
            float w0 = edgeFunc10(sx[1], sy[1], sx[2], sy[2], px, py);
            float w1 = edgeFunc10(sx[2], sy[2], sx[0], sy[0], px, py);
            float w2 = edgeFunc10(sx[0], sy[0], sx[1], sy[1], px, py);
            if (flip) {
                w0 = -w0; w1 = -w1; w2 = -w2;
            }
            if (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) {
                const float inv = 1.0f / area;
                const float l0 = w0 * inv;
                const float l1 = w1 * inv;
                const float l2 = w2 * inv;
                const uint8_t r = floatToUnorm8(l0 * v[0].r + l1 * v[1].r + l2 * v[2].r);
                const uint8_t g = floatToUnorm8(l0 * v[0].g + l1 * v[1].g + l2 * v[2].g);
                const uint8_t b = floatToUnorm8(l0 * v[0].b + l1 * v[1].b + l2 * v[2].b);
                const uint8_t a = floatToUnorm8(l0 * v[0].a + l1 * v[1].a + l2 * v[2].a);
                uint8_t* dst = rt->pixels.data() + static_cast<size_t>(y) * rt->row_pitch + static_cast<size_t>(x) * 4u;
                if (bgra) {
                    dst[0] = b; dst[1] = g; dst[2] = r; dst[3] = a;
                } else {
                    dst[0] = r; dst[1] = g; dst[2] = b; dst[3] = a;
                }
            }
        }
    }
}

uint32_t readIndex(const MockD3D10Buffer* ib, uint32_t format, uint32_t offset, uint32_t pos, bool* ok) {
    if (format == UMESHU_DXGI_FORMAT_R16_UINT) {
        const size_t byte_off = static_cast<size_t>(offset) + static_cast<size_t>(pos) * 2u;
        if (byte_off + 2 > ib->data.size()) { *ok = false; return 0; }
        uint16_t v = 0;
        std::memcpy(&v, ib->data.data() + byte_off, 2);
        *ok = true;
        return v;
    }
    const size_t byte_off = static_cast<size_t>(offset) + static_cast<size_t>(pos) * 4u;
    if (byte_off + 4 > ib->data.size()) { *ok = false; return 0; }
    uint32_t v = 0;
    std::memcpy(&v, ib->data.data() + byte_off, 4);
    *ok = true;
    return v;
}

int32_t handleMockMap10(
    umeshu_d3d10_map_params_t* p,
    void* host_ptr,
    uint64_t byte_size,
    uint32_t row_pitch,
    BackendCounters& counters)
{
    p->required_bytes = byte_size;
    p->row_pitch = row_pitch;

    const uintptr_t raw_va = reinterpret_cast<uintptr_t>(host_ptr);
    const bool fits_32bit = umeshu::guest::fitsGuestSpanIdentity32(static_cast<uint64_t>(raw_va), byte_size) && (p->force_bounce == 0);
    if (fits_32bit) {
        p->direct_ptr = static_cast<uint64_t>(raw_va);
        p->used_bounce = 0;
        auto& g = mockD3D10Globals();
        std::lock_guard<std::mutex> lock(g.mutex);
        g.active_maps[mapKey10(p->resource, p->subresource)] =
            ActiveMockMap10{host_ptr, 0, byte_size, p->map_type, false};
        counters.map_direct.fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }

    if (p->bounce_ptr == 0 || p->bounce_capacity < byte_size) {
        p->direct_ptr = 0;
        p->used_bounce = 1;
        return E_OUTOFMEMORY;
    }

    void* guest_dst = reinterpret_cast<void*>(static_cast<uintptr_t>(p->bounce_ptr));
    if (isReadMap10(p->map_type) && byte_size > 0 && host_ptr) {
        std::memcpy(guest_dst, host_ptr, static_cast<size_t>(byte_size));
    }
    p->direct_ptr = 0;
    p->used_bounce = 1;
    {
        auto& g = mockD3D10Globals();
        std::lock_guard<std::mutex> lock(g.mutex);
        g.active_maps[mapKey10(p->resource, p->subresource)] =
            ActiveMockMap10{host_ptr, p->bounce_ptr, byte_size, p->map_type, true};
    }
    counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

int32_t handleMockUnmap10(umeshu_d3d10_unmap_params_t* p) {
    auto& g = mockD3D10Globals();
    std::lock_guard<std::mutex> lock(g.mutex);
    auto it = g.active_maps.find(mapKey10(p->resource, p->subresource));
    if (it != g.active_maps.end()) {
        const ActiveMockMap10 am = it->second;
        if (am.used_bounce && isWriteMap10(am.map_type) && am.bounce_ptr != 0 && am.host_ptr && am.byte_size > 0) {
            const void* guest_src = reinterpret_cast<const void*>(static_cast<uintptr_t>(am.bounce_ptr));
            std::memcpy(am.host_ptr, guest_src, static_cast<size_t>(am.byte_size));
        }
        g.active_maps.erase(it);
    }
    return S_OK;
}

} // namespace

int32_t dispatchD3D10Mock(
    uint32_t opcode,
    void* raw_params,
    HandleTable& handles,
    BackendCounters& counters,
    const umeshu::guest::BridgeContext& bridge_ctx) {
    (void)bridge_ctx;
    switch (opcode) {
        case UMESHU_DXVK_OP_D3D10_CREATE_DEVICE: {
            auto* p = static_cast<umeshu_d3d10_create_device_params_t*>(raw_params);
            if (p->factory != UMESHU_DXVK_HANDLE_INVALID &&
                !handles.lookup(p->factory, UMESHU_DXVK_KIND_DXGI_FACTORY)) {
                return E_INVALIDARG;
            }
            if (p->adapter != UMESHU_DXVK_HANDLE_INVALID &&
                !handles.lookup(p->adapter, UMESHU_DXVK_KIND_DXGI_ADAPTER)) {
                return E_INVALIDARG;
            }
            auto* dev = new MockD3D10Device();
            dev->feature_level = p->feature_level ? p->feature_level : UMESHU_D3D10_FEATURE_LEVEL_10_0;
            dev->flags = p->flags;
            p->out_feature_level = dev->feature_level;
            p->out_device = handles.insert(
                UMESHU_DXVK_KIND_D3D10_DEVICE, dev,
                [](void* ptr) { delete static_cast<MockD3D10Device*>(ptr); });
            return p->out_device ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_SWAPCHAIN_GET_BUFFER: {
            auto* p = static_cast<umeshu_dxgi_swapchain_get_buffer_params_t*>(raw_params);
            uint32_t w = 0, h = 0, fmt = 0;
            if (p->buffer_index != 0 || !mockGetSwapChainInfo(handles, p->swapchain, &w, &h, &fmt)) {
                return E_INVALIDARG;
            }

            std::shared_ptr<MockD3D10TexData> tex_data;
            {
                auto& g = mockD3D10Globals();
                std::lock_guard<std::mutex> lock(g.mutex);
                auto it = g.sc_backbuffers.find(p->swapchain);
                if (it != g.sc_backbuffers.end()) {
                    tex_data = it->second.lock();
                    if (tex_data && (tex_data->desc.width != w || tex_data->desc.height != h || tex_data->desc.format != fmt)) {
                        tex_data.reset();
                    }
                }
                if (!tex_data) {
                    tex_data = std::make_shared<MockD3D10TexData>();
                    tex_data->desc.width = w;
                    tex_data->desc.height = h;
                    tex_data->desc.mip_levels = 1;
                    tex_data->desc.array_size = 1;
                    tex_data->desc.format = fmt;
                    tex_data->desc.sample_desc = {1, 0};
                    tex_data->desc.usage = UMESHU_D3D10_USAGE_DEFAULT;
                    tex_data->desc.bind_flags = UMESHU_D3D10_BIND_RENDER_TARGET;
                    tex_data->row_pitch = w * bytesPerPixel10(fmt);
                    tex_data->pixels.assign(static_cast<size_t>(tex_data->row_pitch) * h, 0u);
                    g.sc_backbuffers[p->swapchain] = tex_data;
                }
                /* Prune expired weak entries opportunistically. */
                for (auto iter = g.sc_backbuffers.begin(); iter != g.sc_backbuffers.end(); ) {
                    if (iter->second.expired()) iter = g.sc_backbuffers.erase(iter);
                    else ++iter;
                }
            }

            auto* wrapper = new MockD3D10Texture2D{std::move(tex_data)};
            p->out_texture2d = handles.insert(
                UMESHU_DXVK_KIND_D3D10_TEXTURE2D, wrapper,
                [](void* ptr) { delete static_cast<MockD3D10Texture2D*>(ptr); });
            return p->out_texture2d ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_GET_FEATURE_LEVEL: {
            auto* p = static_cast<umeshu_d3d10_device_query_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            p->output_value = static_cast<MockD3D10Device*>(d->ptr)->feature_level;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CHECK_FORMAT_SUPPORT: {
            auto* p = static_cast<umeshu_d3d10_device_query_u32_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE)) return E_INVALIDARG;
            p->output_value = 0x0000FFFFu;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_BUFFER: {
            auto* p = static_cast<umeshu_d3d10_create_buffer_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE) || p->desc.byte_width == 0) {
                return E_INVALIDARG;
            }
            auto* buf = new MockD3D10Buffer();
            buf->desc = p->desc;
            buf->data.assign(p->desc.byte_width, 0u);
            if (p->has_initial_data && p->initial_data.sys_mem_ptr != 0) {
                const void* src = reinterpret_cast<const void*>(static_cast<uintptr_t>(p->initial_data.sys_mem_ptr));
                std::memcpy(buf->data.data(), src, buf->data.size());
            }
            p->out_buffer = handles.insert(
                UMESHU_DXVK_KIND_D3D10_BUFFER, buf,
                [](void* ptr) { delete static_cast<MockD3D10Buffer*>(ptr); });
            return p->out_buffer ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_TEXTURE2D: {
            auto* p = static_cast<umeshu_d3d10_create_texture2d_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE) ||
                p->desc.width == 0 || p->desc.height == 0) {
                return E_INVALIDARG;
            }
            auto tex_data = std::make_shared<MockD3D10TexData>();
            tex_data->desc = p->desc;
            if (tex_data->desc.mip_levels == 0) tex_data->desc.mip_levels = 1;
            if (tex_data->desc.array_size == 0) tex_data->desc.array_size = 1;
            if (tex_data->desc.sample_desc.count == 0) tex_data->desc.sample_desc.count = 1;
            tex_data->row_pitch = tex_data->desc.width * bytesPerPixel10(tex_data->desc.format);
            tex_data->pixels.assign(static_cast<size_t>(tex_data->row_pitch) * tex_data->desc.height, 0u);
            if (p->initial_data_count > 0 && p->initial_data_ptr != 0) {
                const auto* init = reinterpret_cast<const umeshu_d3d11_subresource_data_t*>(
                    static_cast<uintptr_t>(p->initial_data_ptr));
                if (init[0].sys_mem_ptr != 0) {
                    const auto* src = reinterpret_cast<const uint8_t*>(
                        static_cast<uintptr_t>(init[0].sys_mem_ptr));
                    const uint32_t src_pitch = init[0].sys_mem_pitch ? init[0].sys_mem_pitch : tex_data->row_pitch;
                    const uint32_t copy_row = std::min(src_pitch, tex_data->row_pitch);
                    for (uint32_t y = 0; y < tex_data->desc.height; y++) {
                        std::memcpy(tex_data->pixels.data() + static_cast<size_t>(y) * tex_data->row_pitch,
                                    src + static_cast<size_t>(y) * src_pitch, copy_row);
                    }
                }
            }
            auto* wrapper = new MockD3D10Texture2D{std::move(tex_data)};
            p->out_texture = handles.insert(
                UMESHU_DXVK_KIND_D3D10_TEXTURE2D, wrapper,
                [](void* ptr) { delete static_cast<MockD3D10Texture2D*>(ptr); });
            return p->out_texture ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_RTV: {
            auto* p = static_cast<umeshu_d3d10_create_rtv_params_t*>(raw_params);
            auto res = handles.lookup(p->resource, UMESHU_DXVK_KIND_D3D10_TEXTURE2D);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE) || !res) {
                return E_INVALIDARG;
            }
            auto* rtv = new MockD3D10Rtv();
            rtv->tex = static_cast<MockD3D10Texture2D*>(res->ptr)->tex;
            if (p->has_desc) rtv->desc = p->desc;
            p->out_rtv = handles.insert(
                UMESHU_DXVK_KIND_D3D10_RTV, rtv,
                [](void* ptr) { delete static_cast<MockD3D10Rtv*>(ptr); });
            return p->out_rtv ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_DSV: {
            auto* p = static_cast<umeshu_d3d10_create_dsv_params_t*>(raw_params);
            auto res = handles.lookup(p->resource, UMESHU_DXVK_KIND_D3D10_TEXTURE2D);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE) || !res) {
                return E_INVALIDARG;
            }
            auto* dsv = new MockD3D10Dsv();
            dsv->tex = static_cast<MockD3D10Texture2D*>(res->ptr)->tex;
            if (p->has_desc) dsv->desc = p->desc;
            p->out_dsv = handles.insert(
                UMESHU_DXVK_KIND_D3D10_DSV, dsv,
                [](void* ptr) { delete static_cast<MockD3D10Dsv*>(ptr); });
            return p->out_dsv ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_SRV:
        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_SRV1: {
            auto* p = static_cast<umeshu_d3d10_create_srv_params_t*>(raw_params);
            auto res = handles.lookup(p->resource);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE) || !res) {
                return E_INVALIDARG;
            }
            auto* srv = new MockD3D10Srv();
            srv->resource_obj = std::move(res);
            if (p->has_desc) srv->desc = p->desc;
            p->out_srv = handles.insert(
                UMESHU_DXVK_KIND_D3D10_SRV, srv,
                [](void* ptr) { delete static_cast<MockD3D10Srv*>(ptr); });
            return p->out_srv ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_VS:
        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_PS:
        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_GS: {
            auto* p = static_cast<umeshu_d3d10_create_shader_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE) ||
                p->bytecode_ptr == 0 || p->bytecode_length < 4) {
                return E_INVALIDARG;
            }
            auto* sh = new MockD3D10Shader();
            const auto* bytes = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(p->bytecode_ptr));
            sh->bytecode.assign(bytes, bytes + p->bytecode_length);
            uint32_t kind = UMESHU_DXVK_KIND_D3D10_VERTEX_SHADER;
            if (opcode == UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_PS) kind = UMESHU_DXVK_KIND_D3D10_PIXEL_SHADER;
            else if (opcode == UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_GS) kind = UMESHU_DXVK_KIND_D3D10_GEOM_SHADER;
            p->out_shader = handles.insert(
                kind, sh, [](void* ptr) { delete static_cast<MockD3D10Shader*>(ptr); });
            return p->out_shader ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_INPUT_LAYOUT: {
            auto* p = static_cast<umeshu_d3d10_create_input_layout_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE) ||
                p->num_elements == 0 || p->elements_ptr == 0 ||
                p->bytecode_ptr == 0 || p->bytecode_length < 4) {
                return E_INVALIDARG;
            }
            auto* layout = new MockD3D10InputLayout();
            const auto* elems = reinterpret_cast<const umeshu_d3d11_input_element_desc_t*>(
                static_cast<uintptr_t>(p->elements_ptr));
            layout->elements.assign(elems, elems + p->num_elements);
            p->out_layout = handles.insert(
                UMESHU_DXVK_KIND_D3D10_INPUT_LAYOUT, layout,
                [](void* ptr) { delete static_cast<MockD3D10InputLayout*>(ptr); });
            return p->out_layout ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_RASTER_STATE: {
            auto* p = static_cast<umeshu_d3d10_create_raster_state_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE)) return E_INVALIDARG;
            p->out_state = handles.insert(
                UMESHU_DXVK_KIND_D3D10_RASTER_STATE, new MockD3D10State{1},
                [](void* ptr) { delete static_cast<MockD3D10State*>(ptr); });
            return p->out_state ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_BLEND_STATE: {
            auto* p = static_cast<umeshu_d3d10_create_blend_state_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE)) return E_INVALIDARG;
            p->out_state = handles.insert(
                UMESHU_DXVK_KIND_D3D10_BLEND_STATE, new MockD3D10State{2},
                [](void* ptr) { delete static_cast<MockD3D10State*>(ptr); });
            return p->out_state ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_BLEND_STATE1: {
            auto* p = static_cast<umeshu_d3d10_create_blend_state1_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE)) return E_INVALIDARG;
            p->out_state = handles.insert(
                UMESHU_DXVK_KIND_D3D10_BLEND_STATE, new MockD3D10State{21},
                [](void* ptr) { delete static_cast<MockD3D10State*>(ptr); });
            return p->out_state ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_DEPTH_STATE: {
            auto* p = static_cast<umeshu_d3d10_create_depth_state_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE)) return E_INVALIDARG;
            p->out_state = handles.insert(
                UMESHU_DXVK_KIND_D3D10_DEPTH_STATE, new MockD3D10State{3},
                [](void* ptr) { delete static_cast<MockD3D10State*>(ptr); });
            return p->out_state ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_SAMPLER_STATE: {
            auto* p = static_cast<umeshu_d3d10_create_sampler_state_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE)) return E_INVALIDARG;
            p->out_state = handles.insert(
                UMESHU_DXVK_KIND_D3D10_SAMPLER_STATE, new MockD3D10State{4},
                [](void* ptr) { delete static_cast<MockD3D10State*>(ptr); });
            return p->out_state ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_QUERY: {
            auto* p = static_cast<umeshu_d3d10_create_query_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE)) return E_INVALIDARG;
            auto* q = new MockD3D10Query();
            q->desc = p->desc;
            p->out_query = handles.insert(
                UMESHU_DXVK_KIND_D3D10_QUERY, q,
                [](void* ptr) { delete static_cast<MockD3D10Query*>(ptr); });
            return p->out_query ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D10_RESOURCE_GET_INFO: {
            auto* p = static_cast<umeshu_d3d10_resource_info_params_t*>(raw_params);
            auto obj = handles.lookup(p->resource);
            if (!obj) return E_INVALIDARG;
            p->resource_kind = obj->kind;
            if (obj->kind == UMESHU_DXVK_KIND_D3D10_BUFFER) {
                auto* b = static_cast<MockD3D10Buffer*>(obj->ptr);
                p->buffer_desc = b->desc;
                p->mapped_byte_size = static_cast<uint32_t>(b->data.size());
                return S_OK;
            }
            if (obj->kind == UMESHU_DXVK_KIND_D3D10_TEXTURE2D) {
                auto& t = static_cast<MockD3D10Texture2D*>(obj->ptr)->tex;
                p->texture2d_desc = t->desc;
                p->mapped_byte_size = static_cast<uint32_t>(t->pixels.size());
                return S_OK;
            }
            return E_INVALIDARG;
        }

        /* ---------- Device rendering & state commands ---------- */

        case UMESHU_DXVK_OP_D3D10_CLEAR_RTV: {
            auto* p = static_cast<umeshu_d3d10_clear_rtv_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            auto rtv_obj = handles.lookup(p->rtv, UMESHU_DXVK_KIND_D3D10_RTV);
            if (!d || !rtv_obj) return E_INVALIDARG;
            auto* rtv = static_cast<MockD3D10Rtv*>(rtv_obj->ptr);
            auto* tex = rtv->tex.get();
            const uint8_t r = floatToUnorm8(p->color[0]);
            const uint8_t g = floatToUnorm8(p->color[1]);
            const uint8_t b = floatToUnorm8(p->color[2]);
            const uint8_t a = floatToUnorm8(p->color[3]);
            const bool bgra = tex->desc.format == UMESHU_DXGI_FORMAT_B8G8R8A8_UNORM;
            for (uint32_t y = 0; y < tex->desc.height; y++) {
                uint8_t* row = tex->pixels.data() + static_cast<size_t>(y) * tex->row_pitch;
                for (uint32_t x = 0; x < tex->desc.width; x++) {
                    uint8_t* px = row + static_cast<size_t>(x) * 4u;
                    if (bgra) {
                        px[0] = b; px[1] = g; px[2] = r; px[3] = a;
                    } else {
                        px[0] = r; px[1] = g; px[2] = b; px[3] = a;
                    }
                }
            }
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_CLEAR_DSV: {
            auto* p = static_cast<umeshu_d3d10_clear_dsv_params_t*>(raw_params);
            if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE)) return E_INVALIDARG;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_IA_SET_INPUT_LAYOUT: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            static_cast<MockD3D10Device*>(d->ptr)->input_layout =
                p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D10_INPUT_LAYOUT) : nullptr;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_IA_SET_VERTEX_BUFFERS: {
            auto* p = static_cast<umeshu_d3d10_ia_set_vb_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<MockD3D10Device*>(d->ptr);
            const uint32_t n = std::min(p->num_buffers, 16u);
            for (uint32_t i = 0; i < n && (p->start_slot + i) < 16u; i++) {
                const uint32_t slot = p->start_slot + i;
                dev->vb[slot] = p->buffers[i]
                    ? handles.lookup(p->buffers[i], UMESHU_DXVK_KIND_D3D10_BUFFER)
                    : nullptr;
                dev->vb_stride[slot] = p->strides[i];
                dev->vb_offset[slot] = p->offsets[i];
            }
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_IA_SET_INDEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d10_ia_set_ib_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<MockD3D10Device*>(d->ptr);
            dev->ib = p->buffer ? handles.lookup(p->buffer, UMESHU_DXVK_KIND_D3D10_BUFFER) : nullptr;
            dev->ib_format = p->format;
            dev->ib_offset = p->offset;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_IA_SET_TOPOLOGY: {
            auto* p = static_cast<umeshu_d3d10_set_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            static_cast<MockD3D10Device*>(d->ptr)->topology = p->value;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_VS_SET_SHADER: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            static_cast<MockD3D10Device*>(d->ptr)->vs =
                p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D10_VERTEX_SHADER) : nullptr;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_PS_SET_SHADER: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            static_cast<MockD3D10Device*>(d->ptr)->ps =
                p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D10_PIXEL_SHADER) : nullptr;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_GS_SET_SHADER: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            static_cast<MockD3D10Device*>(d->ptr)->gs =
                p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D10_GEOM_SHADER) : nullptr;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_VS_SET_CBUFFERS:
        case UMESHU_DXVK_OP_D3D10_PS_SET_CBUFFERS:
        case UMESHU_DXVK_OP_D3D10_GS_SET_CBUFFERS:
        case UMESHU_DXVK_OP_D3D10_PS_SET_SRVS:
        case UMESHU_DXVK_OP_D3D10_PS_SET_SAMPLERS:
        case UMESHU_DXVK_OP_D3D10_RS_SET_STATE:
        case UMESHU_DXVK_OP_D3D10_RS_SET_SCISSOR_RECTS:
        case UMESHU_DXVK_OP_D3D10_OM_SET_BLEND_STATE:
        case UMESHU_DXVK_OP_D3D10_OM_SET_DEPTH_STATE:
        case UMESHU_DXVK_OP_D3D10_FLUSH:
        case UMESHU_DXVK_OP_D3D10_GENERATE_MIPS:
        case UMESHU_DXVK_OP_D3D10_RESOLVE_SUBRESOURCE:
            return S_OK;

        case UMESHU_DXVK_OP_D3D10_RS_SET_VIEWPORTS: {
            auto* p = static_cast<umeshu_d3d10_rs_set_viewports_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<MockD3D10Device*>(d->ptr);
            dev->num_viewports = std::min(p->num_viewports, 16u);
            for (uint32_t i = 0; i < dev->num_viewports; i++) {
                dev->viewports[i] = p->viewports[i];
            }
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_OM_SET_RENDER_TARGETS: {
            auto* p = static_cast<umeshu_d3d10_om_set_rtvs_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<MockD3D10Device*>(d->ptr);
            dev->num_rtvs = std::min(p->num_views, 8u);
            for (uint32_t i = 0; i < 8u; i++) {
                dev->rtvs[i] = (i < dev->num_rtvs && p->rtvs[i])
                    ? handles.lookup(p->rtvs[i], UMESHU_DXVK_KIND_D3D10_RTV)
                    : nullptr;
            }
            dev->dsv = p->dsv ? handles.lookup(p->dsv, UMESHU_DXVK_KIND_D3D10_DSV) : nullptr;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_DRAW: {
            auto* p = static_cast<umeshu_d3d10_draw_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<MockD3D10Device*>(d->ptr);
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            if (dev->num_rtvs > 0 && dev->rtvs[0] && dev->vb[0] &&
                dev->topology == UMESHU_D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
                auto* rtv = static_cast<MockD3D10Rtv*>(dev->rtvs[0]->ptr);
                auto* tex = rtv->tex.get();
                auto* vb = static_cast<MockD3D10Buffer*>(dev->vb[0]->ptr);
                umeshu_d3d10_viewport_t vp = dev->num_viewports > 0
                    ? dev->viewports[0]
                    : umeshu_d3d10_viewport_t{0, 0, tex->desc.width, tex->desc.height, 0.0f, 1.0f};
                for (uint32_t i = 0; i + 2 < p->count; i += 3) {
                    const uint32_t base = p->start_location + i;
                    rasterizeTriangleVerts(tex, vp, vb->data.data(), vb->data.size(),
                                           dev->vb_stride[0], dev->vb_offset[0], base, base + 1, base + 2);
                }
            }
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_DRAW_INDEXED: {
            auto* p = static_cast<umeshu_d3d10_draw_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<MockD3D10Device*>(d->ptr);
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            if (dev->num_rtvs > 0 && dev->rtvs[0] && dev->vb[0] && dev->ib &&
                dev->topology == UMESHU_D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
                auto* rtv = static_cast<MockD3D10Rtv*>(dev->rtvs[0]->ptr);
                auto* tex = rtv->tex.get();
                auto* vb = static_cast<MockD3D10Buffer*>(dev->vb[0]->ptr);
                auto* ib = static_cast<MockD3D10Buffer*>(dev->ib->ptr);
                umeshu_d3d10_viewport_t vp = dev->num_viewports > 0
                    ? dev->viewports[0]
                    : umeshu_d3d10_viewport_t{0, 0, tex->desc.width, tex->desc.height, 0.0f, 1.0f};
                for (uint32_t i = 0; i + 2 < p->count; i += 3) {
                    bool ok0 = false, ok1 = false, ok2 = false;
                    const int64_t i0 = static_cast<int64_t>(readIndex(ib, dev->ib_format, dev->ib_offset, p->start_location + i, &ok0)) + p->base_vertex_location;
                    const int64_t i1 = static_cast<int64_t>(readIndex(ib, dev->ib_format, dev->ib_offset, p->start_location + i + 1, &ok1)) + p->base_vertex_location;
                    const int64_t i2 = static_cast<int64_t>(readIndex(ib, dev->ib_format, dev->ib_offset, p->start_location + i + 2, &ok2)) + p->base_vertex_location;
                    if (ok0 && ok1 && ok2 && i0 >= 0 && i1 >= 0 && i2 >= 0) {
                        rasterizeTriangleVerts(tex, vp, vb->data.data(), vb->data.size(),
                                               dev->vb_stride[0], dev->vb_offset[0],
                                               static_cast<uint32_t>(i0), static_cast<uint32_t>(i1), static_cast<uint32_t>(i2));
                    }
                }
            }
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_DRAW_INSTANCED:
        case UMESHU_DXVK_OP_D3D10_DRAW_INDEXED_INSTANCED: {
            auto* p = static_cast<umeshu_d3d10_draw_instanced_params_t*>(raw_params);
            if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE)) return E_INVALIDARG;
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_UPDATE_SUBRESOURCE: {
            auto* p = static_cast<umeshu_d3d10_update_subresource_params_t*>(raw_params);
            auto r = handles.lookup(p->dst_resource);
            if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE) || !r || p->src_data_ptr == 0) {
                return E_INVALIDARG;
            }
            const auto* src = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(p->src_data_ptr));
            if (r->kind == UMESHU_DXVK_KIND_D3D10_BUFFER) {
                auto* b = static_cast<MockD3D10Buffer*>(r->ptr);
                std::memcpy(b->data.data(), src, b->data.size());
                return S_OK;
            }
            if (r->kind == UMESHU_DXVK_KIND_D3D10_TEXTURE2D) {
                auto* t = static_cast<MockD3D10Texture2D*>(r->ptr)->tex.get();
                const uint32_t sp = p->src_row_pitch ? p->src_row_pitch : t->row_pitch;
                const uint32_t cp = std::min(sp, t->row_pitch);
                for (uint32_t y = 0; y < t->desc.height; y++) {
                    std::memcpy(t->pixels.data() + static_cast<size_t>(y) * t->row_pitch,
                                src + static_cast<size_t>(y) * sp, cp);
                }
                return S_OK;
            }
            return E_INVALIDARG;
        }

        case UMESHU_DXVK_OP_D3D10_COPY_RESOURCE: {
            auto* p = static_cast<umeshu_d3d10_copy_resource_params_t*>(raw_params);
            auto dst = handles.lookup(p->dst_resource);
            auto src = handles.lookup(p->src_resource);
            if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE) || !dst || !src || dst->kind != src->kind) {
                return E_INVALIDARG;
            }
            if (dst->kind == UMESHU_DXVK_KIND_D3D10_TEXTURE2D) {
                auto* dt = static_cast<MockD3D10Texture2D*>(dst->ptr)->tex.get();
                auto* st = static_cast<MockD3D10Texture2D*>(src->ptr)->tex.get();
                const uint32_t h = std::min(dt->desc.height, st->desc.height);
                const uint32_t row = std::min(dt->row_pitch, st->row_pitch);
                for (uint32_t y = 0; y < h; y++) {
                    std::memcpy(dt->pixels.data() + static_cast<size_t>(y) * dt->row_pitch,
                                st->pixels.data() + static_cast<size_t>(y) * st->row_pitch, row);
                }
                return S_OK;
            }
            if (dst->kind == UMESHU_DXVK_KIND_D3D10_BUFFER) {
                auto* db = static_cast<MockD3D10Buffer*>(dst->ptr);
                auto* sb = static_cast<MockD3D10Buffer*>(src->ptr);
                const size_t n = std::min(db->data.size(), sb->data.size());
                std::memcpy(db->data.data(), sb->data.data(), n);
                return S_OK;
            }
            return E_INVALIDARG;
        }

        case UMESHU_DXVK_OP_D3D10_COPY_SUBRESOURCE_REGION: {
            auto* p = static_cast<umeshu_d3d10_copy_region_params_t*>(raw_params);
            auto dst = handles.lookup(p->dst_resource);
            auto src = handles.lookup(p->src_resource);
            if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE) || !dst || !src || dst->kind != src->kind) {
                return E_INVALIDARG;
            }
            if (dst->kind == UMESHU_DXVK_KIND_D3D10_TEXTURE2D) {
                auto* dt = static_cast<MockD3D10Texture2D*>(dst->ptr)->tex.get();
                auto* st = static_cast<MockD3D10Texture2D*>(src->ptr)->tex.get();
                const uint32_t sx = p->has_src_box ? p->src_box.left : 0u;
                const uint32_t sy = p->has_src_box ? p->src_box.top : 0u;
                const uint32_t sw = p->has_src_box ? (p->src_box.right - p->src_box.left) : st->desc.width;
                const uint32_t sh = p->has_src_box ? (p->src_box.bottom - p->src_box.top) : st->desc.height;
                const uint32_t bpp = bytesPerPixel10(dt->desc.format);
                for (uint32_t y = 0; y < sh && (p->dst_y + y) < dt->desc.height && (sy + y) < st->desc.height; y++) {
                    const uint32_t max_w = std::min({sw, dt->desc.width - p->dst_x, st->desc.width - sx});
                    std::memcpy(
                        dt->pixels.data() + static_cast<size_t>(p->dst_y + y) * dt->row_pitch + static_cast<size_t>(p->dst_x) * bpp,
                        st->pixels.data() + static_cast<size_t>(sy + y) * st->row_pitch + static_cast<size_t>(sx) * bpp,
                        static_cast<size_t>(max_w) * bpp);
                }
            }
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_CLEAR_STATE: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<MockD3D10Device*>(d->ptr);
            for (auto& r : dev->rtvs) r.reset();
            dev->num_rtvs = 0;
            dev->dsv.reset();
            for (auto& b : dev->vb) b.reset();
            dev->ib.reset();
            dev->input_layout.reset();
            dev->vs.reset();
            dev->ps.reset();
            dev->gs.reset();
            dev->num_viewports = 0;
            return S_OK;
        }

        /* ---------- Resource Map / Unmap ---------- */

        case UMESHU_DXVK_OP_D3D10_BUFFER_MAP: {
            auto* p = static_cast<umeshu_d3d10_map_params_t*>(raw_params);
            auto r = handles.lookup(p->resource, UMESHU_DXVK_KIND_D3D10_BUFFER);
            if (!r) return E_INVALIDARG;
            auto* b = static_cast<MockD3D10Buffer*>(r->ptr);
            p->subresource = 0;
            return handleMockMap10(p, b->data.data(), b->data.size(), static_cast<uint32_t>(b->data.size()), counters);
        }

        case UMESHU_DXVK_OP_D3D10_BUFFER_UNMAP: {
            auto* p = static_cast<umeshu_d3d10_unmap_params_t*>(raw_params);
            if (!handles.lookup(p->resource, UMESHU_DXVK_KIND_D3D10_BUFFER)) return E_INVALIDARG;
            p->subresource = 0;
            return handleMockUnmap10(p);
        }

        case UMESHU_DXVK_OP_D3D10_TEX2D_MAP: {
            auto* p = static_cast<umeshu_d3d10_map_params_t*>(raw_params);
            auto r = handles.lookup(p->resource, UMESHU_DXVK_KIND_D3D10_TEXTURE2D);
            if (!r) return E_INVALIDARG;
            auto* t = static_cast<MockD3D10Texture2D*>(r->ptr)->tex.get();
            return handleMockMap10(p, t->pixels.data(), t->pixels.size(), t->row_pitch, counters);
        }

        case UMESHU_DXVK_OP_D3D10_TEX2D_UNMAP: {
            auto* p = static_cast<umeshu_d3d10_unmap_params_t*>(raw_params);
            if (!handles.lookup(p->resource, UMESHU_DXVK_KIND_D3D10_TEXTURE2D)) return E_INVALIDARG;
            return handleMockUnmap10(p);
        }

        /* ---------- Query / Asynchronous ---------- */

        case UMESHU_DXVK_OP_D3D10_QUERY_BEGIN: {
            auto* p = static_cast<umeshu_d3d10_query_op_params_t*>(raw_params);
            auto q = handles.lookup(p->query, UMESHU_DXVK_KIND_D3D10_QUERY);
            if (!q) return E_INVALIDARG;
            static_cast<MockD3D10Query*>(q->ptr)->ended = false;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_QUERY_END: {
            auto* p = static_cast<umeshu_d3d10_query_op_params_t*>(raw_params);
            auto q = handles.lookup(p->query, UMESHU_DXVK_KIND_D3D10_QUERY);
            if (!q) return E_INVALIDARG;
            static_cast<MockD3D10Query*>(q->ptr)->ended = true;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_QUERY_GET_DATA: {
            auto* p = static_cast<umeshu_d3d10_query_get_data_params_t*>(raw_params);
            auto q = handles.lookup(p->query, UMESHU_DXVK_KIND_D3D10_QUERY);
            if (!q) return E_INVALIDARG;
            auto* mq = static_cast<MockD3D10Query*>(q->ptr);
            if (!mq->ended) return S_FALSE;
            if (p->data_ptr != 0 && p->data_size >= sizeof(uint32_t)) {
                uint32_t signaled = 1u;
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(p->data_ptr)), &signaled, sizeof(signaled));
            }
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D10_QUERY_GET_DATA_SIZE: {
            auto* p = static_cast<umeshu_d3d10_query_op_params_t*>(raw_params);
            if (!handles.lookup(p->query, UMESHU_DXVK_KIND_D3D10_QUERY)) return E_INVALIDARG;
            p->out_value = sizeof(BOOL);
            return S_OK;
        }

        default:
            return E_NOTIMPL;
    }
}

} // namespace umeshu::dxvk_native
