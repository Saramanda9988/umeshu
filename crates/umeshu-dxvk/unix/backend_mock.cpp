#include "backend_iface.hpp"
#include "present.hpp"
#include "umeshu_dxvk_d3d11_defs.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace umeshu::dxvk_native {

namespace {

uint32_t bytesPerPixel(uint32_t format) {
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

struct MockFactory {
    uint32_t flags = 0;
    uint64_t assoc_hwnd = 0;
    uint32_t assoc_flags = 0;
};

struct MockAdapter {
    uint32_t index = 0;
};

struct MockOutput {
    uint32_t index = 0;
};

struct MockBuffer {
    umeshu_d3d11_buffer_desc_t desc{};
    std::vector<uint8_t> data;
};

struct MockTexture2D {
    bool dc_outstanding = false;
    umeshu_d3d11_texture2d_desc_t desc{};
    uint32_t row_pitch = 0;
    std::vector<uint8_t> pixels;
};

struct MockTexture1D {
    umeshu_d3d11_texture1d_desc_t desc{};
    std::vector<uint8_t> data;
};

struct MockTexture3D {
    umeshu_d3d11_texture3d_desc_t desc{};
    std::vector<uint8_t> data;
};

struct MockUav {
    umeshu_dxvk_handle_t resource_handle = UMESHU_DXVK_HANDLE_INVALID;
    std::shared_ptr<BackendObject> resource_obj;
    umeshu_d3d11_uav_desc_t desc{};
};

struct MockRtv {
    umeshu_dxvk_handle_t resource_handle = UMESHU_DXVK_HANDLE_INVALID;
    std::shared_ptr<BackendObject> resource_obj;
    umeshu_d3d11_rtv_desc_t desc{};
};

struct MockDsv {
    umeshu_dxvk_handle_t resource_handle = UMESHU_DXVK_HANDLE_INVALID;
    std::shared_ptr<BackendObject> resource_obj;
    umeshu_d3d11_dsv_desc_t desc{};
};

struct MockSrv {
    umeshu_dxvk_handle_t resource_handle = UMESHU_DXVK_HANDLE_INVALID;
    std::shared_ptr<BackendObject> resource_obj;
    umeshu_d3d11_srv_desc_t desc{};
};

struct MockShader {
    std::vector<uint8_t> bytecode;
};

struct MockInputLayout {
    std::vector<umeshu_d3d11_input_element_desc_t> elements;
};

struct MockState {
    uint32_t tag = 0;
};

struct MockQuery {
    umeshu_d3d11_query_desc_t desc{};
    bool ended = false;
};

struct MockSwapChain {
    umeshu_dxgi_swapchain_present_params_t last_present{};
    umeshu_dxgi_swapchain_desc_t desc{};
    uint32_t fullscreen = 0;
    uint32_t present_count = 0;
    std::shared_ptr<BackendObject> backbuffer_obj;
    umeshu_dxvk_handle_t backbuffer_handle = UMESHU_DXVK_HANDLE_INVALID;
};

struct ActiveMap {
    std::shared_ptr<BackendObject> owner_ref;
    void*    host_ptr = nullptr;
    void*    bounce_host = nullptr;
    uint64_t bounce_ptr = 0;
    uint64_t byte_size = 0;
    uint64_t instance_id = 0;
    uint64_t generation = 0;
    uint32_t map_type = 0;
    bool     used_bounce = false;
    bool     has_live_owner = false;
};

struct MockContext;

struct MockDevice {
    uint32_t feature_level = UMESHU_D3D_FEATURE_LEVEL_11_0;
    uint32_t flags = 0;
    umeshu_dxvk_handle_t imm_context_handle = UMESHU_DXVK_HANDLE_INVALID;
};

struct MockCommandList {
    uint32_t draw_calls = 0;
};

struct MockPipelineState {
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
    uint32_t topology = UMESHU_D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    umeshu_d3d11_viewport_t viewports[16]{};
    uint32_t num_viewports = 0;
};

struct MockContext : MockPipelineState {
    std::shared_ptr<BackendObject> active_state;
    bool is_deferred = false;
    uint32_t context_flags = 0;
    uint32_t deferred_draws = 0;
    std::mutex map_mutex;
    std::unordered_map<uint64_t, ActiveMap> active_maps;
};

uint64_t mapKey(umeshu_dxvk_handle_t resource, uint32_t subresource) {
    return resource ^ (static_cast<uint64_t>(subresource) * 0x9E3779B97F4A7C15ULL);
}

bool isReadMap(uint32_t map_type) {
    return map_type == UMESHU_D3D11_MAP_READ || map_type == UMESHU_D3D11_MAP_READ_WRITE;
}

bool isWriteMap(uint32_t map_type) {
    return map_type == UMESHU_D3D11_MAP_WRITE ||
           map_type == UMESHU_D3D11_MAP_READ_WRITE ||
           map_type == UMESHU_D3D11_MAP_WRITE_DISCARD ||
           map_type == UMESHU_D3D11_MAP_WRITE_NO_OVERWRITE;
}

float edgeFunc(float ax, float ay, float bx, float by, float cx, float cy) {
    return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
}

// Rasterizes a triangle from vertex buffer float attributes:
// position (float x, y, z) at offset 0 and optional color (float r, g, b, a)
// at offset 12 (stride >= 28) or solid red fallback when no color attribute.
void rasterizeTriangle(
    MockTexture2D* rt,
    const umeshu_d3d11_viewport_t& vp,
    const uint8_t* vb_data,
    size_t vb_size,
    uint32_t stride,
    uint32_t offset,
    uint32_t first_vertex)
{
    if (!rt || !vb_data || stride < 12) {
        return;
    }
    struct Vert {
        float x, y, z;
        float r, g, b, a;
    };
    Vert v[3];
    for (uint32_t i = 0; i < 3; i++) {
        const size_t base = static_cast<size_t>(offset) + static_cast<size_t>(first_vertex + i) * stride;
        if (base + 12 > vb_size) {
            return;
        }
        std::memcpy(&v[i].x, vb_data + base, 12);
        if (stride >= 32 && base + 32 <= vb_size) {
            std::memcpy(&v[i].r, vb_data + base + 16, 16);
        } else if (stride >= 28 && base + 28 <= vb_size) {
            std::memcpy(&v[i].r, vb_data + base + 12, 16);
        } else {
            v[i].r = 1.0f;
            v[i].g = 0.0f;
            v[i].b = 0.0f;
            v[i].a = 1.0f;
        }
    }

    const float vp_w = vp.width > 0.0f ? vp.width : static_cast<float>(rt->desc.width);
    const float vp_h = vp.height > 0.0f ? vp.height : static_cast<float>(rt->desc.height);
    const float vp_x = vp.top_left_x;
    const float vp_y = vp.top_left_y;

    float sx[3], sy[3];
    for (int i = 0; i < 3; i++) {
        sx[i] = vp_x + (v[i].x * 0.5f + 0.5f) * vp_w;
        sy[i] = vp_y + (0.5f - v[i].y * 0.5f) * vp_h;
    }

    float area = edgeFunc(sx[0], sy[0], sx[1], sy[1], sx[2], sy[2]);
    if (std::fabs(area) < 1e-6f) {
        return;
    }
    const bool flip = area < 0.0f;
    if (flip) {
        area = -area;
    }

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
            float w0 = edgeFunc(sx[1], sy[1], sx[2], sy[2], px, py);
            float w1 = edgeFunc(sx[2], sy[2], sx[0], sy[0], px, py);
            float w2 = edgeFunc(sx[0], sy[0], sx[1], sy[1], px, py);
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

umeshu_dxvk_handle_t createMockSwapChainHandle(
    const umeshu_dxgi_swapchain_desc_t& in_desc,
    HandleTable& handles)
{
    auto* sc = new MockSwapChain();
    sc->desc = in_desc;
    if (sc->desc.buffer_desc.width == 0) {
        sc->desc.buffer_desc.width = sc->desc.client_width ? sc->desc.client_width : 640u;
    }
    if (sc->desc.buffer_desc.height == 0) {
        sc->desc.buffer_desc.height = sc->desc.client_height ? sc->desc.client_height : 480u;
    }
    if (sc->desc.buffer_desc.format == UMESHU_DXGI_FORMAT_UNKNOWN) {
        sc->desc.buffer_desc.format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    if (sc->desc.buffer_count == 0) {
        sc->desc.buffer_count = 1;
    }

    auto* tex = new MockTexture2D();
    tex->desc.width = sc->desc.buffer_desc.width;
    tex->desc.height = sc->desc.buffer_desc.height;
    tex->desc.mip_levels = 1;
    tex->desc.array_size = 1;
    tex->desc.format = sc->desc.buffer_desc.format;
    tex->desc.sample_desc = sc->desc.sample_desc.count ? sc->desc.sample_desc : umeshu_dxgi_sample_desc_t{1, 0};
    tex->desc.usage = UMESHU_D3D11_USAGE_DEFAULT;
    tex->desc.bind_flags = UMESHU_D3D11_BIND_RENDER_TARGET;
    tex->row_pitch = tex->desc.width * bytesPerPixel(tex->desc.format);
    tex->pixels.assign(static_cast<size_t>(tex->row_pitch) * tex->desc.height, 0u);

    sc->backbuffer_handle = handles.insert(
        UMESHU_DXVK_KIND_D3D11_TEXTURE2D, tex,
        [](void* p) { delete static_cast<MockTexture2D*>(p); });
    sc->backbuffer_obj = handles.lookup(sc->backbuffer_handle, UMESHU_DXVK_KIND_D3D11_TEXTURE2D);

    return handles.insert(
        UMESHU_DXVK_KIND_DXGI_SWAPCHAIN, sc,
        [&handles](void* p) {
            auto* s = static_cast<MockSwapChain*>(p);
            if (s->backbuffer_handle != UMESHU_DXVK_HANDLE_INVALID) {
                handles.release(s->backbuffer_handle, nullptr);
            }
            delete s;
        });
}

class MockNativeBackend final : public NativeBackend {
public:
    uint32_t backendType() const override { return UMESHU_DXVK_BACKEND_MOCK; }
    const char* backendName() const override { return "umeshu-dxvk-mock-sw-d3d11"; }

    int32_t dispatch(
        uint32_t opcode,
        void* raw_params,
        HandleTable& handles,
        const umeshu::guest::BridgeContext& bridge_ctx) override {
        switch (opcode) {
            case UMESHU_DXVK_OP_DXGI_CREATE_FACTORY: {
                auto* p = static_cast<umeshu_dxgi_create_factory_params_t*>(raw_params);
                auto* f = new MockFactory();
                f->flags = p->flags;
                p->out_factory = handles.insert(
                    UMESHU_DXVK_KIND_DXGI_FACTORY, f,
                    [](void* ptr) { delete static_cast<MockFactory*>(ptr); });
                return p->out_factory ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_DXGI_FACTORY_ENUM_ADAPTERS: {
                auto* p = static_cast<umeshu_dxgi_enum_adapters_params_t*>(raw_params);
                if (!handles.lookup(p->factory, UMESHU_DXVK_KIND_DXGI_FACTORY)) {
                    return E_INVALIDARG;
                }
                if (p->adapter_index != 0) {
                    p->out_adapter = UMESHU_DXVK_HANDLE_INVALID;
                    return DXGI_ERROR_NOT_FOUND;
                }
                auto* a = new MockAdapter();
                a->index = 0;
                p->out_adapter = handles.insert(
                    UMESHU_DXVK_KIND_DXGI_ADAPTER, a,
                    [](void* ptr) { delete static_cast<MockAdapter*>(ptr); });
                return p->out_adapter ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_DXGI_FACTORY_CREATE_SWAPCHAIN: {
                auto* p = static_cast<umeshu_dxgi_create_swapchain_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE);
                if (!d) d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D10_DEVICE);
                if (!handles.lookup(p->factory, UMESHU_DXVK_KIND_DXGI_FACTORY) || !d) {
                    return E_INVALIDARG;
                }
                p->out_swapchain = createMockSwapChainHandle(p->desc, handles);
                return p->out_swapchain ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_DXGI_FACTORY_MAKE_WINDOW_ASSOC: {
                auto* p = static_cast<umeshu_dxgi_make_window_assoc_params_t*>(raw_params);
                auto obj = handles.lookup(p->factory, UMESHU_DXVK_KIND_DXGI_FACTORY);
                if (!obj) return E_INVALIDARG;
                auto* f = static_cast<MockFactory*>(obj->ptr);
                f->assoc_hwnd = p->hwnd;
                f->assoc_flags = p->flags;
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_ADAPTER_GET_DESC: {
                auto* p = static_cast<umeshu_dxgi_adapter_get_desc_params_t*>(raw_params);
                if (!handles.lookup(p->adapter, UMESHU_DXVK_KIND_DXGI_ADAPTER)) {
                    return E_INVALIDARG;
                }
                std::memset(&p->desc, 0, sizeof(p->desc));
                static const char kName[] = "Umeshu ARM64 Native DXVK (Mock Verification)";
                for (size_t i = 0; i < sizeof(kName) - 1 && i < 127; i++) {
                    p->desc.description[i] = static_cast<uint16_t>(kName[i]);
                }
                p->desc.vendor_id = 0x5143u; // Qualcomm Adreno mock vendor id
                p->desc.device_id = 0x0740u;
                p->desc.dedicated_video_memory = 2ULL * 1024ULL * 1024ULL * 1024ULL;
                p->desc.shared_system_memory   = 4ULL * 1024ULL * 1024ULL * 1024ULL;
                p->desc.adapter_luid_low = 1u;
                p->desc.adapter_luid_high = 0;
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_ADAPTER_ENUM_OUTPUTS: {
                auto* p = static_cast<umeshu_dxgi_enum_outputs_params_t*>(raw_params);
                if (!handles.lookup(p->adapter, UMESHU_DXVK_KIND_DXGI_ADAPTER)) {
                    return E_INVALIDARG;
                }
                if (p->output_index != 0) {
                    p->out_output = UMESHU_DXVK_HANDLE_INVALID;
                    return DXGI_ERROR_NOT_FOUND;
                }
                auto* o = new MockOutput();
                p->out_output = handles.insert(
                    UMESHU_DXVK_KIND_DXGI_OUTPUT, o,
                    [](void* ptr) { delete static_cast<MockOutput*>(ptr); });
                return p->out_output ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_DXGI_OUTPUT_GET_DESC: {
                auto* p = static_cast<umeshu_dxgi_output_get_desc_params_t*>(raw_params);
                if (!handles.lookup(p->output, UMESHU_DXVK_KIND_DXGI_OUTPUT)) {
                    return E_INVALIDARG;
                }
                std::memset(&p->desc, 0, sizeof(p->desc));
                static const char kDev[] = "\\\\.\\DISPLAY1";
                for (size_t i = 0; i < sizeof(kDev) - 1 && i < 31; i++) {
                    p->desc.device_name[i] = static_cast<uint16_t>(kDev[i]);
                }
                p->desc.desktop_right = 1280;
                p->desc.desktop_bottom = 720;
                p->desc.attached_to_desktop = 1;
                p->desc.rotation = 1;
                p->desc.monitor_handle = 1;
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_ADAPTER_GET_PARENT: {
                auto* p = static_cast<umeshu_dxgi_get_parent_params_t*>(raw_params);
                if (!handles.lookup(p->child, UMESHU_DXVK_KIND_DXGI_ADAPTER)) return E_INVALIDARG;
                auto* f = new MockFactory();
                p->out_parent = handles.insert(
                    UMESHU_DXVK_KIND_DXGI_FACTORY, f,
                    [](void* ptr) { delete static_cast<MockFactory*>(ptr); });
                return p->out_parent ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_DXGI_OUTPUT_GET_DISPLAY_MODES: {
                auto* p = static_cast<umeshu_dxgi_output_get_modes_params_t*>(raw_params);
                if (!handles.lookup(p->output, UMESHU_DXVK_KIND_DXGI_OUTPUT)) return E_INVALIDARG;
                const uint32_t fmt = p->enum_format ? p->enum_format : UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
                const UMESHU_DXGI_MODE_DESC modes[2] = {
                    { 1280u, 720u,  { 60000u, 1000u }, fmt, 0u, 0u },
                    { 1920u, 1080u, { 60000u, 1000u }, fmt, 0u, 0u },
                };
                if (p->modes_ptr == 0) {
                    p->num_modes = 2u;
                    return S_OK;
                }
                if (p->capacity == 0) {
                    p->num_modes = 0u;
                    return DXGI_ERROR_MORE_DATA;
                }
                UMESHU_DXGI_MODE_DESC* dst = nullptr;
                if (!umeshu::guest::decodeGuestArray(bridge_ctx, p->modes_ptr, p->capacity, true, &dst)) {
                    return E_INVALIDARG;
                }
                const uint32_t n = std::min(p->capacity, 2u);
                for (uint32_t i = 0; i < n; i++) dst[i] = modes[i];
                p->num_modes = n;
                return (p->capacity < 2u) ? DXGI_ERROR_MORE_DATA : S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_OUTPUT_FIND_CLOSEST_MODE: {
                auto* p = static_cast<umeshu_dxgi_output_find_mode_params_t*>(raw_params);
                if (!handles.lookup(p->output, UMESHU_DXVK_KIND_DXGI_OUTPUT)) return E_INVALIDARG;
                p->closest_match = p->mode_to_match;
                if (p->closest_match.width == 0) p->closest_match.width = 1280u;
                if (p->closest_match.height == 0) p->closest_match.height = 720u;
                if (p->closest_match.refresh_rate.numerator == 0 || p->closest_match.refresh_rate.denominator == 0) {
                    p->closest_match.refresh_rate = { 60000u, 1000u };
                }
                if (p->closest_match.format == UMESHU_DXGI_FORMAT_UNKNOWN) {
                    p->closest_match.format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
                }
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_SWAPCHAIN_GET_CONTAINING_OUTPUT: {
                auto* p = static_cast<umeshu_dxgi_get_parent_params_t*>(raw_params);
                if (!handles.lookup(p->child, UMESHU_DXVK_KIND_DXGI_SWAPCHAIN)) return E_INVALIDARG;
                auto* o = new MockOutput();
                p->out_parent = handles.insert(
                    UMESHU_DXVK_KIND_DXGI_OUTPUT, o,
                    [](void* ptr) { delete static_cast<MockOutput*>(ptr); });
                return p->out_parent ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_DXGI_SWAPCHAIN_PRESENT: {
                auto* p = static_cast<umeshu_dxgi_swapchain_present_params_t*>(raw_params);
                auto obj = handles.lookup(p->swapchain, UMESHU_DXVK_KIND_DXGI_SWAPCHAIN);
                if (!obj) return E_INVALIDARG;
                if (!validPresent(*p)) return E_INVALIDARG;
                auto* sc = static_cast<MockSwapChain*>(obj->ptr);
                sc->last_present = *p;
                sc->present_count++;
                m_counters.present.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_SWAPCHAIN_GET_BUFFER: {
                auto* p = static_cast<umeshu_dxgi_swapchain_get_buffer_params_t*>(raw_params);
                auto obj = handles.lookup(p->swapchain, UMESHU_DXVK_KIND_DXGI_SWAPCHAIN);
                if (!obj || p->buffer_index != 0) return E_INVALIDARG;
                auto* sc = static_cast<MockSwapChain*>(obj->ptr);
                handles.addRef(sc->backbuffer_handle);
                p->out_texture2d = sc->backbuffer_handle;
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_SWAPCHAIN_GET_DESC: {
                auto* p = static_cast<umeshu_dxgi_swapchain_get_desc_params_t*>(raw_params);
                auto obj = handles.lookup(p->swapchain, UMESHU_DXVK_KIND_DXGI_SWAPCHAIN);
                if (!obj) return E_INVALIDARG;
                p->desc = static_cast<MockSwapChain*>(obj->ptr)->desc;
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_SWAPCHAIN_RESIZE_BUFFERS: {
                auto* p = static_cast<umeshu_dxgi_swapchain_resize_params_t*>(raw_params);
                auto obj = handles.lookup(p->swapchain, UMESHU_DXVK_KIND_DXGI_SWAPCHAIN);
                if (!obj) return E_INVALIDARG;
                auto* sc = static_cast<MockSwapChain*>(obj->ptr);
                if (p->buffer_count != 0) sc->desc.buffer_count = p->buffer_count;
                if (p->width != 0) sc->desc.buffer_desc.width = p->width;
                if (p->height != 0) sc->desc.buffer_desc.height = p->height;
                if (p->new_format != UMESHU_DXGI_FORMAT_UNKNOWN) sc->desc.buffer_desc.format = p->new_format;
                sc->desc.flags = p->swapchain_flags;
                if (sc->backbuffer_obj) {
                    auto* tex = static_cast<MockTexture2D*>(sc->backbuffer_obj->ptr);
                    tex->desc.width = sc->desc.buffer_desc.width;
                    tex->desc.height = sc->desc.buffer_desc.height;
                    tex->desc.format = sc->desc.buffer_desc.format;
                    tex->row_pitch = tex->desc.width * bytesPerPixel(tex->desc.format);
                    tex->pixels.assign(static_cast<size_t>(tex->row_pitch) * tex->desc.height, 0u);
                }
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_SWAPCHAIN_SET_FULLSCREEN: {
                auto* p = static_cast<umeshu_dxgi_swapchain_fullscreen_params_t*>(raw_params);
                auto obj = handles.lookup(p->swapchain, UMESHU_DXVK_KIND_DXGI_SWAPCHAIN);
                if (!obj) return E_INVALIDARG;
                auto* sc = static_cast<MockSwapChain*>(obj->ptr);
                sc->fullscreen = p->fullscreen ? 1u : 0u;
                sc->desc.windowed = sc->fullscreen ? 0u : 1u;
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_SWAPCHAIN_GET_FULLSCREEN: {
                auto* p = static_cast<umeshu_dxgi_swapchain_fullscreen_params_t*>(raw_params);
                auto obj = handles.lookup(p->swapchain, UMESHU_DXVK_KIND_DXGI_SWAPCHAIN);
                if (!obj) return E_INVALIDARG;
                p->fullscreen = static_cast<MockSwapChain*>(obj->ptr)->fullscreen;
                p->target_output = UMESHU_DXVK_HANDLE_INVALID;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CREATE_DEVICE: {
                auto* p = static_cast<umeshu_d3d11_create_device_params_t*>(raw_params);
                if (p->adapter != UMESHU_DXVK_HANDLE_INVALID &&
                    !handles.lookup(p->adapter, UMESHU_DXVK_KIND_DXGI_ADAPTER)) {
                    return E_INVALIDARG;
                }
                uint32_t chosen_fl = UMESHU_D3D_FEATURE_LEVEL_11_0;
                if (p->feature_level_count > 0) {
                    const uint32_t cnt = std::min(p->feature_level_count, 8u);
                    chosen_fl = 0;
                    for (uint32_t i = 0; i < cnt; i++) {
                        if (p->feature_levels[i] <= UMESHU_D3D_FEATURE_LEVEL_11_0) {
                            chosen_fl = p->feature_levels[i];
                            break;
                        }
                    }
                    if (!chosen_fl) return E_INVALIDARG;
                }
                auto* ctx = new MockContext();
                ctx->is_deferred = false;
                umeshu_dxvk_handle_t ctx_h = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_CONTEXT, ctx,
                    [](void* ptr) { delete static_cast<MockContext*>(ptr); });
                if (!ctx_h) return E_OUTOFMEMORY;

                auto* dev = new MockDevice();
                dev->feature_level = chosen_fl;
                dev->flags = p->flags;
                dev->imm_context_handle = ctx_h;
                handles.addRef(ctx_h); // device owns one ref to immediate context
                umeshu_dxvk_handle_t dev_h = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_DEVICE, dev,
                    [&handles](void* ptr) {
                        auto* d = static_cast<MockDevice*>(ptr);
                        if (d->imm_context_handle != UMESHU_DXVK_HANDLE_INVALID) {
                            handles.release(d->imm_context_handle, nullptr);
                        }
                        delete d;
                    });
                if (!dev_h) {
                    handles.release(ctx_h, nullptr);
                    handles.release(ctx_h, nullptr);
                    return E_OUTOFMEMORY;
                }
                p->out_feature_level = chosen_fl;
                p->out_device = dev_h;
                p->out_context = ctx_h;
                p->out_swapchain = UMESHU_DXVK_HANDLE_INVALID;
                if (p->create_swapchain) {
                    p->out_swapchain = createMockSwapChainHandle(p->swapchain_desc, handles);
                    if (!p->out_swapchain) {
                        handles.release(ctx_h, nullptr);
                        handles.release(dev_h, nullptr);
                        p->out_device = UMESHU_DXVK_HANDLE_INVALID;
                        p->out_context = UMESHU_DXVK_HANDLE_INVALID;
                        return E_OUTOFMEMORY;
                    }
                }
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_QUERY_D3D11_DEVICE: {
                auto* p = static_cast<umeshu_dxgi_query_device_params_t*>(raw_params);
                if (!handles.lookup(p->device10, UMESHU_DXVK_KIND_D3D10_DEVICE)) return E_INVALIDARG;
                umeshu_d3d11_create_device_params_t create{};
                create.flags = p->flags;
                create.feature_levels[0] = p->feature_level;
                create.feature_level_count = 1;
                HRESULT hr = dispatch(UMESHU_DXVK_OP_D3D11_CREATE_DEVICE, &create, handles, bridge_ctx);
                if (FAILED(hr)) return hr;
                handles.release(create.out_context, nullptr);
                p->out_device = create.out_device;
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_SURFACE_GET_DESC:
            case UMESHU_DXVK_OP_DXGI_SURFACE_GET_DEVICE:
            case UMESHU_DXVK_OP_DXGI_SURFACE_GET_PARENT: {
                auto* p = static_cast<umeshu_dxgi_surface_info_params_t*>(raw_params);
                auto t = handles.lookup(p->texture, UMESHU_DXVK_KIND_D3D11_TEXTURE2D);
                if (!t) return E_INVALIDARG;
                const auto& desc = static_cast<MockTexture2D*>(t->ptr)->desc;
                if (desc.mip_levels != 1 || desc.array_size != 1) return E_NOINTERFACE;
                if (opcode != UMESHU_DXVK_OP_DXGI_SURFACE_GET_DESC)
                    return handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) ? S_OK : E_INVALIDARG;
                p->width = desc.width;
                p->height = desc.height;
                p->format = desc.format;
                p->sample_count = desc.sample_desc.count;
                p->sample_quality = desc.sample_desc.quality;
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_SURFACE_GET_DC:
            case UMESHU_DXVK_OP_DXGI_SURFACE_RELEASE_DC: {
                auto* p = static_cast<umeshu_dxgi_surface_dc_params_t*>(raw_params);
                auto t = handles.lookup(p->texture, UMESHU_DXVK_KIND_D3D11_TEXTURE2D);
                if (!t) return E_INVALIDARG;
                auto* tex = static_cast<MockTexture2D*>(t->ptr);
                bool acquire = opcode == UMESHU_DXVK_OP_DXGI_SURFACE_GET_DC;
                if (!(tex->desc.misc_flags & UMESHU_D3D11_RESOURCE_MISC_GDI_COMPATIBLE) ||
                    tex->desc.format != UMESHU_DXGI_FORMAT_B8G8R8A8_UNORM || tex->dc_outstanding == acquire)
                    return DXGI_ERROR_INVALID_CALL;
                tex->dc_outstanding = acquire;
                if (acquire) p->out_dc = umeshu_dxvk_handle_slot(p->texture);
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_CONTEXT_STATE: {
                auto* p = static_cast<umeshu_d3d11_create_context_state_params_t*>(raw_params);
                auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE);
                if (!d || !p->count || p->count > 8 || p->sdk_version != UMESHU_D3D11_SDK_VERSION)
                    return E_INVALIDARG;
                if (std::memcmp(p->emulated_iid, &UMESHU_IID_ID3D11Device, sizeof(GUID)) &&
                    std::memcmp(p->emulated_iid, &UMESHU_IID_ID3D11Device1, sizeof(GUID))) return E_NOINTERFACE;
                auto* dev = static_cast<MockDevice*>(d->ptr);
                for (uint32_t i = 0; i < p->count; ++i) {
                    if (p->levels[i] > dev->feature_level) continue;
                    p->chosen_level = p->levels[i];
                    p->out_state = handles.insert(UMESHU_DXVK_KIND_D3D11_CONTEXT_STATE, new MockPipelineState(),
                        [](void* ptr) { delete static_cast<MockPipelineState*>(ptr); });
                    return p->out_state ? S_OK : E_OUTOFMEMORY;
                }
                return E_INVALIDARG;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_SWAP_STATE: {
                auto* p = static_cast<umeshu_d3d11_swap_state_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                auto state = handles.lookup(p->state, UMESHU_DXVK_KIND_D3D11_CONTEXT_STATE);
                if (!c || !state) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);
                MockPipelineState& current = *ctx;
                if (ctx->active_state) *static_cast<MockPipelineState*>(ctx->active_state->ptr) = current;
                if (p->want_previous) {
                    p->previous = handles.insert(UMESHU_DXVK_KIND_D3D11_CONTEXT_STATE, new MockPipelineState(current),
                        [](void* ptr) { delete static_cast<MockPipelineState*>(ptr); });
                    if (!p->previous) return E_OUTOFMEMORY;
                }
                current = *static_cast<MockPipelineState*>(state->ptr);
                ctx->active_state = state;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_GET_FEATURE_LEVEL: {
                auto* p = static_cast<umeshu_d3d11_device_query_u32_params_t*>(raw_params);
                auto obj = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE);
                if (!obj) return E_INVALIDARG;
                p->output_value = static_cast<MockDevice*>(obj->ptr)->feature_level;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CHECK_FORMAT_SUPPORT: {
                auto* p = static_cast<umeshu_d3d11_device_query_u32_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE)) return E_INVALIDARG;
                p->output_value = 0x0000FFFFu;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_GET_ADAPTER: {
                auto* p = static_cast<umeshu_dxgi_get_parent_params_t*>(raw_params);
                if (!handles.lookup(p->child, UMESHU_DXVK_KIND_D3D11_DEVICE)) return E_INVALIDARG;
                auto* a = new MockAdapter();
                p->out_parent = handles.insert(
                    UMESHU_DXVK_KIND_DXGI_ADAPTER, a,
                    [](void* ptr) { delete static_cast<MockAdapter*>(ptr); });
                return p->out_parent ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CHECK_MS_QUALITY: {
                auto* p = static_cast<umeshu_d3d11_device_ms_quality_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE)) return E_INVALIDARG;
                p->out_quality_levels = (p->sample_count == 1u || p->sample_count == 4u) ? 1u : 0u;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CHECK_FEATURE_SUPPORT: {
                auto* p = static_cast<umeshu_d3d11_device_check_feature_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) || !p->data_ptr || p->data_size == 0) {
                    return E_INVALIDARG;
                }
                void* out_raw = nullptr;
                if (!umeshu::guest::decodeGuestSpan(bridge_ctx, p->data_ptr, p->data_size, true, &out_raw)) {
                    return E_INVALIDARG;
                }
                auto* out = static_cast<uint8_t*>(out_raw);
                if (p->feature == 2u && p->data_size >= 8u) {
                    /* D3D11_FEATURE_FORMAT_SUPPORT: preserve InFormat[0..3], populate OutFormatSupport[4..7] */
                    uint32_t sup = 0x0000FFFFu;
                    std::memcpy(out + 4, &sup, sizeof(sup));
                    return S_OK;
                }
                if (p->feature == 3u && p->data_size >= 8u) {
                    /* D3D11_FEATURE_FORMAT_SUPPORT2 */
                    uint32_t sup2 = 0u;
                    std::memcpy(out + 4, &sup2, sizeof(sup2));
                    return S_OK;
                }
                std::memset(out, 0, p->data_size);
                if (p->feature == 0u && p->data_size >= 8u) {
                    /* D3D11_FEATURE_THREADING */
                    uint32_t vals[2] = { 1u, 1u };
                    std::memcpy(out, vals, sizeof(vals));
                } else if (p->feature == 4u && p->data_size >= 4u) {
                    /* D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS */
                    uint32_t val = 1u;
                    std::memcpy(out, &val, sizeof(val));
                }
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_TEXTURE1D: {
                auto* p = static_cast<umeshu_d3d11_create_texture1d_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) || p->desc.width == 0) {
                    return E_INVALIDARG;
                }
                if (p->initial_data_count > 0 || p->initial_data_ptr != 0) {
                    if (p->initial_data_count == 0 || p->initial_data_ptr == 0) return E_INVALIDARG;
                    const uint32_t mips = p->desc.mip_levels ? p->desc.mip_levels
                        : umeshu::guest::computeFullMipLevels(p->desc.width, 1u, 1u);
                    const uint32_t arr = p->desc.array_size ? p->desc.array_size : 1u;
                    uint64_t expected = 0;
                    const umeshu_d3d11_subresource_data_t* in = nullptr;
                    if (!umeshu::guest::checkedMulU64(mips, arr, &expected) || expected != p->initial_data_count ||
                        !umeshu::guest::decodeGuestArrayConst(bridge_ctx, p->initial_data_ptr, p->initial_data_count, &in)) {
                        return E_INVALIDARG;
                    }
                    for (uint32_t i = 0; i < p->initial_data_count; ++i) {
                        const uint32_t mip = i % mips;
                        const uint32_t mw = (mip < 32u && (p->desc.width >> mip) > 0u) ? (p->desc.width >> mip) : 1u;
                        uint64_t sub_bytes = 0;
                        const void* host_mem = nullptr;
                        if (!umeshu::guest::computeDxgiSubresourceUploadSpan(
                                p->desc.format, mw, 1u, 1u, in[i].sys_mem_pitch, in[i].sys_mem_slice_pitch, &sub_bytes) ||
                            !umeshu::guest::decodeGuestSpanConst(bridge_ctx, in[i].sys_mem_ptr, sub_bytes, &host_mem)) {
                            return E_INVALIDARG;
                        }
                    }
                }
                auto* tex = new MockTexture1D();
                tex->desc = p->desc;
                if (tex->desc.mip_levels == 0) tex->desc.mip_levels = 1;
                if (tex->desc.array_size == 0) tex->desc.array_size = 1;
                tex->data.assign(static_cast<size_t>(tex->desc.width) * bytesPerPixel(tex->desc.format), 0u);
                p->out_texture = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_TEXTURE1D, tex,
                    [](void* ptr) { delete static_cast<MockTexture1D*>(ptr); });
                return p->out_texture ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_TEXTURE3D: {
                auto* p = static_cast<umeshu_d3d11_create_texture3d_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) ||
                    p->desc.width == 0 || p->desc.height == 0 || p->desc.depth == 0) {
                    return E_INVALIDARG;
                }
                if (p->initial_data_count > 0 || p->initial_data_ptr != 0) {
                    if (p->initial_data_count == 0 || p->initial_data_ptr == 0) return E_INVALIDARG;
                    const uint32_t mips = p->desc.mip_levels ? p->desc.mip_levels
                        : umeshu::guest::computeFullMipLevels(p->desc.width, p->desc.height, p->desc.depth);
                    const umeshu_d3d11_subresource_data_t* in = nullptr;
                    if (mips != p->initial_data_count ||
                        !umeshu::guest::decodeGuestArrayConst(bridge_ctx, p->initial_data_ptr, p->initial_data_count, &in)) {
                        return E_INVALIDARG;
                    }
                    for (uint32_t i = 0; i < p->initial_data_count; ++i) {
                        const uint32_t mw = (i < 32u && (p->desc.width >> i) > 0u) ? (p->desc.width >> i) : 1u;
                        const uint32_t mh = (i < 32u && (p->desc.height >> i) > 0u) ? (p->desc.height >> i) : 1u;
                        const uint32_t md = (i < 32u && (p->desc.depth >> i) > 0u) ? (p->desc.depth >> i) : 1u;
                        uint64_t sub_bytes = 0;
                        const void* host_mem = nullptr;
                        if (!umeshu::guest::computeDxgiSubresourceUploadSpan(
                                p->desc.format, mw, mh, md, in[i].sys_mem_pitch, in[i].sys_mem_slice_pitch, &sub_bytes) ||
                            !umeshu::guest::decodeGuestSpanConst(bridge_ctx, in[i].sys_mem_ptr, sub_bytes, &host_mem)) {
                            return E_INVALIDARG;
                        }
                    }
                }
                auto* tex = new MockTexture3D();
                tex->desc = p->desc;
                if (tex->desc.mip_levels == 0) tex->desc.mip_levels = 1;
                tex->data.assign(static_cast<size_t>(tex->desc.width) * tex->desc.height * tex->desc.depth * bytesPerPixel(tex->desc.format), 0u);
                p->out_texture = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_TEXTURE3D, tex,
                    [](void* ptr) { delete static_cast<MockTexture3D*>(ptr); });
                return p->out_texture ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_UAV: {
                auto* p = static_cast<umeshu_d3d11_create_uav_params_t*>(raw_params);
                auto res = handles.lookup(p->resource);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) || !res) return E_INVALIDARG;
                auto* uav = new MockUav();
                uav->resource_handle = p->resource;
                uav->resource_obj = std::move(res);
                if (p->has_desc) uav->desc = p->desc;
                p->out_uav = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_UAV, uav,
                    [](void* ptr) { delete static_cast<MockUav*>(ptr); });
                return p->out_uav ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_GS:
            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_HS:
            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_DS:
            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_CS: {
                auto* p = static_cast<umeshu_d3d11_create_shader_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) || !p->bytecode_ptr || p->bytecode_length == 0) {
                    return E_INVALIDARG;
                }
                const void* bc_host = nullptr;
                if (!umeshu::guest::decodeGuestSpanConst(bridge_ctx, p->bytecode_ptr, p->bytecode_length, &bc_host)) {
                    return E_INVALIDARG;
                }
                auto* sh = new MockShader();
                const auto* bc = static_cast<const uint8_t*>(bc_host);
                sh->bytecode.assign(bc, bc + static_cast<size_t>(p->bytecode_length));
                uint32_t kind = UMESHU_DXVK_KIND_D3D11_COMPUTE_SHADER;
                if (opcode == UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_GS) kind = UMESHU_DXVK_KIND_D3D11_GEOM_SHADER;
                else if (opcode == UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_HS) kind = UMESHU_DXVK_KIND_D3D11_HULL_SHADER;
                else if (opcode == UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_DS) kind = UMESHU_DXVK_KIND_D3D11_DOMAIN_SHADER;
                p->out_shader = handles.insert(kind, sh, [](void* ptr) { delete static_cast<MockShader*>(ptr); });
                return p->out_shader ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_GET_IMM_CONTEXT: {
                auto* p = static_cast<umeshu_d3d11_device_context_out_params_t*>(raw_params);
                auto obj = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE);
                if (!obj) return E_INVALIDARG;
                auto* dev = static_cast<MockDevice*>(obj->ptr);
                handles.addRef(dev->imm_context_handle);
                p->out_context = dev->imm_context_handle;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_DEF_CONTEXT: {
                auto* p = static_cast<umeshu_d3d11_device_context_out_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE)) return E_INVALIDARG;
                auto* ctx = new MockContext();
                ctx->is_deferred = true;
                ctx->context_flags = p->context_flags;
                p->out_context = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_CONTEXT, ctx,
                    [](void* ptr) { delete static_cast<MockContext*>(ptr); });
                return p->out_context ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_BUFFER: {
                auto* p = static_cast<umeshu_d3d11_create_buffer_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) || p->desc.byte_width == 0) {
                    return E_INVALIDARG;
                }
                const void* init_src = nullptr;
                if (p->has_initial_data) {
                    if (!umeshu::guest::decodeGuestSpanConst(
                            bridge_ctx, p->initial_data.sys_mem_ptr, p->desc.byte_width, &init_src)) {
                        return E_INVALIDARG;
                    }
                }
                auto* buf = new MockBuffer();
                buf->desc = p->desc;
                buf->data.assign(p->desc.byte_width, 0u);
                if (init_src) {
                    std::memcpy(buf->data.data(), init_src, buf->data.size());
                }
                p->out_buffer = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_BUFFER, buf,
                    [](void* ptr) { delete static_cast<MockBuffer*>(ptr); });
                return p->out_buffer ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_TEXTURE2D: {
                auto* p = static_cast<umeshu_d3d11_create_texture2d_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) ||
                    p->desc.width == 0 || p->desc.height == 0) {
                    return E_INVALIDARG;
                }
                const void* init0_src = nullptr;
                uint32_t init0_pitch = 0;
                if (p->initial_data_count > 0 || p->initial_data_ptr != 0) {
                    if (p->initial_data_count == 0 || p->initial_data_ptr == 0) return E_INVALIDARG;
                    const uint32_t mips = p->desc.mip_levels ? p->desc.mip_levels
                        : umeshu::guest::computeFullMipLevels(p->desc.width, p->desc.height, 1u);
                    const uint32_t arr = p->desc.array_size ? p->desc.array_size : 1u;
                    uint64_t expected = 0;
                    const umeshu_d3d11_subresource_data_t* init = nullptr;
                    if (!umeshu::guest::checkedMulU64(mips, arr, &expected) || expected != p->initial_data_count ||
                        !umeshu::guest::decodeGuestArrayConst(bridge_ctx, p->initial_data_ptr, p->initial_data_count, &init)) {
                        return E_INVALIDARG;
                    }
                    for (uint32_t i = 0; i < p->initial_data_count; ++i) {
                        const uint32_t mip = i % mips;
                        const uint32_t mw = (mip < 32u && (p->desc.width >> mip) > 0u) ? (p->desc.width >> mip) : 1u;
                        const uint32_t mh = (mip < 32u && (p->desc.height >> mip) > 0u) ? (p->desc.height >> mip) : 1u;
                        uint64_t sub_bytes = 0;
                        const void* host_mem = nullptr;
                        if (!umeshu::guest::computeDxgiSubresourceUploadSpan(
                                p->desc.format, mw, mh, 1u, init[i].sys_mem_pitch, init[i].sys_mem_slice_pitch, &sub_bytes) ||
                            !umeshu::guest::decodeGuestSpanConst(bridge_ctx, init[i].sys_mem_ptr, sub_bytes, &host_mem)) {
                            return E_INVALIDARG;
                        }
                        if (i == 0) {
                            init0_src = host_mem;
                            init0_pitch = init[0].sys_mem_pitch;
                        }
                    }
                }
                auto* tex = new MockTexture2D();
                tex->desc = p->desc;
                if (tex->desc.mip_levels == 0) tex->desc.mip_levels = 1;
                if (tex->desc.array_size == 0) tex->desc.array_size = 1;
                if (tex->desc.sample_desc.count == 0) tex->desc.sample_desc.count = 1;
                tex->row_pitch = tex->desc.width * bytesPerPixel(tex->desc.format);
                tex->pixels.assign(static_cast<size_t>(tex->row_pitch) * tex->desc.height, 0u);
                if (init0_src) {
                    const auto* src = static_cast<const uint8_t*>(init0_src);
                    const uint32_t src_pitch = init0_pitch ? init0_pitch : tex->row_pitch;
                    const uint32_t copy_row = std::min(src_pitch, tex->row_pitch);
                    for (uint32_t y = 0; y < tex->desc.height; y++) {
                        std::memcpy(tex->pixels.data() + static_cast<size_t>(y) * tex->row_pitch,
                                    src + static_cast<size_t>(y) * src_pitch, copy_row);
                    }
                }
                p->out_texture = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_TEXTURE2D, tex,
                    [](void* ptr) { delete static_cast<MockTexture2D*>(ptr); });
                return p->out_texture ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_RTV: {
                auto* p = static_cast<umeshu_d3d11_create_rtv_params_t*>(raw_params);
                auto res = handles.lookup(p->resource, UMESHU_DXVK_KIND_D3D11_TEXTURE2D);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) || !res) {
                    return E_INVALIDARG;
                }
                auto* rtv = new MockRtv();
                rtv->resource_handle = p->resource;
                rtv->resource_obj = std::move(res);
                if (p->has_desc) rtv->desc = p->desc;
                p->out_rtv = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_RTV, rtv,
                    [](void* ptr) { delete static_cast<MockRtv*>(ptr); });
                return p->out_rtv ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_DSV: {
                auto* p = static_cast<umeshu_d3d11_create_dsv_params_t*>(raw_params);
                auto res = handles.lookup(p->resource, UMESHU_DXVK_KIND_D3D11_TEXTURE2D);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) || !res) {
                    return E_INVALIDARG;
                }
                auto* dsv = new MockDsv();
                dsv->resource_handle = p->resource;
                dsv->resource_obj = std::move(res);
                if (p->has_desc) dsv->desc = p->desc;
                p->out_dsv = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_DSV, dsv,
                    [](void* ptr) { delete static_cast<MockDsv*>(ptr); });
                return p->out_dsv ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_SRV: {
                auto* p = static_cast<umeshu_d3d11_create_srv_params_t*>(raw_params);
                auto res = handles.lookup(p->resource);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) || !res) {
                    return E_INVALIDARG;
                }
                auto* srv = new MockSrv();
                srv->resource_handle = p->resource;
                srv->resource_obj = std::move(res);
                if (p->has_desc) srv->desc = p->desc;
                p->out_srv = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_SRV, srv,
                    [](void* ptr) { delete static_cast<MockSrv*>(ptr); });
                return p->out_srv ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_RESOURCE_GET_SHARED_HANDLE: {
                auto* p = static_cast<umeshu_d3d11_resource_shared_handle_params_t*>(raw_params);
                auto res = handles.lookup(p->resource);
                if (!res) return E_INVALIDARG;
                if (res->kind != UMESHU_DXVK_KIND_D3D11_TEXTURE2D &&
                    res->kind != UMESHU_DXVK_KIND_D3D11_BUFFER &&
                    res->kind != UMESHU_DXVK_KIND_D3D11_TEXTURE1D &&
                    res->kind != UMESHU_DXVK_KIND_D3D11_TEXTURE3D) {
                    return E_INVALIDARG;
                }
                std::lock_guard<std::mutex> lock(m_shared_mutex);
                auto it = m_shared_by_ptr.find(res->ptr);
                if (it != m_shared_by_ptr.end()) {
                    p->out_shared_handle = it->second;
                    return S_OK;
                }
                uint32_t tok = m_next_shared_token++;
                if (tok == 0) tok = m_next_shared_token++;
                m_shared_by_ptr[res->ptr] = tok;
                m_shared_by_token[tok] = std::weak_ptr<BackendObject>(res);
                p->out_shared_handle = tok;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_OPEN_SHARED_RESOURCE: {
                auto* p = static_cast<umeshu_d3d11_device_open_shared_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) || p->shared_handle == 0) {
                    return E_INVALIDARG;
                }
                std::shared_ptr<BackendObject> src;
                {
                    std::lock_guard<std::mutex> lock(m_shared_mutex);
                    auto it = m_shared_by_token.find(p->shared_handle);
                    if (it != m_shared_by_token.end()) {
                        src = it->second.lock();
                        if (!src) {
                            m_shared_by_token.erase(it);
                        }
                    }
                }
                if (!src) return E_INVALIDARG;
                /* Keep src alive via a handle whose deleter drops the shared_ptr ref. */
                auto* holder = new std::shared_ptr<BackendObject>(src);
                p->out_resource = handles.insert(
                    src->kind, src->ptr,
                    [holder](void*) { delete holder; });
                if (!p->out_resource) {
                    delete holder;
                    return E_OUTOFMEMORY;
                }
                p->out_resource_kind = src->kind;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_VS:
            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_PS: {
                auto* p = static_cast<umeshu_d3d11_create_shader_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) ||
                    p->bytecode_ptr == 0 || p->bytecode_length < 4) {
                    return E_INVALIDARG;
                }
                const void* bc_host = nullptr;
                if (!umeshu::guest::decodeGuestSpanConst(bridge_ctx, p->bytecode_ptr, p->bytecode_length, &bc_host)) {
                    return E_INVALIDARG;
                }
                auto* sh = new MockShader();
                const auto* bytes = static_cast<const uint8_t*>(bc_host);
                sh->bytecode.assign(bytes, bytes + p->bytecode_length);
                const uint32_t kind = (opcode == UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_VS)
                    ? UMESHU_DXVK_KIND_D3D11_VERTEX_SHADER
                    : UMESHU_DXVK_KIND_D3D11_PIXEL_SHADER;
                p->out_shader = handles.insert(
                    kind, sh, [](void* ptr) { delete static_cast<MockShader*>(ptr); });
                return p->out_shader ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_INPUT_LAYOUT: {
                auto* p = static_cast<umeshu_d3d11_create_input_layout_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE) ||
                    p->num_elements == 0 || p->num_elements > 64u || p->elements_ptr == 0 ||
                    p->bytecode_ptr == 0 || p->bytecode_length < 4) {
                    return E_INVALIDARG;
                }
                const umeshu_d3d11_input_element_desc_t* elems = nullptr;
                const void* bc_host = nullptr;
                if (!umeshu::guest::decodeGuestArrayConst(bridge_ctx, p->elements_ptr, p->num_elements, &elems) ||
                    !umeshu::guest::decodeGuestSpanConst(bridge_ctx, p->bytecode_ptr, p->bytecode_length, &bc_host)) {
                    return E_INVALIDARG;
                }
                for (uint32_t i = 0; i < p->num_elements; ++i) {
                    if (!umeshu::guest::hasNulTerminator(elems[i].semantic_name, sizeof(elems[i].semantic_name))) {
                        return E_INVALIDARG;
                    }
                }
                auto* layout = new MockInputLayout();
                layout->elements.assign(elems, elems + p->num_elements);
                p->out_layout = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_INPUT_LAYOUT, layout,
                    [](void* ptr) { delete static_cast<MockInputLayout*>(ptr); });
                return p->out_layout ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_RASTER_STATE: {
                auto* p = static_cast<umeshu_d3d11_create_raster_state_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE)) return E_INVALIDARG;
                p->out_state = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_RASTER_STATE, new MockState{1},
                    [](void* ptr) { delete static_cast<MockState*>(ptr); });
                return p->out_state ? S_OK : E_OUTOFMEMORY;
            }
            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_BLEND_STATE: {
                auto* p = static_cast<umeshu_d3d11_create_blend_state_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE)) return E_INVALIDARG;
                p->out_state = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_BLEND_STATE, new MockState{2},
                    [](void* ptr) { delete static_cast<MockState*>(ptr); });
                return p->out_state ? S_OK : E_OUTOFMEMORY;
            }
            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_DEPTH_STATE: {
                auto* p = static_cast<umeshu_d3d11_create_depth_state_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE)) return E_INVALIDARG;
                p->out_state = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_DEPTH_STATE, new MockState{3},
                    [](void* ptr) { delete static_cast<MockState*>(ptr); });
                return p->out_state ? S_OK : E_OUTOFMEMORY;
            }
            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_SAMPLER_STATE: {
                auto* p = static_cast<umeshu_d3d11_create_sampler_state_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE)) return E_INVALIDARG;
                p->out_state = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_SAMPLER_STATE, new MockState{4},
                    [](void* ptr) { delete static_cast<MockState*>(ptr); });
                return p->out_state ? S_OK : E_OUTOFMEMORY;
            }
            case UMESHU_DXVK_OP_D3D11_DEVICE_CREATE_QUERY: {
                auto* p = static_cast<umeshu_d3d11_create_query_params_t*>(raw_params);
                if (!handles.lookup(p->device, UMESHU_DXVK_KIND_D3D11_DEVICE)) return E_INVALIDARG;
                auto* q = new MockQuery();
                q->desc = p->desc;
                p->out_query = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_QUERY, q,
                    [](void* ptr) { delete static_cast<MockQuery*>(ptr); });
                return p->out_query ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_RESOURCE_GET_INFO: {
                auto* p = static_cast<umeshu_d3d11_resource_info_params_t*>(raw_params);
                auto obj = handles.lookup(p->resource);
                if (!obj) return E_INVALIDARG;
                p->resource_kind = obj->kind;
                if (obj->kind == UMESHU_DXVK_KIND_D3D11_BUFFER) {
                    auto* b = static_cast<MockBuffer*>(obj->ptr);
                    p->buffer_desc = b->desc;
                    p->mapped_byte_size = static_cast<uint32_t>(b->data.size());
                    return S_OK;
                }
                if (obj->kind == UMESHU_DXVK_KIND_D3D11_TEXTURE2D) {
                    auto* t = static_cast<MockTexture2D*>(obj->ptr);
                    p->texture2d_desc = t->desc;
                    p->mapped_byte_size = static_cast<uint32_t>(t->pixels.size());
                    return S_OK;
                }
                return E_INVALIDARG;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_CLEAR_RTV: {
                auto* p = static_cast<umeshu_d3d11_ctx_clear_rtv_params_t*>(raw_params);
                auto ctx_obj = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                auto rtv_obj = handles.lookup(p->rtv, UMESHU_DXVK_KIND_D3D11_RTV);
                if (!ctx_obj || !rtv_obj) return E_INVALIDARG;
                auto* rtv = static_cast<MockRtv*>(rtv_obj->ptr);
                auto* tex = static_cast<MockTexture2D*>(rtv->resource_obj->ptr);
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

            case UMESHU_DXVK_OP_D3D11_CTX_CLEAR_DSV: {
                auto* p = static_cast<umeshu_d3d11_ctx_clear_dsv_params_t*>(raw_params);
                if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT)) return E_INVALIDARG;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_IA_SET_INPUT_LAYOUT: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                static_cast<MockContext*>(c->ptr)->input_layout =
                    p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D11_INPUT_LAYOUT) : nullptr;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_IA_SET_VERTEX_BUFFERS: {
                auto* p = static_cast<umeshu_d3d11_ctx_ia_set_vb_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);
                const uint32_t n = std::min(p->num_buffers, 16u);
                for (uint32_t i = 0; i < n && (p->start_slot + i) < 16u; i++) {
                    const uint32_t slot = p->start_slot + i;
                    ctx->vb[slot] = p->buffers[i]
                        ? handles.lookup(p->buffers[i], UMESHU_DXVK_KIND_D3D11_BUFFER)
                        : nullptr;
                    ctx->vb_stride[slot] = p->strides[i];
                    ctx->vb_offset[slot] = p->offsets[i];
                }
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_IA_SET_INDEX_BUFFER: {
                auto* p = static_cast<umeshu_d3d11_ctx_ia_set_ib_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);
                ctx->ib = p->buffer ? handles.lookup(p->buffer, UMESHU_DXVK_KIND_D3D11_BUFFER) : nullptr;
                ctx->ib_format = p->format;
                ctx->ib_offset = p->offset;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_IA_SET_TOPOLOGY: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_u32_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                static_cast<MockContext*>(c->ptr)->topology = p->value;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_VS_SET_SHADER: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                static_cast<MockContext*>(c->ptr)->vs =
                    p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D11_VERTEX_SHADER) : nullptr;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_PS_SET_SHADER: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                static_cast<MockContext*>(c->ptr)->ps =
                    p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D11_PIXEL_SHADER) : nullptr;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_VS_SET_CBUFFERS:
            case UMESHU_DXVK_OP_D3D11_CTX_PS_SET_CBUFFERS:
            case UMESHU_DXVK_OP_D3D11_CTX_PS_SET_SRVS:
            case UMESHU_DXVK_OP_D3D11_CTX_PS_SET_SAMPLERS:
            case UMESHU_DXVK_OP_D3D11_CTX_RS_SET_STATE:
            case UMESHU_DXVK_OP_D3D11_CTX_RS_SET_SCISSOR_RECTS:
            case UMESHU_DXVK_OP_D3D11_CTX_OM_SET_BLEND_STATE:
            case UMESHU_DXVK_OP_D3D11_CTX_OM_SET_DEPTH_STATE:
            case UMESHU_DXVK_OP_D3D11_CTX_FLUSH:
                return S_OK;

            case UMESHU_DXVK_OP_D3D11_CTX_RS_SET_VIEWPORTS: {
                auto* p = static_cast<umeshu_d3d11_ctx_rs_set_viewports_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);
                ctx->num_viewports = std::min(p->num_viewports, 16u);
                for (uint32_t i = 0; i < ctx->num_viewports; i++) {
                    ctx->viewports[i] = p->viewports[i];
                }
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_OM_SET_RENDER_TARGETS: {
                auto* p = static_cast<umeshu_d3d11_ctx_om_set_rtvs_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);
                ctx->num_rtvs = std::min(p->num_views, 8u);
                for (uint32_t i = 0; i < 8u; i++) {
                    ctx->rtvs[i] = (i < ctx->num_rtvs && p->rtvs[i])
                        ? handles.lookup(p->rtvs[i], UMESHU_DXVK_KIND_D3D11_RTV)
                        : nullptr;
                }
                ctx->dsv = p->dsv ? handles.lookup(p->dsv, UMESHU_DXVK_KIND_D3D11_DSV) : nullptr;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_DRAW: {
                auto* p = static_cast<umeshu_d3d11_ctx_draw_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);
                if (ctx->is_deferred) {
                    ctx->deferred_draws++;
                    return S_OK;
                }
                m_counters.draw.fetch_add(1, std::memory_order_relaxed);
                if (ctx->num_rtvs > 0 && ctx->rtvs[0] && ctx->vb[0] &&
                    ctx->topology == UMESHU_D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
                    auto* rtv = static_cast<MockRtv*>(ctx->rtvs[0]->ptr);
                    auto* tex = static_cast<MockTexture2D*>(rtv->resource_obj->ptr);
                    auto* vb  = static_cast<MockBuffer*>(ctx->vb[0]->ptr);
                    umeshu_d3d11_viewport_t vp = ctx->num_viewports > 0
                        ? ctx->viewports[0]
                        : umeshu_d3d11_viewport_t{0.0f, 0.0f, static_cast<float>(tex->desc.width), static_cast<float>(tex->desc.height), 0.0f, 1.0f};
                    for (uint32_t i = 0; i + 2 < p->count; i += 3) {
                        rasterizeTriangle(tex, vp, vb->data.data(), vb->data.size(),
                                          ctx->vb_stride[0], ctx->vb_offset[0], p->start_location + i);
                    }
                }
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_DRAW_INDEXED: {
                auto* p = static_cast<umeshu_d3d11_ctx_draw_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                m_counters.draw.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_SURFACE_MAP:
            case UMESHU_DXVK_OP_D3D11_CTX_MAP: {
                auto* p = static_cast<umeshu_d3d11_ctx_map_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                auto r = handles.lookup(p->resource);
                if (!c || !r) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);

                if (opcode == UMESHU_DXVK_OP_DXGI_SURFACE_MAP) {
                    if (r->kind != UMESHU_DXVK_KIND_D3D11_TEXTURE2D || p->subresource) return E_INVALIDARG;
                    auto* tex = static_cast<MockTexture2D*>(r->ptr);
                    if (tex->dc_outstanding ||
                        (isReadMap(p->map_type) && !(tex->desc.cpu_access_flags & UMESHU_D3D11_CPU_ACCESS_READ)) ||
                        (isWriteMap(p->map_type) && !(tex->desc.cpu_access_flags & UMESHU_D3D11_CPU_ACCESS_WRITE)))
                        return DXGI_ERROR_INVALID_CALL;
                }
                void* host_ptr = nullptr;
                uint64_t byte_size = 0;
                uint32_t row_pitch = 0;
                uint32_t depth_pitch = 0;
                if (r->kind == UMESHU_DXVK_KIND_D3D11_BUFFER) {
                    auto* b = static_cast<MockBuffer*>(r->ptr);
                    host_ptr = b->data.data();
                    byte_size = b->data.size();
                    row_pitch = static_cast<uint32_t>(byte_size);
                    depth_pitch = static_cast<uint32_t>(byte_size);
                } else if (r->kind == UMESHU_DXVK_KIND_D3D11_TEXTURE2D) {
                    auto* t = static_cast<MockTexture2D*>(r->ptr);
                    host_ptr = t->pixels.data();
                    byte_size = t->pixels.size();
                    row_pitch = t->row_pitch;
                    depth_pitch = static_cast<uint32_t>(byte_size);
                } else {
                    return E_INVALIDARG;
                }

                p->required_bytes = byte_size;
                p->row_pitch = row_pitch;
                p->depth_pitch = depth_pitch;

                uint64_t encoded_direct = 0;
                const bool fits_direct = !p->force_bounce &&
                    umeshu::guest::encodeHostSpan32(bridge_ctx, host_ptr, byte_size, &encoded_direct);
                if (fits_direct) {
                    p->direct_ptr = encoded_direct;
                    p->used_bounce = 0;
                    std::lock_guard<std::mutex> lock(ctx->map_mutex);
                    ActiveMap entry{};
                    entry.owner_ref = r;
                    entry.host_ptr = host_ptr;
                    entry.byte_size = byte_size;
                    entry.instance_id = bridge_ctx.layout.instance_id;
                    entry.generation = bridge_ctx.layout.generation;
                    entry.map_type = p->map_type;
                    entry.used_bounce = false;
                    entry.has_live_owner = bridge_ctx.has_live_owner;
                    ctx->active_maps[mapKey(p->resource, p->subresource)] = std::move(entry);
                    m_counters.map_direct.fetch_add(1, std::memory_order_relaxed);
                    return S_OK;
                }

                if (p->bounce_ptr == 0 || p->bounce_capacity < byte_size) {
                    p->direct_ptr = 0;
                    p->used_bounce = 1;
                    return E_OUTOFMEMORY;
                }

                void* guest_dst = nullptr;
                if (!umeshu::guest::decodeGuestSpan(bridge_ctx, p->bounce_ptr, p->bounce_capacity, true, &guest_dst)) {
                    p->direct_ptr = 0;
                    p->used_bounce = 1;
                    return E_INVALIDARG;
                }
                if (isReadMap(p->map_type) && byte_size > 0) {
                    std::memcpy(guest_dst, host_ptr, static_cast<size_t>(byte_size));
                }
                p->direct_ptr = 0;
                p->used_bounce = 1;
                {
                    std::lock_guard<std::mutex> lock(ctx->map_mutex);
                    ActiveMap entry{};
                    entry.owner_ref = r;
                    entry.host_ptr = host_ptr;
                    entry.bounce_host = guest_dst;
                    entry.bounce_ptr = p->bounce_ptr;
                    entry.byte_size = byte_size;
                    entry.instance_id = bridge_ctx.layout.instance_id;
                    entry.generation = bridge_ctx.layout.generation;
                    entry.map_type = p->map_type;
                    entry.used_bounce = true;
                    entry.has_live_owner = bridge_ctx.has_live_owner;
                    ctx->active_maps[mapKey(p->resource, p->subresource)] = std::move(entry);
                }
                m_counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            case UMESHU_DXVK_OP_DXGI_SURFACE_UNMAP:
            case UMESHU_DXVK_OP_D3D11_CTX_UNMAP: {
                auto* p = static_cast<umeshu_d3d11_ctx_unmap_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);
                ActiveMap am{};
                bool found = false;
                {
                    std::lock_guard<std::mutex> lock(ctx->map_mutex);
                    auto it = ctx->active_maps.find(mapKey(p->resource, p->subresource));
                    if (opcode == UMESHU_DXVK_OP_DXGI_SURFACE_UNMAP && it == ctx->active_maps.end())
                        return DXGI_ERROR_INVALID_CALL;
                    if (it != ctx->active_maps.end()) {
                        am = std::move(it->second);
                        found = true;
                        ctx->active_maps.erase(it);
                    }
                }
                if (found && !umeshu::guest::checkLiveInstance(
                        bridge_ctx, am.instance_id, am.generation, am.has_live_owner)) {
                    return E_INVALIDARG;
                }
                if (found && am.used_bounce && isWriteMap(am.map_type) && am.bounce_host && am.byte_size > 0) {
                    std::memcpy(am.host_ptr, am.bounce_host, static_cast<size_t>(am.byte_size));
                }
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_UPDATE_SUBRESOURCE: {
                auto* p = static_cast<umeshu_d3d11_ctx_update_subresource_params_t*>(raw_params);
                auto r = handles.lookup(p->dst_resource);
                if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT) || !r || p->src_data_ptr == 0) {
                    return E_INVALIDARG;
                }
                if (r->kind == UMESHU_DXVK_KIND_D3D11_BUFFER) {
                    auto* b = static_cast<MockBuffer*>(r->ptr);
                    const void* src_host = nullptr;
                    if (!umeshu::guest::decodeGuestSpanConst(bridge_ctx, p->src_data_ptr, b->data.size(), &src_host)) {
                        return E_INVALIDARG;
                    }
                    std::memcpy(b->data.data(), src_host, b->data.size());
                    return S_OK;
                }
                if (r->kind == UMESHU_DXVK_KIND_D3D11_TEXTURE2D) {
                    auto* t = static_cast<MockTexture2D*>(r->ptr);
                    const uint32_t sp = p->src_row_pitch ? p->src_row_pitch : t->row_pitch;
                    uint64_t upload_bytes = 0;
                    const void* src_host = nullptr;
                    if (!umeshu::guest::computeDxgiSubresourceUploadSpan(
                            t->desc.format, t->desc.width, t->desc.height, 1u, sp, 0u, &upload_bytes) ||
                        !umeshu::guest::decodeGuestSpanConst(bridge_ctx, p->src_data_ptr, upload_bytes, &src_host)) {
                        return E_INVALIDARG;
                    }
                    const auto* src = static_cast<const uint8_t*>(src_host);
                    const uint32_t cp = std::min(sp, t->row_pitch);
                    for (uint32_t y = 0; y < t->desc.height; y++) {
                        std::memcpy(t->pixels.data() + static_cast<size_t>(y) * t->row_pitch,
                                    src + static_cast<size_t>(y) * sp, cp);
                    }
                    return S_OK;
                }
                return E_INVALIDARG;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_COPY_RESOURCE: {
                auto* p = static_cast<umeshu_d3d11_ctx_copy_resource_params_t*>(raw_params);
                auto dst = handles.lookup(p->dst_resource);
                auto src = handles.lookup(p->src_resource);
                if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT) || !dst || !src || dst->kind != src->kind) {
                    return E_INVALIDARG;
                }
                if (dst->kind == UMESHU_DXVK_KIND_D3D11_TEXTURE2D) {
                    auto* dt = static_cast<MockTexture2D*>(dst->ptr);
                    auto* st = static_cast<MockTexture2D*>(src->ptr);
                    const uint32_t h = std::min(dt->desc.height, st->desc.height);
                    const uint32_t row = std::min(dt->row_pitch, st->row_pitch);
                    for (uint32_t y = 0; y < h; y++) {
                        std::memcpy(dt->pixels.data() + static_cast<size_t>(y) * dt->row_pitch,
                                    st->pixels.data() + static_cast<size_t>(y) * st->row_pitch, row);
                    }
                    return S_OK;
                }
                if (dst->kind == UMESHU_DXVK_KIND_D3D11_BUFFER) {
                    auto* db = static_cast<MockBuffer*>(dst->ptr);
                    auto* sb = static_cast<MockBuffer*>(src->ptr);
                    const size_t n = std::min(db->data.size(), sb->data.size());
                    std::memcpy(db->data.data(), sb->data.data(), n);
                    return S_OK;
                }
                return E_INVALIDARG;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_COPY_SUBRESOURCE_REGION: {
                auto* p = static_cast<umeshu_d3d11_ctx_copy_region_params_t*>(raw_params);
                auto dst = handles.lookup(p->dst_resource);
                auto src = handles.lookup(p->src_resource);
                if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT) || !dst || !src || dst->kind != src->kind) {
                    return E_INVALIDARG;
                }
                if (dst->kind == UMESHU_DXVK_KIND_D3D11_TEXTURE2D) {
                    auto* dt = static_cast<MockTexture2D*>(dst->ptr);
                    auto* st = static_cast<MockTexture2D*>(src->ptr);
                    const uint32_t sx = p->has_src_box ? p->src_box.left : 0u;
                    const uint32_t sy = p->has_src_box ? p->src_box.top : 0u;
                    const uint32_t sw = p->has_src_box ? (p->src_box.right - p->src_box.left) : st->desc.width;
                    const uint32_t sh = p->has_src_box ? (p->src_box.bottom - p->src_box.top) : st->desc.height;
                    const uint32_t bpp = bytesPerPixel(dt->desc.format);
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

            case UMESHU_DXVK_OP_D3D11_CTX_BEGIN: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto q = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D11_QUERY);
                if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT) || !q) return E_INVALIDARG;
                static_cast<MockQuery*>(q->ptr)->ended = false;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_END: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto q = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D11_QUERY);
                if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT) || !q) return E_INVALIDARG;
                static_cast<MockQuery*>(q->ptr)->ended = true;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_GET_DATA: {
                auto* p = static_cast<umeshu_d3d11_ctx_get_data_params_t*>(raw_params);
                auto q = handles.lookup(p->async_obj, UMESHU_DXVK_KIND_D3D11_QUERY);
                if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT) || !q) return E_INVALIDARG;
                if (p->data_ptr == 0 && p->data_size != 0) return E_INVALIDARG;
                void* dst = nullptr;
                if (p->data_ptr != 0 && p->data_size > 0) {
                    if (!umeshu::guest::decodeGuestSpan(bridge_ctx, p->data_ptr, p->data_size, true, &dst)) {
                        return E_INVALIDARG;
                    }
                }
                auto* mq = static_cast<MockQuery*>(q->ptr);
                if (!mq->ended) return S_FALSE;
                if (dst && p->data_size >= sizeof(uint32_t)) {
                    uint32_t signaled = 1u;
                    std::memcpy(dst, &signaled, sizeof(signaled));
                }
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_CLEAR_STATE: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);
                for (auto& r : ctx->rtvs) r.reset();
                ctx->num_rtvs = 0;
                ctx->dsv.reset();
                for (auto& b : ctx->vb) b.reset();
                ctx->ib.reset();
                ctx->input_layout.reset();
                ctx->vs.reset();
                ctx->ps.reset();
                ctx->num_viewports = 0;
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_FINISH_CMDLIST: {
                auto* p = static_cast<umeshu_d3d11_ctx_finish_cmdlist_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);
                if (!ctx->is_deferred) return DXGI_ERROR_INVALID_CALL;
                auto* cl = new MockCommandList();
                cl->draw_calls = ctx->deferred_draws;
                ctx->deferred_draws = 0;
                p->out_command_list = handles.insert(
                    UMESHU_DXVK_KIND_D3D11_COMMAND_LIST, cl,
                    [](void* ptr) { delete static_cast<MockCommandList*>(ptr); });
                return p->out_command_list ? S_OK : E_OUTOFMEMORY;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_EXECUTE_CMDLIST: {
                auto* p = static_cast<umeshu_d3d11_ctx_execute_cmdlist_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                auto cl = handles.lookup(p->command_list, UMESHU_DXVK_KIND_D3D11_COMMAND_LIST);
                if (!c || !cl) return E_INVALIDARG;
                m_counters.draw.fetch_add(static_cast<MockCommandList*>(cl->ptr)->draw_calls, std::memory_order_relaxed);
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_DRAW_INSTANCED:
            case UMESHU_DXVK_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED: {
                auto* p = static_cast<umeshu_d3d11_ctx_draw_instanced_params_t*>(raw_params);
                auto c = handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT);
                if (!c) return E_INVALIDARG;
                auto* ctx = static_cast<MockContext*>(c->ptr);
                if (ctx->is_deferred) ctx->deferred_draws++;
                else m_counters.draw.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            case UMESHU_DXVK_OP_D3D11_CTX_VS_SET_SRVS:
            case UMESHU_DXVK_OP_D3D11_CTX_VS_SET_SAMPLERS:
            case UMESHU_DXVK_OP_D3D11_CTX_GS_SET_SHADER:
            case UMESHU_DXVK_OP_D3D11_CTX_GS_SET_CBUFFERS:
            case UMESHU_DXVK_OP_D3D11_CTX_GS_SET_SRVS:
            case UMESHU_DXVK_OP_D3D11_CTX_GS_SET_SAMPLERS:
            case UMESHU_DXVK_OP_D3D11_CTX_HS_SET_SHADER:
            case UMESHU_DXVK_OP_D3D11_CTX_HS_SET_CBUFFERS:
            case UMESHU_DXVK_OP_D3D11_CTX_HS_SET_SRVS:
            case UMESHU_DXVK_OP_D3D11_CTX_HS_SET_SAMPLERS:
            case UMESHU_DXVK_OP_D3D11_CTX_DS_SET_SHADER:
            case UMESHU_DXVK_OP_D3D11_CTX_DS_SET_CBUFFERS:
            case UMESHU_DXVK_OP_D3D11_CTX_DS_SET_SRVS:
            case UMESHU_DXVK_OP_D3D11_CTX_DS_SET_SAMPLERS:
            case UMESHU_DXVK_OP_D3D11_CTX_CS_SET_SHADER:
            case UMESHU_DXVK_OP_D3D11_CTX_CS_SET_CBUFFERS:
            case UMESHU_DXVK_OP_D3D11_CTX_CS_SET_SRVS:
            case UMESHU_DXVK_OP_D3D11_CTX_CS_SET_SAMPLERS:
            case UMESHU_DXVK_OP_D3D11_CTX_CS_SET_UAVS:
            case UMESHU_DXVK_OP_D3D11_CTX_DISPATCH:
            case UMESHU_DXVK_OP_D3D11_CTX_DISPATCH_INDIRECT:
            case UMESHU_DXVK_OP_D3D11_CTX_DRAW_INSTANCED_INDIRECT:
            case UMESHU_DXVK_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED_INDIRECT:
            case UMESHU_DXVK_OP_D3D11_CTX_GENERATE_MIPS:
            case UMESHU_DXVK_OP_D3D11_CTX_RESOLVE_SUBRESOURCE:
            case UMESHU_DXVK_OP_D3D11_CTX_OM_SET_RTVS_AND_UAVS:
            case UMESHU_DXVK_OP_D3D11_CTX_CLEAR_UAV_UINT:
            case UMESHU_DXVK_OP_D3D11_CTX_CLEAR_UAV_FLOAT:
            case UMESHU_DXVK_OP_D3D11_CTX_SET_RESOURCE_MIN_LOD: {
                auto* p = static_cast<umeshu_d3d11_ctx_set_handle_params_t*>(raw_params);
                if (!handles.lookup(p->context, UMESHU_DXVK_KIND_D3D11_CONTEXT)) return E_INVALIDARG;
                return S_OK;
            }

            default:
                return E_NOTIMPL;
        }
    }

private:
    std::mutex m_shared_mutex;
    uint32_t m_next_shared_token = 0x40000001u;
    std::unordered_map<void*, uint64_t> m_shared_by_ptr;
    std::unordered_map<uint64_t, std::weak_ptr<BackendObject>> m_shared_by_token;
};

} // namespace

bool mockGetSwapChainInfo(
    HandleTable& handles,
    umeshu_dxvk_handle_t swapchain_handle,
    uint32_t* out_width,
    uint32_t* out_height,
    uint32_t* out_format)
{
    auto obj = handles.lookup(swapchain_handle, UMESHU_DXVK_KIND_DXGI_SWAPCHAIN);
    if (!obj) return false;
    auto* sc = static_cast<MockSwapChain*>(obj->ptr);
    if (out_width)  *out_width  = sc->desc.buffer_desc.width  ? sc->desc.buffer_desc.width  : 64u;
    if (out_height) *out_height = sc->desc.buffer_desc.height ? sc->desc.buffer_desc.height : 64u;
    if (out_format) *out_format = sc->desc.buffer_desc.format ? sc->desc.buffer_desc.format : UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
    return true;
}

std::unique_ptr<NativeBackend> createMockBackend() {
    return std::make_unique<MockNativeBackend>();
}

} // namespace umeshu::dxvk_native
