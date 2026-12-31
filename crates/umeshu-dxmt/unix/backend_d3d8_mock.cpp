#include "backend_iface.hpp"
#include "present.hpp"
#include "umeshu_dxmt_d3d8_abi.h"
#include "umeshu_dxmt_d3d8_defs.h"
#include "d3d_raster.hpp"

#include "d3d_fixed_function.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace umeshu::dxmt_native {

namespace {

uint32_t d3d8Bpp(uint32_t fmt) {
    switch (fmt) {
        case UMESHU_D3D8_FMT_A8:
            return 1u;
        case UMESHU_D3D8_FMT_R5G6B5:
        case UMESHU_D3D8_FMT_X1R5G5B5:
        case UMESHU_D3D8_FMT_A1R5G5B5:
        case UMESHU_D3D8_FMT_A4R4G4B4:
        case UMESHU_D3D8_FMT_D16_LOCKABLE:
        case UMESHU_D3D8_FMT_D16:
        case UMESHU_D3D8_FMT_D15S1:
            return 2u;
        case UMESHU_D3D8_FMT_R8G8B8:
            return 3u;
        default:
            return 4u;
    }
}

uint8_t clampByte(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return static_cast<uint8_t>(std::lround(v));
}

float edgeFunc(float ax, float ay, float bx, float by, float cx, float cy) {
    return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
}

umeshu_d3d8_matrix_t identityMatrix() {
    umeshu_d3d8_matrix_t m{};
    m.m[0] = 1.0f;
    m.m[5] = 1.0f;
    m.m[10] = 1.0f;
    m.m[15] = 1.0f;
    return m;
}

umeshu_d3d8_matrix_t mulMatrix(const umeshu_d3d8_matrix_t& a, const umeshu_d3d8_matrix_t& b) {
    umeshu_d3d8_matrix_t r{};
    for (int row = 0; row < 4; row++) {
        for (int col = 0; col < 4; col++) {
            float sum = 0.0f;
            for (int k = 0; k < 4; k++) {
                sum += a.m[row * 4 + k] * b.m[k * 4 + col];
            }
            r.m[row * 4 + col] = sum;
        }
    }
    return r;
}

void fillMockCaps(uint32_t adapter, uint32_t dev_type, umeshu_d3d8_caps_t& c) {
    std::memset(&c, 0, sizeof(c));
    c.device_type = dev_type ? dev_type : UMESHU_D3D8_DEVTYPE_HAL;
    c.adapter_ordinal = adapter;
    c.caps = 0x00020000u;
    c.caps2 = 0x30080000u;
    c.presentation_intervals = UMESHU_D3D8_PRESENT_INTERVAL_ONE | UMESHU_D3D8_PRESENT_INTERVAL_IMMEDIATE;
    c.dev_caps = 0x0019AE50u;
    c.primitive_misc_caps = 0x000008F2u;
    c.raster_caps = 0x00422011u;
    c.z_cmp_caps = 0xFFu;
    c.src_blend_caps = 0x1FFFu;
    c.dest_blend_caps = 0x1FFFu;
    c.alpha_cmp_caps = 0xFFu;
    c.shade_caps = 0x00084208u;
    c.texture_caps = 0x00004C05u;
    c.texture_filter_caps = 0x03030700u;
    c.cube_texture_filter_caps = 0x03030700u;
    c.volume_texture_filter_caps = 0x03030700u;
    c.texture_address_caps = 0x3Fu;
    c.volume_texture_address_caps = 0x3Fu;
    c.line_caps = 0x1Fu;
    c.max_texture_width = 4096u;
    c.max_texture_height = 4096u;
    c.max_volume_extent = 512u;
    c.max_texture_repeat = 8192u;
    c.max_texture_aspect_ratio = 4096u;
    c.max_anisotropy = 16u;
    c.max_vertex_w = 1e10f;
    c.guard_band_left = -8192.0f;
    c.guard_band_top = -8192.0f;
    c.guard_band_right = 8192.0f;
    c.guard_band_bottom = 8192.0f;
    c.stencil_caps = 0xFFu;
    c.fvf_caps = 0x00180008u;
    c.texture_op_caps = 0x03FFFFFFu;
    c.max_texture_blend_stages = 8u;
    c.max_simultaneous_textures = 8u;
    c.vertex_processing_caps = 0x0000003Bu;
    c.max_active_lights = 8u;
    c.max_user_clip_planes = 6u;
    c.max_vertex_blend_matrices = 4u;
    c.max_vertex_blend_matrix_index = 0u;
    c.max_point_size = 64.0f;
    c.max_primitive_count = 0x00FFFFFFu;
    c.max_vertex_index = 0x00FFFFFFu;
    c.max_streams = 16u;
    c.max_stream_stride = 256u;
    c.vertex_shader_version = UMESHU_D3D8_VS_VERSION(1, 1);
    c.max_vertex_shader_const = 96u;
    c.pixel_shader_version = UMESHU_D3D8_PS_VERSION(1, 4);
    c.max_pixel_shader_value = 1.0f;
}

struct MockD3D8Interface {
    uint32_t sdk_version = UMESHU_D3D8_SDK_VERSION;
};

struct MockD3D8Surface {
    umeshu_d3d8_surface_desc_t desc{};
    uint32_t pitch = 0;
    std::vector<uint8_t> pixels;

    void allocate(uint32_t w, uint32_t h, uint32_t fmt, uint32_t usage, uint32_t pool, uint32_t ms) {
        desc.width = w ? w : 1u;
        desc.height = h ? h : 1u;
        desc.format = fmt ? fmt : UMESHU_D3D8_FMT_A8R8G8B8;
        desc.type = UMESHU_D3D8_RTYPE_SURFACE;
        desc.usage = usage;
        desc.pool = pool;
        desc.multi_sample_type = ms;
        pitch = desc.width * d3d8Bpp(desc.format);
        desc.size = pitch * desc.height;
        pixels.assign(desc.size, 0u);
    }
};

struct MockD3D8Texture {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t format = UMESHU_D3D8_FMT_A8R8G8B8;
    uint32_t usage = 0;
    uint32_t pool = UMESHU_D3D8_POOL_DEFAULT;
    bool full_dirty = true;
    std::vector<umeshu_d3d8_rect_t> dirty_rects;
    std::vector<std::shared_ptr<MockD3D8Surface>> levels;
};

struct MockD3D8Buffer {
    umeshu_d3d8_buffer_desc_t desc{};
    std::vector<uint8_t> data;
};

struct MockD3D8SwapChain {
    uint64_t h_focus_window = 0;
    std::shared_ptr<void> window;
    umeshu_d3d_dirty_region_t last_dirty{};
    umeshu_d3d8_present_params_t pp{};
    std::shared_ptr<MockD3D8Surface> backbuffer;
};

struct MockD3D8StateBlock {
    uint32_t type = UMESHU_D3D8_SBT_ALL;
    std::unordered_map<uint32_t, uint32_t> render_states;
    std::unordered_map<uint64_t, uint32_t> tss;
    std::unordered_map<uint32_t, umeshu_d3d8_matrix_t> transforms;
    uint32_t vertex_shader = 0;
    uint32_t pixel_shader = 0;
    umeshu_d3d8_viewport_t viewport{};
    bool has_viewport = false;
    bool has_vs = false;
    bool has_ps = false;
};

struct MockD3D8Device {
    std::shared_ptr<void> window;
    umeshu_d3d_dirty_region_t last_dirty{};
    std::vector<uint8_t> front;
    MockColorState color;
    MockClipState clip;
    std::shared_ptr<MockD3D8Interface> parent_d3d;
    uint32_t adapter_ordinal = 0;
    uint32_t device_type = UMESHU_D3D8_DEVTYPE_HAL;
    uint64_t h_focus_window = 0;
    uint32_t behavior_flags = 0;
    umeshu_d3d8_present_params_t pp{};

    std::shared_ptr<MockD3D8Surface> backbuffer;
    std::shared_ptr<MockD3D8Surface> current_rt;
    std::shared_ptr<MockD3D8Surface> current_ds;

    umeshu_d3d8_viewport_t viewport{};
    std::unordered_map<uint32_t, umeshu_d3d8_matrix_t> transforms;
    std::unordered_map<uint32_t, uint32_t> render_states;
    std::unordered_map<uint64_t, uint32_t> tss;
    umeshu_d3d8_material_t material{};
    std::unordered_map<uint32_t, umeshu_d3d8_light_t> lights;
    std::unordered_map<uint32_t, uint32_t> light_enabled;

    std::shared_ptr<MockD3D8Texture> bound_textures[8];
    struct StreamSlot {
        std::shared_ptr<MockD3D8Buffer> vb;
        uint32_t stride = 0;
    } streams[16];
    std::shared_ptr<MockD3D8Buffer> bound_ib;
    uint32_t base_vertex_index = 0;

    uint32_t current_vs = 0;
    uint32_t current_ps = 0;
    uint32_t next_vs_id = 1;
    uint32_t next_ps_id = 1;
    std::unordered_map<uint32_t, bool> valid_vs;
    std::unordered_map<uint32_t, bool> valid_ps;

    bool in_scene = false;
    bool recording_sb = false;
    MockD3D8StateBlock pending_sb;
    uint32_t next_sb_token = 1;
    std::unordered_map<uint32_t, MockD3D8StateBlock> state_blocks;

    void initDefaultState() {
        front.clear();
        material = {};
        clip = {};
        lights.clear();
        light_enabled.clear();
        tss.clear();
        uint32_t w = pp.back_buffer_width ? pp.back_buffer_width : (pp.client_width ? pp.client_width : 640u);
        uint32_t h = pp.back_buffer_height ? pp.back_buffer_height : (pp.client_height ? pp.client_height : 480u);
        uint32_t fmt = pp.back_buffer_format ? pp.back_buffer_format : UMESHU_D3D8_FMT_A8R8G8B8;
        if (pp.back_buffer_count == 0) pp.back_buffer_count = 1u;
        pp.back_buffer_width = w;
        pp.back_buffer_height = h;
        pp.back_buffer_format = fmt;

        backbuffer = std::make_shared<MockD3D8Surface>();
        backbuffer->allocate(w, h, fmt, UMESHU_D3D8_USAGE_RENDERTARGET, UMESHU_D3D8_POOL_DEFAULT, pp.multi_sample_type);
        current_rt = backbuffer;

        if (pp.enable_auto_depth_stencil) {
            current_ds = std::make_shared<MockD3D8Surface>();
            current_ds->allocate(w, h,
                pp.auto_depth_stencil_format ? pp.auto_depth_stencil_format : UMESHU_D3D8_FMT_D24S8,
                UMESHU_D3D8_USAGE_DEPTHSTENCIL, UMESHU_D3D8_POOL_DEFAULT, pp.multi_sample_type);
        } else {
            current_ds.reset();
        }

        viewport = { 0u, 0u, w, h, 0.0f, 1.0f };
        transforms[UMESHU_D3D8_TS_WORLD] = identityMatrix();
        transforms[UMESHU_D3D8_TS_VIEW] = identityMatrix();
        transforms[UMESHU_D3D8_TS_PROJECTION] = identityMatrix();

        render_states[UMESHU_D3D8_RS_ZENABLE] = pp.enable_auto_depth_stencil ? 1u : 0u;
        render_states[UMESHU_D3D8_RS_CULLMODE] = UMESHU_D3D8_CULL_CCW;
        render_states[UMESHU_D3D8_RS_LIGHTING] = 1u;
        render_states[UMESHU_D3D8_RS_ALPHABLENDENABLE] = 0u;
        render_states[UMESHU_D3D8_RS_ZWRITEENABLE] = 1u;
    }

    void captureStateBlock(MockD3D8StateBlock& sb) const {
        if (sb.type == UMESHU_D3D8_SBT_ALL || sb.type == UMESHU_D3D8_SBT_PIXELSTATE || sb.type == UMESHU_D3D8_SBT_VERTEXSTATE) {
            sb.render_states = render_states;
            sb.tss = tss;
        }
        if (sb.type == UMESHU_D3D8_SBT_ALL || sb.type == UMESHU_D3D8_SBT_VERTEXSTATE) {
            sb.transforms = transforms;
            sb.vertex_shader = current_vs;
            sb.has_vs = true;
            sb.viewport = viewport;
            sb.has_viewport = true;
        }
        if (sb.type == UMESHU_D3D8_SBT_ALL || sb.type == UMESHU_D3D8_SBT_PIXELSTATE) {
            sb.pixel_shader = current_ps;
            sb.has_ps = true;
        }
    }

    void applyStateBlock(const MockD3D8StateBlock& sb) {
        for (const auto& kv : sb.render_states) render_states[kv.first] = kv.second;
        for (const auto& kv : sb.tss) tss[kv.first] = kv.second;
        for (const auto& kv : sb.transforms) transforms[kv.first] = kv.second;
        if (sb.has_vs) current_vs = sb.vertex_shader;
        if (sb.has_ps) current_ps = sb.pixel_shader;
        if (sb.has_viewport) viewport = sb.viewport;
    }
};

/* Reference-counted handle wrappers so HandleTable owns lightweight holders without leaks. */
template <typename T>
struct SharedHolder {
    std::shared_ptr<T> ptr;
};

template <typename T>
umeshu_dxmt_handle_t insertShared(HandleTable& handles, uint32_t kind, std::shared_ptr<T> sp) {
    if (!sp) return UMESHU_DXMT_HANDLE_INVALID;
    auto* holder = new SharedHolder<T>{ std::move(sp) };
    return handles.insert(kind, holder, [](void* p) { delete static_cast<SharedHolder<T>*>(p); });
}

template <typename T>
std::shared_ptr<T> lookupShared(const HandleTable& handles, umeshu_dxmt_handle_t h, uint32_t kind) {
    auto obj = handles.lookup(h, kind);
    if (!obj) return nullptr;
    return static_cast<SharedHolder<T>*>(obj->ptr)->ptr;
}

uint64_t tssKey(uint32_t stage, uint32_t type) {
    return (static_cast<uint64_t>(stage) << 32) | type;
}

struct MockRectLock {
    uint8_t* base_ptr = nullptr;
    uint64_t bounce_ptr = 0;
    uint32_t pitch = 0;
    uint32_t row_bytes = 0;
    uint32_t rows = 0;
    uint32_t flags = 0;
    bool     used_bounce = false;
};

struct MockBufLock {
    uint8_t* base_ptr = nullptr;
    uint64_t bounce_ptr = 0;
    uint64_t byte_size = 0;
    uint32_t flags = 0;
    bool     used_bounce = false;
};

struct MockD3D8LockState {
    std::mutex mutex;
    std::unordered_map<uint64_t, MockRectLock> rect_locks;
    std::unordered_map<uint64_t, MockBufLock>  buf_locks;
};

MockD3D8LockState& mockLockState() {
    static MockD3D8LockState st;
    return st;
}

uint64_t mockRectKey(umeshu_dxmt_handle_t h, uint32_t level) {
    return (h * 0x9E3779B97F4A7C15ULL) ^ (static_cast<uint64_t>(level) << 17);
}

void copyRectStrided(uint8_t* dst, const uint8_t* src, uint32_t pitch, uint32_t row_bytes, uint32_t rows) {
    const uint32_t w = std::min(row_bytes, pitch);
    for (uint32_t y = 0; y < rows; y++) {
        std::memcpy(dst + static_cast<size_t>(y) * pitch,
                    src + static_cast<size_t>(y) * pitch, w);
    }
}

HRESULT mockLockSurface(
    umeshu_d3d8_lock_rect_params_t* p,
    const std::shared_ptr<MockD3D8Surface>& surf,
    BackendCounters& counters)
{
    if (!surf) return E_INVALIDARG;
    const uint32_t bpp = d3d8Bpp(surf->desc.format);
    int32_t left = 0, top = 0;
    uint32_t region_w = surf->desc.width;
    uint32_t region_h = surf->desc.height;
    if (p->has_rect) {
        left = std::max<int32_t>(0, std::min<int32_t>(p->rect.left, static_cast<int32_t>(surf->desc.width)));
        top  = std::max<int32_t>(0, std::min<int32_t>(p->rect.top, static_cast<int32_t>(surf->desc.height)));
        int32_t right = std::max<int32_t>(left, std::min<int32_t>(p->rect.right, static_cast<int32_t>(surf->desc.width)));
        int32_t bottom = std::max<int32_t>(top, std::min<int32_t>(p->rect.bottom, static_cast<int32_t>(surf->desc.height)));
        region_w = static_cast<uint32_t>(right - left);
        region_h = static_cast<uint32_t>(bottom - top);
    }

    const uint32_t pitch = surf->pitch;
    const uint32_t row_bytes = region_w * bpp;
    const uint64_t required = static_cast<uint64_t>(pitch) * region_h;
    uint8_t* base = surf->pixels.data() + static_cast<size_t>(top) * pitch + static_cast<size_t>(left) * bpp;

    p->pitch = static_cast<int32_t>(pitch);
    p->required_bytes = required;

    const uintptr_t va = reinterpret_cast<uintptr_t>(base);
    const bool fits_32bit = fitsGuestAddress(va, p->required_bytes) && !p->force_bounce;
    if (fits_32bit) {
        p->direct_ptr = static_cast<uint64_t>(va);
        p->used_bounce = 0;
        {
            std::lock_guard<std::mutex> lock(mockLockState().mutex);
            mockLockState().rect_locks[mockRectKey(p->object, p->level)] =
                MockRectLock{base, 0, pitch, row_bytes, region_h, p->flags, false};
        }
        counters.map_direct.fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }

    if (p->bounce_ptr == 0 || p->bounce_capacity < required) {
        p->direct_ptr = 0;
        p->used_bounce = 1;
        return E_OUTOFMEMORY;
    }

    auto* guest_dst = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(p->bounce_ptr));
    if ((p->flags & UMESHU_D3D8_LOCK_DISCARD) == 0 && region_h > 0 && row_bytes > 0) {
        copyRectStrided(guest_dst, base, pitch, row_bytes, region_h);
    }
    p->direct_ptr = 0;
    p->used_bounce = 1;
    {
        std::lock_guard<std::mutex> lock(mockLockState().mutex);
        mockLockState().rect_locks[mockRectKey(p->object, p->level)] =
            MockRectLock{base, p->bounce_ptr, pitch, row_bytes, region_h, p->flags, true};
    }
    counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

void mockUnlockSurface(umeshu_dxmt_handle_t obj, uint32_t level) {
    std::lock_guard<std::mutex> lock(mockLockState().mutex);
    auto it = mockLockState().rect_locks.find(mockRectKey(obj, level));
    if (it != mockLockState().rect_locks.end()) {
        const MockRectLock al = it->second;
        if (al.used_bounce && (al.flags & UMESHU_D3D8_LOCK_READONLY) == 0 &&
            al.bounce_ptr != 0 && al.base_ptr && al.rows > 0 && al.row_bytes > 0) {
            const auto* guest_src = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(al.bounce_ptr));
            copyRectStrided(al.base_ptr, guest_src, al.pitch, al.row_bytes, al.rows);
        }
        mockLockState().rect_locks.erase(it);
    }
}

struct FfVertex {
    float sx, sy;
    float r, g, b, a;
};

bool decodeVertex(
    const MockD3D8Device& dev,
    const uint8_t* vdata,
    size_t vbytes,
    uint32_t stride,
    uint32_t index,
    const umeshu_d3d8_matrix_t& mvp,
    FfVertex& out)
{
    const size_t base = static_cast<size_t>(index) * stride;
    if (!vdata || stride < 12 || base + 12 > vbytes) return false;

    const uint32_t fvf = (dev.current_vs & UMESHU_D3D8_FVF_RESERVED0) ? 0u : dev.current_vs;
    const bool is_xyzrhw = (fvf & UMESHU_D3D8_FVF_POSITION_MASK) == UMESHU_D3D8_FVF_XYZRHW;

    float pos[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    size_t off = 0;
    if (is_xyzrhw && base + 16 <= vbytes) {
        std::memcpy(pos, vdata + base, 16);
        off = 16;
    } else {
        std::memcpy(pos, vdata + base, 12);
        off = 12;
    }
    if (fvf & UMESHU_D3D8_FVF_NORMAL) off += 12;
    if (fvf & UMESHU_D3D8_FVF_PSIZE)  off += 4;

    uint32_t diffuse = 0xFFFFFFFFu;
    if ((fvf & UMESHU_D3D8_FVF_DIFFUSE) && off + 4 <= stride && base + off + 4 <= vbytes) {
        std::memcpy(&diffuse, vdata + base + off, 4);
    } else if (fvf == 0 && stride >= 16 && base + 16 <= vbytes) {
        std::memcpy(&diffuse, vdata + base + (stride >= 20 ? 16 : 12), 4);
    }

    if (is_xyzrhw) {
        out.sx = pos[0];
        out.sy = pos[1];
    } else {
        const float cx = pos[0] * mvp.m[0] + pos[1] * mvp.m[4] + pos[2] * mvp.m[8]  + mvp.m[12];
        const float cy = pos[0] * mvp.m[1] + pos[1] * mvp.m[5] + pos[2] * mvp.m[9]  + mvp.m[13];
        const float cw = pos[0] * mvp.m[3] + pos[1] * mvp.m[7] + pos[2] * mvp.m[11] + mvp.m[15];
        const float inv_w = (std::fabs(cw) > 1e-6f) ? (1.0f / cw) : 1.0f;
        const float ndc_x = cx * inv_w;
        const float ndc_y = cy * inv_w;
        const float vp_w = dev.viewport.width ? static_cast<float>(dev.viewport.width)
                                              : static_cast<float>(dev.current_rt->desc.width);
        const float vp_h = dev.viewport.height ? static_cast<float>(dev.viewport.height)
                                               : static_cast<float>(dev.current_rt->desc.height);
        out.sx = static_cast<float>(dev.viewport.x) + (ndc_x * 0.5f + 0.5f) * vp_w;
        out.sy = static_cast<float>(dev.viewport.y) + (0.5f - ndc_y * 0.5f) * vp_h;
    }

    out.b = static_cast<float>((diffuse >> 0) & 0xFFu);
    out.g = static_cast<float>((diffuse >> 8) & 0xFFu);
    out.r = static_cast<float>((diffuse >> 16) & 0xFFu);
    out.a = static_cast<float>((diffuse >> 24) & 0xFFu);
    return true;
}

void rasterizeOneTriangle(MockD3D8Surface* rt, const FfVertex& v0, const FfVertex& v1, const FfVertex& v2) {
    if (!rt || d3d8Bpp(rt->desc.format) != 4u) return;

    float area = edgeFunc(v0.sx, v0.sy, v1.sx, v1.sy, v2.sx, v2.sy);
    if (std::fabs(area) < 1e-6f) return;
    const bool flip = area < 0.0f;
    if (flip) area = -area;

    const int min_x = std::max(0, static_cast<int>(std::floor(std::min({v0.sx, v1.sx, v2.sx}))));
    const int max_x = std::min(static_cast<int>(rt->desc.width) - 1,
                               static_cast<int>(std::ceil(std::max({v0.sx, v1.sx, v2.sx}))));
    const int min_y = std::max(0, static_cast<int>(std::floor(std::min({v0.sy, v1.sy, v2.sy}))));
    const int max_y = std::min(static_cast<int>(rt->desc.height) - 1,
                               static_cast<int>(std::ceil(std::max({v0.sy, v1.sy, v2.sy}))));

    const bool force_opaque = (rt->desc.format == UMESHU_D3D8_FMT_X8R8G8B8);
    for (int y = min_y; y <= max_y; y++) {
        for (int x = min_x; x <= max_x; x++) {
            const float px = static_cast<float>(x) + 0.5f;
            const float py = static_cast<float>(y) + 0.5f;
            float w0 = edgeFunc(v1.sx, v1.sy, v2.sx, v2.sy, px, py);
            float w1 = edgeFunc(v2.sx, v2.sy, v0.sx, v0.sy, px, py);
            float w2 = edgeFunc(v0.sx, v0.sy, v1.sx, v1.sy, px, py);
            if (flip) { w0 = -w0; w1 = -w1; w2 = -w2; }
            if (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) {
                const float inv = 1.0f / area;
                const float l0 = w0 * inv;
                const float l1 = w1 * inv;
                const float l2 = w2 * inv;
                uint8_t* dst = rt->pixels.data() + static_cast<size_t>(y) * rt->pitch + static_cast<size_t>(x) * 4u;
                /* D3DFMT_A8R8G8B8 / X8R8G8B8 memory layout (little-endian BGRA) */
                dst[0] = clampByte(l0 * v0.b + l1 * v1.b + l2 * v2.b);
                dst[1] = clampByte(l0 * v0.g + l1 * v1.g + l2 * v2.g);
                dst[2] = clampByte(l0 * v0.r + l1 * v1.r + l2 * v2.r);
                dst[3] = force_opaque ? 0xFFu : clampByte(l0 * v0.a + l1 * v1.a + l2 * v2.a);
            }
        }
    }
}

RenderTarget colorTarget(MockD3D8Surface& rt) {
    return target(rt, rt.pitch, true);
}

void rasterizePrimitives(Renderer* renderer,
    const MockD3D8Device& dev,
    uint32_t prim_type,
    uint32_t prim_count,
    const uint8_t* vdata,
    size_t vbytes,
    uint32_t stride,
    uint32_t start_vertex,
    const uint8_t* idata,
    size_t ibytes,
    uint32_t idx_fmt,
    uint32_t start_index,
    uint32_t base_vertex)
{
    if (!dev.current_rt || !vdata || stride < 12 || prim_count == 0) return;

    auto it_w = dev.transforms.find(UMESHU_D3D8_TS_WORLD);
    auto it_v = dev.transforms.find(UMESHU_D3D8_TS_VIEW);
    auto it_p = dev.transforms.find(UMESHU_D3D8_TS_PROJECTION);
    const umeshu_d3d8_matrix_t mw = (it_w != dev.transforms.end()) ? it_w->second : identityMatrix();
    const umeshu_d3d8_matrix_t mv = (it_v != dev.transforms.end()) ? it_v->second : identityMatrix();
    const umeshu_d3d8_matrix_t mp = (it_p != dev.transforms.end()) ? it_p->second : identityMatrix();
    const umeshu_d3d8_matrix_t mvp = mulMatrix(mulMatrix(mw, mv), mp);

    auto fetchIndex = [&](uint32_t slot, uint32_t& out_idx) -> bool {
        if (!idata) {
            out_idx = start_vertex + slot;
            return true;
        }
        const uint32_t elem = start_index + slot;
        if (idx_fmt == UMESHU_D3D8_FMT_INDEX32) {
            if (static_cast<size_t>(elem + 1) * 4u > ibytes) return false;
            uint32_t v = 0;
            std::memcpy(&v, idata + static_cast<size_t>(elem) * 4u, 4);
            out_idx = base_vertex + v;
            return true;
        }
        if (static_cast<size_t>(elem + 1) * 2u > ibytes) return false;
        uint16_t v = 0;
        std::memcpy(&v, idata + static_cast<size_t>(elem) * 2u, 2);
        out_idx = base_vertex + v;
        return true;
    };

    TriangleBatch batch(renderer);
    for (uint32_t p = 0; p < prim_count; p++) {
        uint32_t s0 = 0, s1 = 0, s2 = 0;
        if (prim_type == UMESHU_D3D8_PT_TRIANGLELIST) {
            s0 = p * 3u; s1 = p * 3u + 1u; s2 = p * 3u + 2u;
        } else if (prim_type == UMESHU_D3D8_PT_TRIANGLESTRIP) {
            s0 = p; s1 = p + 1u; s2 = p + 2u;
        } else if (prim_type == UMESHU_D3D8_PT_TRIANGLEFAN) {
            s0 = 0u; s1 = p + 1u; s2 = p + 2u;
        } else {
            break;
        }
        uint32_t i0 = 0, i1 = 0, i2 = 0;
        if (!fetchIndex(s0, i0) || !fetchIndex(s1, i1) || !fetchIndex(s2, i2)) break;
        FfVertex v0{}, v1{}, v2{};
        if (decodeVertex(dev, vdata, vbytes, stride, i0, mvp, v0) &&
            decodeVertex(dev, vdata, vbytes, stride, i1, mvp, v1) &&
            decodeVertex(dev, vdata, vbytes, stride, i2, mvp, v2)) {
            if (renderer) {
                for (const auto& v : {v0, v1, v2}) {
                    const float a = dev.current_rt->desc.format == UMESHU_D3D8_FMT_X8R8G8B8 ? 1.f : v.a / 255.f;
                    batch.vertices.push_back({v.sx, v.sy, v.r / 255.f, v.g / 255.f, v.b / 255.f, a});
                }
            } else {
                rasterizeOneTriangle(dev.current_rt.get(), v0, v1, v2);
            }
        }
    }
    batch.submit(colorTarget(*dev.current_rt));
}

} // namespace

int32_t dispatchD3D8State(
    uint32_t opcode,
    void* raw_params,
    HandleTable& handles,
    BackendCounters& counters, Renderer* renderer)
{
    switch (opcode) {
        /* ---------- Direct3DCreate8 & IDirect3D8 ---------- */
        case UMESHU_DXMT_OP_D3D8_CREATE: {
            auto* p = static_cast<umeshu_d3d8_create_params_t*>(raw_params);
            auto d3d = std::make_shared<MockD3D8Interface>();
            d3d->sdk_version = p->sdk_version;
            p->out_d3d8 = insertShared(handles, UMESHU_DXMT_KIND_D3D8_INTERFACE, std::move(d3d));
            return p->out_d3d8 ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_COUNT: {
            auto* p = static_cast<umeshu_d3d8_u32_query_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Interface>(handles, p->object, UMESHU_DXMT_KIND_D3D8_INTERFACE)) return E_INVALIDARG;
            p->out_value = 1u;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_IDENTIFIER: {
            auto* p = static_cast<umeshu_d3d8_adapter_ident_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Interface>(handles, p->d3d8, UMESHU_DXMT_KIND_D3D8_INTERFACE)) return E_INVALIDARG;
            if (p->adapter != 0) return UMESHU_D3DERR_INVALIDCALL;
            std::memset(&p->identifier, 0, sizeof(p->identifier));
            std::strncpy(p->identifier.driver, "umeshu_dxmt_mock.dll", sizeof(p->identifier.driver) - 1);
            std::strncpy(p->identifier.description, renderer ? renderer->name() : "Umeshu DXMT Mock", sizeof(p->identifier.description) - 1);
            p->identifier.driver_version = 0x0001000000000001LL;
            p->identifier.vendor_id = renderer ? 0x106bu : 0x5143u;
            p->identifier.device_id = renderer ? 0u : 0x0740u;
            p->identifier.sub_sys_id = 0x0001u;
            p->identifier.revision = 1u;
            p->identifier.whql_level = (p->flags & UMESHU_D3DENUM_NO_WHQL_LEVEL) ? 0u : 1u;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_MODE_COUNT: {
            auto* p = static_cast<umeshu_d3d8_u32_query_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Interface>(handles, p->object, UMESHU_DXMT_KIND_D3D8_INTERFACE)) return E_INVALIDARG;
            p->out_value = (p->arg0 == 0) ? 2u : 0u;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_ENUM_ADAPTER_MODES: {
            auto* p = static_cast<umeshu_d3d8_display_mode_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Interface>(handles, p->object, UMESHU_DXMT_KIND_D3D8_INTERFACE)) return E_INVALIDARG;
            if (p->adapter != 0 || p->mode_index >= 2u) return UMESHU_D3DERR_INVALIDCALL;
            if (p->mode_index == 0) {
                p->mode = { 1280u, 720u, 60u, UMESHU_D3D8_FMT_X8R8G8B8 };
            } else {
                p->mode = { 800u, 600u, 60u, UMESHU_D3D8_FMT_X8R8G8B8 };
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_DISPLAY_MODE: {
            auto* p = static_cast<umeshu_d3d8_display_mode_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Interface>(handles, p->object, UMESHU_DXMT_KIND_D3D8_INTERFACE)) return E_INVALIDARG;
            if (p->adapter != 0) return UMESHU_D3DERR_INVALIDCALL;
            p->mode = { 1280u, 720u, 60u, UMESHU_D3D8_FMT_X8R8G8B8 };
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_TYPE:
        case UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_FORMAT:
        case UMESHU_DXMT_OP_D3D8_CHECK_DEVICE_MULTISAMPLE:
        case UMESHU_DXMT_OP_D3D8_CHECK_DEPTH_STENCIL_MATCH: {
            auto* p = static_cast<umeshu_d3d8_check_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Interface>(handles, p->d3d8, UMESHU_DXMT_KIND_D3D8_INTERFACE)) return E_INVALIDARG;
            if (p->adapter != 0) return UMESHU_D3DERR_INVALIDCALL;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_GET_DEVICE_CAPS: {
            auto* p = static_cast<umeshu_d3d8_caps_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Interface>(handles, p->object, UMESHU_DXMT_KIND_D3D8_INTERFACE)) return E_INVALIDARG;
            if (p->adapter != 0) return UMESHU_D3DERR_INVALIDCALL;
            fillMockCaps(p->adapter, p->device_type, p->caps);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_GET_ADAPTER_MONITOR: {
            auto* p = static_cast<umeshu_d3d8_u64_query_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Interface>(handles, p->object, UMESHU_DXMT_KIND_D3D8_INTERFACE)) return E_INVALIDARG;
            p->out_value = (p->arg0 == 0) ? 0x10001ULL : 0ULL;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_CREATE_DEVICE: {
            auto* p = static_cast<umeshu_d3d8_create_device_params_t*>(raw_params);
            auto d3d = lookupShared<MockD3D8Interface>(handles, p->d3d8, UMESHU_DXMT_KIND_D3D8_INTERFACE);
            if (!d3d || p->adapter != 0) return UMESHU_D3DERR_INVALIDCALL;
            if (p->present_params.windowed &&
                p->present_params.fullscreen_presentation_interval != UMESHU_D3D8_PRESENT_INTERVAL_DEFAULT) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto dev = std::make_shared<MockD3D8Device>();
            dev->parent_d3d = d3d;
            dev->adapter_ordinal = p->adapter;
            dev->device_type = p->device_type;
            dev->h_focus_window = p->h_focus_window;
            dev->behavior_flags = p->behavior_flags;
            dev->pp = p->present_params;
            dev->initDefaultState();
            p->present_params = dev->pp;
            p->out_device = insertShared(handles, UMESHU_DXMT_KIND_D3D8_DEVICE, std::move(dev));
            return p->out_device ? S_OK : E_OUTOFMEMORY;
        }

        /* ---------- IDirect3DDevice8 lifecycle & presentation ---------- */
        case UMESHU_DXMT_OP_D3D8_DEV_TEST_COOP_LEVEL: {
            auto* p = static_cast<umeshu_d3d8_dev_simple_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE)) return E_INVALIDARG;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_AVAIL_TEX_MEM: {
            auto* p = static_cast<umeshu_d3d8_u32_query_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Device>(handles, p->object, UMESHU_DXMT_KIND_D3D8_DEVICE)) return E_INVALIDARG;
            p->out_value = 256u * 1024u * 1024u;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_DIRECT3D: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->object, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || !dev->parent_d3d) return E_INVALIDARG;
            p->out_object = insertShared(handles, UMESHU_DXMT_KIND_D3D8_INTERFACE, dev->parent_d3d);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_DEVICE_CAPS: {
            auto* p = static_cast<umeshu_d3d8_caps_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->object, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            fillMockCaps(dev->adapter_ordinal, dev->device_type, p->caps);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_CLIP_STATE: {
            auto* p = static_cast<umeshu_d3d_clip_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            return dev->clip.apply(*p);
        }

        case UMESHU_DXMT_OP_D3D8_DEV_COLOR_STATE: {
            auto* p = static_cast<umeshu_d3d_color_params_t*>(raw_params);
            if ((p->op == UMESHU_GET_GAMMA || p->op == UMESHU_SET_GAMMA) && p->index)
                return UMESHU_D3DERR_INVALIDCALL;
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            return dev->color.apply(*p);
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_RASTER_STATUS: {
            auto* p = static_cast<umeshu_d3d8_raster_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->object, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            const auto& pp = dev->pp;
            return rasterStatus(*p, pp.windowed ? 720 : pp.back_buffer_height,
                                pp.windowed ? 60 : pp.fullscreen_refresh_rate_hz, false);
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_DISPLAY_MODE: {
            auto* p = static_cast<umeshu_d3d8_display_mode_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->object, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            const auto& pp = dev->pp;
            p->mode = { 1280u, 720u, 60u, UMESHU_D3D8_FMT_X8R8G8B8 };
            if (!pp.windowed)
                p->mode = { pp.back_buffer_width, pp.back_buffer_height,
                            pp.fullscreen_refresh_rate_hz ? pp.fullscreen_refresh_rate_hz : 60u, pp.back_buffer_format };
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_CREATION_PARAMS: {
            auto* p = static_cast<umeshu_d3d8_creation_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            p->adapter_ordinal = dev->adapter_ordinal;
            p->device_type = dev->device_type;
            p->h_focus_window = dev->h_focus_window;
            p->behavior_flags = dev->behavior_flags;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_RESET: {
            auto* p = static_cast<umeshu_d3d8_reset_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (p->present_params.windowed &&
                p->present_params.fullscreen_presentation_interval != UMESHU_D3D8_PRESENT_INTERVAL_DEFAULT) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            dev->pp = p->present_params;
            dev->initDefaultState();
            p->present_params = dev->pp;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_PRESENT: {
            auto* p = static_cast<umeshu_d3d8_present_call_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->target, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (p->dirty.present && !validPresentRect(p->dirty.bounds)) return E_INVALIDARG;
            if (renderer) {
                const auto hwnd = p->h_dest_window_override ? p->h_dest_window_override : dev->pp.h_device_window;
                renderer->present(colorTarget(*dev->backbuffer), hwnd ? hwnd : dev->h_focus_window, dev->window);
            }
            dev->last_dirty = p->dirty;
            dev->front = dev->backbuffer->pixels;
            counters.present.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_BACK_BUFFER: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->object, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || !dev->backbuffer || p->index >= dev->pp.back_buffer_count) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            p->out_object = insertShared(handles, UMESHU_DXMT_KIND_D3D8_SURFACE, dev->backbuffer);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_SWAPCHAIN: {
            auto* p = static_cast<umeshu_d3d8_create_swapchain_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            auto sc = std::make_shared<MockD3D8SwapChain>();
            sc->h_focus_window = dev->h_focus_window;
            sc->pp = p->present_params;
            uint32_t w = sc->pp.back_buffer_width ? sc->pp.back_buffer_width : dev->pp.back_buffer_width;
            uint32_t h = sc->pp.back_buffer_height ? sc->pp.back_buffer_height : dev->pp.back_buffer_height;
            uint32_t fmt = sc->pp.back_buffer_format ? sc->pp.back_buffer_format : dev->pp.back_buffer_format;
            if (sc->pp.back_buffer_count == 0) sc->pp.back_buffer_count = 1u;
            sc->pp.back_buffer_width = w;
            sc->pp.back_buffer_height = h;
            sc->pp.back_buffer_format = fmt;
            sc->backbuffer = std::make_shared<MockD3D8Surface>();
            sc->backbuffer->allocate(w, h, fmt, UMESHU_D3D8_USAGE_RENDERTARGET, UMESHU_D3D8_POOL_DEFAULT, sc->pp.multi_sample_type);
            p->present_params = sc->pp;
            p->out_swapchain = insertShared(handles, UMESHU_DXMT_KIND_D3D8_SWAPCHAIN, std::move(sc));
            return p->out_swapchain ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_BEGIN_SCENE: {
            auto* p = static_cast<umeshu_d3d8_dev_simple_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            dev->in_scene = true;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_END_SCENE: {
            auto* p = static_cast<umeshu_d3d8_dev_simple_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            dev->in_scene = false;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_CLEAR: {
            auto* p = static_cast<umeshu_d3d8_clear_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if ((p->flags & UMESHU_D3D8_CLEAR_TARGET) && dev->current_rt && d3d8Bpp(dev->current_rt->desc.format) == 4u) {
                auto* rt = dev->current_rt.get();
                const uint8_t b = static_cast<uint8_t>((p->color >> 0) & 0xFFu);
                const uint8_t g = static_cast<uint8_t>((p->color >> 8) & 0xFFu);
                const uint8_t r = static_cast<uint8_t>((p->color >> 16) & 0xFFu);
                const uint8_t a = (rt->desc.format == UMESHU_D3D8_FMT_X8R8G8B8)
                    ? 0xFFu
                    : static_cast<uint8_t>((p->color >> 24) & 0xFFu);

                auto fillRect = [&](int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
                    x1 = std::max<int32_t>(0, std::min<int32_t>(x1, static_cast<int32_t>(rt->desc.width)));
                    y1 = std::max<int32_t>(0, std::min<int32_t>(y1, static_cast<int32_t>(rt->desc.height)));
                    x2 = std::max<int32_t>(x1, std::min<int32_t>(x2, static_cast<int32_t>(rt->desc.width)));
                    y2 = std::max<int32_t>(y1, std::min<int32_t>(y2, static_cast<int32_t>(rt->desc.height)));
                    if (renderer) {
                        const float rgba[] = {r / 255.f, g / 255.f, b / 255.f, a / 255.f};
                        if (x2 > x1 && y2 > y1)
                            renderer->clear(colorTarget(*rt), rgba, x1, y1, x2 - x1, y2 - y1);
                        return;
                    }
                    for (int32_t y = y1; y < y2; y++) {
                        uint8_t* row = rt->pixels.data() + static_cast<size_t>(y) * rt->pitch;
                        for (int32_t x = x1; x < x2; x++) {
                            row[x * 4 + 0] = b;
                            row[x * 4 + 1] = g;
                            row[x * 4 + 2] = r;
                            row[x * 4 + 3] = a;
                        }
                    }
                };

                if (p->count > 0 && p->rects_ptr != 0) {
                    const auto* rects = reinterpret_cast<const umeshu_d3d8_rect_t*>(static_cast<uintptr_t>(p->rects_ptr));
                    for (uint32_t i = 0; i < p->count; i++) {
                        fillRect(rects[i].left, rects[i].top, rects[i].right, rects[i].bottom);
                    }
                } else {
                    fillRect(0, 0, static_cast<int32_t>(rt->desc.width), static_cast<int32_t>(rt->desc.height));
                }
            }
            return S_OK;
        }

        /* ---------- Fixed-function, state, stateblocks & textures ---------- */
        case UMESHU_DXMT_OP_D3D8_DEV_SET_TRANSFORM: {
            auto* p = static_cast<umeshu_d3d8_transform_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (dev->recording_sb) {
                dev->pending_sb.transforms[p->state] = p->matrix;
            } else {
                dev->transforms[p->state] = p->matrix;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_TRANSFORM: {
            auto* p = static_cast<umeshu_d3d8_transform_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            auto it = dev->transforms.find(p->state);
            p->matrix = (it != dev->transforms.end()) ? it->second : identityMatrix();
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_VIEWPORT: {
            auto* p = static_cast<umeshu_d3d8_viewport_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (dev->recording_sb) {
                dev->pending_sb.viewport = p->viewport;
                dev->pending_sb.has_viewport = true;
            } else {
                dev->viewport = p->viewport;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_VIEWPORT: {
            auto* p = static_cast<umeshu_d3d8_viewport_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            p->viewport = dev->viewport;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_MATERIAL:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_MATERIAL: {
            auto* p = static_cast<umeshu_d3d8_material_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (opcode == UMESHU_DXMT_OP_D3D8_DEV_GET_MATERIAL) p->material = dev->material;
            else dev->material = p->material;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_LIGHT:
        case UMESHU_DXMT_OP_D3D8_DEV_SET_LIGHT: {
            auto* p = static_cast<umeshu_d3d8_light_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (opcode == UMESHU_DXMT_OP_D3D8_DEV_GET_LIGHT) {
                auto it = dev->lights.find(p->index);
                if (it == dev->lights.end()) return UMESHU_D3DERR_INVALIDCALL;
                p->light = it->second;
            } else {
                dev->lights[p->index] = p->light;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_LIGHT_ENABLE:
        case UMESHU_DXMT_OP_D3D8_DEV_LIGHT_ENABLE: {
            auto* p = static_cast<umeshu_d3d8_light_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (opcode == UMESHU_DXMT_OP_D3D8_DEV_GET_LIGHT_ENABLE) {
                if (!dev->lights.count(p->index)) return UMESHU_D3DERR_INVALIDCALL;
                p->enable = dev->light_enabled[p->index] ? 128u : 0u;
            } else {
                auto& lights = dev->lights;
                if (!lights.count(p->index)) {
                    auto& light = lights[p->index];
                    light.type = 3; // D3DLIGHT_DIRECTIONAL
                    light.direction[2] = 1;
                    light.diffuse[0] = light.diffuse[1] = light.diffuse[2] = 1;
                }
                dev->light_enabled[p->index] = p->enable != 0;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_RENDER_STATE: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (dev->recording_sb) {
                dev->pending_sb.render_states[p->arg0] = p->value;
            } else {
                dev->render_states[p->arg0] = p->value;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_RENDER_STATE: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            auto it = dev->render_states.find(p->arg0);
            p->value = (it != dev->render_states.end()) ? it->second : 0u;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_BEGIN_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_dev_simple_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || dev->recording_sb) return UMESHU_D3DERR_INVALIDCALL;
            dev->recording_sb = true;
            dev->pending_sb = MockD3D8StateBlock{};
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_END_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || !dev->recording_sb) return UMESHU_D3DERR_INVALIDCALL;
            const uint32_t tok = dev->next_sb_token++;
            dev->state_blocks[tok] = std::move(dev->pending_sb);
            dev->pending_sb = MockD3D8StateBlock{};
            dev->recording_sb = false;
            p->value = tok;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || dev->recording_sb) return UMESHU_D3DERR_INVALIDCALL;
            MockD3D8StateBlock sb{};
            sb.type = p->arg0 ? p->arg0 : UMESHU_D3D8_SBT_ALL;
            dev->captureStateBlock(sb);
            const uint32_t tok = dev->next_sb_token++;
            dev->state_blocks[tok] = std::move(sb);
            p->value = tok;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_CAPTURE_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            auto it = dev->state_blocks.find(p->arg0);
            if (it == dev->state_blocks.end()) return UMESHU_D3DERR_INVALIDCALL;
            dev->captureStateBlock(it->second);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_APPLY_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            auto it = dev->state_blocks.find(p->arg0);
            if (it == dev->state_blocks.end()) return UMESHU_D3DERR_INVALIDCALL;
            dev->applyStateBlock(it->second);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_DELETE_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            auto it = dev->state_blocks.find(p->arg0);
            if (it == dev->state_blocks.end()) return UMESHU_D3DERR_INVALIDCALL;
            dev->state_blocks.erase(it);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_TEXTURE: {
            auto* p = static_cast<umeshu_d3d8_texture_stage_obj_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || p->stage >= 8u) return UMESHU_D3DERR_INVALIDCALL;
            dev->bound_textures[p->stage] = p->texture
                ? lookupShared<MockD3D8Texture>(handles, p->texture, UMESHU_DXMT_KIND_D3D8_TEXTURE)
                : nullptr;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_TEXTURE: {
            auto* p = static_cast<umeshu_d3d8_texture_stage_obj_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || p->stage >= 8u) return UMESHU_D3DERR_INVALIDCALL;
            p->texture = dev->bound_textures[p->stage]
                ? insertShared(handles, UMESHU_DXMT_KIND_D3D8_TEXTURE, dev->bound_textures[p->stage])
                : UMESHU_DXMT_HANDLE_INVALID;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_TSS: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (dev->recording_sb) {
                dev->pending_sb.tss[tssKey(p->arg0, p->arg1)] = p->value;
            } else {
                dev->tss[tssKey(p->arg0, p->arg1)] = p->value;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_TSS: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            auto it = dev->tss.find(tssKey(p->arg0, p->arg1));
            p->value = (it != dev->tss.end()) ? it->second : 0u;
            return S_OK;
        }

        /* ---------- Resource creation & surface transfers ---------- */
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_TEXTURE: {
            auto* p = static_cast<umeshu_d3d8_create_texture_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || p->width == 0 || p->height == 0) return UMESHU_D3DERR_INVALIDCALL;
            auto tex = std::make_shared<MockD3D8Texture>();
            tex->width = p->width;
            tex->height = p->height;
            tex->format = p->format ? p->format : UMESHU_D3D8_FMT_A8R8G8B8;
            tex->usage = p->usage;
            tex->pool = p->pool;
            uint32_t lvls = p->levels;
            if (lvls == 0) {
                uint32_t d = std::max(p->width, p->height);
                lvls = 1;
                while (d > 1) { d >>= 1; lvls++; }
            }
            uint32_t mw = p->width, mh = p->height;
            for (uint32_t i = 0; i < lvls; i++) {
                auto surf = std::make_shared<MockD3D8Surface>();
                surf->allocate(mw, mh, tex->format, tex->usage, tex->pool, UMESHU_D3D8_MULTISAMPLE_NONE);
                tex->levels.push_back(std::move(surf));
                mw = std::max(1u, mw >> 1);
                mh = std::max(1u, mh >> 1);
            }
            p->out_texture = insertShared(handles, UMESHU_DXMT_KIND_D3D8_TEXTURE, std::move(tex));
            return p->out_texture ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_VERTEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d8_create_buffer_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE) || p->length == 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto buf = std::make_shared<MockD3D8Buffer>();
            buf->desc.format = UMESHU_D3D8_FMT_VERTEXDATA;
            buf->desc.type = UMESHU_D3D8_RTYPE_VERTEXBUFFER;
            buf->desc.usage = p->usage;
            buf->desc.pool = p->pool;
            buf->desc.size = p->length;
            buf->desc.fvf = p->fvf_or_format;
            buf->data.assign(p->length, 0u);
            p->out_buffer = insertShared(handles, UMESHU_DXMT_KIND_D3D8_VERTEX_BUFFER, std::move(buf));
            return p->out_buffer ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_INDEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d8_create_buffer_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE) || p->length == 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto buf = std::make_shared<MockD3D8Buffer>();
            buf->desc.format = p->fvf_or_format ? p->fvf_or_format : UMESHU_D3D8_FMT_INDEX16;
            buf->desc.type = UMESHU_D3D8_RTYPE_INDEXBUFFER;
            buf->desc.usage = p->usage;
            buf->desc.pool = p->pool;
            buf->desc.size = p->length;
            buf->desc.fvf = 0u;
            buf->data.assign(p->length, 0u);
            p->out_buffer = insertShared(handles, UMESHU_DXMT_KIND_D3D8_INDEX_BUFFER, std::move(buf));
            return p->out_buffer ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_RENDER_TARGET:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_DEPTH_STENCIL:
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_IMAGE_SURFACE: {
            auto* p = static_cast<umeshu_d3d8_create_surface_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE) ||
                p->width == 0 || p->height == 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto surf = std::make_shared<MockD3D8Surface>();
            uint32_t usage = 0u;
            uint32_t pool = UMESHU_D3D8_POOL_DEFAULT;
            if (opcode == UMESHU_DXMT_OP_D3D8_DEV_CREATE_RENDER_TARGET) {
                usage = UMESHU_D3D8_USAGE_RENDERTARGET;
            } else if (opcode == UMESHU_DXMT_OP_D3D8_DEV_CREATE_DEPTH_STENCIL) {
                usage = UMESHU_D3D8_USAGE_DEPTHSTENCIL;
            } else {
                pool = UMESHU_D3D8_POOL_SYSTEMMEM;
            }
            surf->allocate(p->width, p->height, p->format, usage, pool, p->multi_sample);
            p->out_surface = insertShared(handles, UMESHU_DXMT_KIND_D3D8_SURFACE, std::move(surf));
            return p->out_surface ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_COPY_RECTS: {
            auto* p = static_cast<umeshu_d3d8_copy_rects_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            auto src = lookupShared<MockD3D8Surface>(handles, p->src_surface, UMESHU_DXMT_KIND_D3D8_SURFACE);
            auto dst = lookupShared<MockD3D8Surface>(handles, p->dst_surface, UMESHU_DXMT_KIND_D3D8_SURFACE);
            if (!dev || !src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            const uint32_t bpp = d3d8Bpp(src->desc.format);
            if (bpp != d3d8Bpp(dst->desc.format)) return UMESHU_D3DERR_INVALIDCALL;

            auto blitRect = [&](int32_t sx, int32_t sy, int32_t sw, int32_t sh, int32_t dx, int32_t dy) {
                for (int32_t row = 0; row < sh; row++) {
                    const int32_t src_y = sy + row;
                    const int32_t dst_y = dy + row;
                    if (src_y < 0 || src_y >= static_cast<int32_t>(src->desc.height) ||
                        dst_y < 0 || dst_y >= static_cast<int32_t>(dst->desc.height)) {
                        continue;
                    }
                    int32_t copy_w = sw;
                    if (sx + copy_w > static_cast<int32_t>(src->desc.width)) copy_w = static_cast<int32_t>(src->desc.width) - sx;
                    if (dx + copy_w > static_cast<int32_t>(dst->desc.width)) copy_w = static_cast<int32_t>(dst->desc.width) - dx;
                    if (copy_w <= 0 || sx < 0 || dx < 0) continue;
                    std::memcpy(
                        dst->pixels.data() + static_cast<size_t>(dst_y) * dst->pitch + static_cast<size_t>(dx) * bpp,
                        src->pixels.data() + static_cast<size_t>(src_y) * src->pitch + static_cast<size_t>(sx) * bpp,
                        static_cast<size_t>(copy_w) * bpp);
                }
            };

            if (p->rect_count == 0 || p->src_rects_ptr == 0) {
                const int32_t w = static_cast<int32_t>(std::min(src->desc.width, dst->desc.width));
                const int32_t h = static_cast<int32_t>(std::min(src->desc.height, dst->desc.height));
                blitRect(0, 0, w, h, 0, 0);
            } else {
                const auto* rects = reinterpret_cast<const umeshu_d3d8_rect_t*>(static_cast<uintptr_t>(p->src_rects_ptr));
                const auto* pts = p->dst_points_ptr
                    ? reinterpret_cast<const umeshu_d3d8_point_t*>(static_cast<uintptr_t>(p->dst_points_ptr))
                    : nullptr;
                for (uint32_t i = 0; i < p->rect_count; i++) {
                    const int32_t sx = rects[i].left;
                    const int32_t sy = rects[i].top;
                    const int32_t sw = rects[i].right - rects[i].left;
                    const int32_t sh = rects[i].bottom - rects[i].top;
                    const int32_t dx = pts ? pts[i].x : sx;
                    const int32_t dy = pts ? pts[i].y : sy;
                    blitRect(sx, sy, sw, sh, dx, dy);
                }
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_UPDATE_TEXTURE: {
            auto* p = static_cast<umeshu_d3d8_two_obj_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            auto src = lookupShared<MockD3D8Texture>(handles, p->obj0, UMESHU_DXMT_KIND_D3D8_TEXTURE);
            auto dst = lookupShared<MockD3D8Texture>(handles, p->obj1, UMESHU_DXMT_KIND_D3D8_TEXTURE);
            if (!dev || !src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            const size_t n = std::min(src->levels.size(), dst->levels.size());
            if (src->full_dirty) {
                for (size_t i = 0; i < n; i++) {
                    if (src->levels[i]->pixels.size() == dst->levels[i]->pixels.size()) {
                        dst->levels[i]->pixels = src->levels[i]->pixels;
                    }
                }
            } else if (!src->dirty_rects.empty() && n > 0) {
                auto& s0 = *src->levels[0];
                auto& d0 = *dst->levels[0];
                const uint32_t bpp = d3d8Bpp(s0.desc.format);
                const int32_t max_w = static_cast<int32_t>(std::min(s0.desc.width, d0.desc.width));
                const int32_t max_h = static_cast<int32_t>(std::min(s0.desc.height, d0.desc.height));
                if (bpp == d3d8Bpp(d0.desc.format) && bpp > 0) {
                    for (const auto& r : src->dirty_rects) {
                        const int32_t x1 = std::max(0, std::min(r.left, max_w));
                        const int32_t y1 = std::max(0, std::min(r.top, max_h));
                        const int32_t x2 = std::max(x1, std::min(r.right, max_w));
                        const int32_t y2 = std::max(y1, std::min(r.bottom, max_h));
                        const size_t row_bytes = static_cast<size_t>(x2 - x1) * bpp;
                        if (row_bytes == 0) continue;
                        for (int32_t y = y1; y < y2; y++) {
                            std::memcpy(
                                d0.pixels.data() + static_cast<size_t>(y) * d0.pitch + static_cast<size_t>(x1) * bpp,
                                s0.pixels.data() + static_cast<size_t>(y) * s0.pitch + static_cast<size_t>(x1) * bpp,
                                row_bytes);
                        }
                    }
                }
                for (size_t i = 1; i < n; i++) {
                    if (src->levels[i]->pixels.size() == dst->levels[i]->pixels.size()) {
                        dst->levels[i]->pixels = src->levels[i]->pixels;
                    }
                }
            }
            src->full_dirty = false;
            src->dirty_rects.clear();
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_FRONT_BUFFER: {
            auto* p = static_cast<umeshu_d3d8_two_obj_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            auto dst = lookupShared<MockD3D8Surface>(handles, p->obj0, UMESHU_DXMT_KIND_D3D8_SURFACE);
            if (!dev || !dst || !dev->backbuffer) return UMESHU_D3DERR_INVALIDCALL;
            const uint32_t bpp = d3d8Bpp(dev->backbuffer->desc.format);
            if (bpp != d3d8Bpp(dst->desc.format) || dst->desc.pool != UMESHU_D3D8_POOL_SYSTEMMEM)
                return UMESHU_D3DERR_INVALIDCALL;
            const auto& frame = dev->front.empty() ? dev->backbuffer->pixels : dev->front;
            const uint32_t w = std::min(dev->backbuffer->desc.width, dst->desc.width);
            const uint32_t h = std::min(dev->backbuffer->desc.height, dst->desc.height);
            for (uint32_t y = 0; y < h; y++) {
                std::memcpy(dst->pixels.data() + size_t(y) * dst->pitch,
                            frame.data() + size_t(y) * dev->backbuffer->pitch, size_t(w) * bpp);
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d8_two_obj_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (p->obj0) {
                auto rt = lookupShared<MockD3D8Surface>(handles, p->obj0, UMESHU_DXMT_KIND_D3D8_SURFACE);
                if (!rt) return UMESHU_D3DERR_INVALIDCALL;
                dev->current_rt = rt;
                dev->viewport = { 0u, 0u, rt->desc.width, rt->desc.height, 0.0f, 1.0f };
            }
            if (p->obj1) {
                dev->current_ds = lookupShared<MockD3D8Surface>(handles, p->obj1, UMESHU_DXMT_KIND_D3D8_SURFACE);
            } else {
                dev->current_ds.reset();
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->object, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || !dev->current_rt) return UMESHU_D3DERR_INVALIDCALL;
            p->out_object = insertShared(handles, UMESHU_DXMT_KIND_D3D8_SURFACE, dev->current_rt);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->object, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (!dev->current_ds) return UMESHU_D3DERR_NOTFOUND;
            p->out_object = insertShared(handles, UMESHU_DXMT_KIND_D3D8_SURFACE, dev->current_ds);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        /* ---------- Shaders, streams & draws ---------- */
        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_VERTEX_SHADER: {
            auto* p = static_cast<umeshu_d3d8_create_shader_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            const uint32_t handle = ((dev->next_vs_id++) << 1) | UMESHU_D3D8_FVF_RESERVED0;
            dev->valid_vs[handle] = true;
            p->out_shader_handle = handle;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_VERTEX_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (dev->recording_sb) {
                dev->pending_sb.vertex_shader = p->arg0;
                dev->pending_sb.has_vs = true;
            } else {
                dev->current_vs = p->arg0;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_VERTEX_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            p->value = dev->current_vs;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_DELETE_VERTEX_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            dev->valid_vs.erase(p->arg0);
            if (dev->current_vs == p->arg0) dev->current_vs = 0;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_VS_CONST: {
            auto* p = static_cast<umeshu_d3d8_shader_const_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE)) return E_INVALIDARG;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_CREATE_PIXEL_SHADER: {
            auto* p = static_cast<umeshu_d3d8_create_shader_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            const uint32_t handle = dev->next_ps_id++;
            dev->valid_ps[handle] = true;
            p->out_shader_handle = handle;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_PIXEL_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (dev->recording_sb) {
                dev->pending_sb.pixel_shader = p->arg0;
                dev->pending_sb.has_ps = true;
            } else {
                dev->current_ps = p->arg0;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_GET_PIXEL_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            p->value = dev->current_ps;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_DELETE_PIXEL_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            dev->valid_ps.erase(p->arg0);
            if (dev->current_ps == p->arg0) dev->current_ps = 0;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_PS_CONST: {
            auto* p = static_cast<umeshu_d3d8_shader_const_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE)) return E_INVALIDARG;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_STREAM_SOURCE: {
            auto* p = static_cast<umeshu_d3d8_set_stream_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || p->stream_or_base_vertex >= 16u) return UMESHU_D3DERR_INVALIDCALL;
            auto& slot = dev->streams[p->stream_or_base_vertex];
            slot.vb = p->buffer ? lookupShared<MockD3D8Buffer>(handles, p->buffer, UMESHU_DXMT_KIND_D3D8_VERTEX_BUFFER) : nullptr;
            slot.stride = p->stride;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_SET_INDICES: {
            auto* p = static_cast<umeshu_d3d8_set_stream_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            dev->bound_ib = p->buffer ? lookupShared<MockD3D8Buffer>(handles, p->buffer, UMESHU_DXMT_KIND_D3D8_INDEX_BUFFER) : nullptr;
            dev->base_vertex_index = p->stream_or_base_vertex;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_PRIMITIVE: {
            auto* p = static_cast<umeshu_d3d8_draw_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (dev->streams[0].vb) {
                rasterizePrimitives(renderer,
                    *dev, p->primitive_type, p->primitive_count,
                    dev->streams[0].vb->data.data(), dev->streams[0].vb->data.size(),
                    dev->streams[0].stride, p->start_vertex_or_index,
                    nullptr, 0, 0, 0, 0);
            }
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_INDEXED_PRIM: {
            auto* p = static_cast<umeshu_d3d8_draw_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev) return E_INVALIDARG;
            if (dev->streams[0].vb && dev->bound_ib) {
                rasterizePrimitives(renderer,
                    *dev, p->primitive_type, p->primitive_count,
                    dev->streams[0].vb->data.data(), dev->streams[0].vb->data.size(),
                    dev->streams[0].stride, 0,
                    dev->bound_ib->data.data(), dev->bound_ib->data.size(),
                    dev->bound_ib->desc.format, p->start_vertex_or_index, dev->base_vertex_index);
            }
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_PRIMITIVE_UP: {
            auto* p = static_cast<umeshu_d3d8_draw_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || !p->vertex_data_ptr || p->vertex_stride == 0) return UMESHU_D3DERR_INVALIDCALL;
            const uint32_t max_verts = (p->primitive_type == UMESHU_D3D8_PT_TRIANGLELIST)
                ? (p->primitive_count * 3u) : (p->primitive_count + 2u);
            const auto* vdata = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(p->vertex_data_ptr));
            rasterizePrimitives(renderer,
                *dev, p->primitive_type, p->primitive_count,
                vdata, static_cast<size_t>(max_verts) * p->vertex_stride,
                p->vertex_stride, 0, nullptr, 0, 0, 0, 0);
            dev->streams[0].vb.reset();
            dev->streams[0].stride = 0;
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_DEV_DRAW_INDEXED_PRIM_UP: {
            auto* p = static_cast<umeshu_d3d8_draw_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D8Device>(handles, p->device, UMESHU_DXMT_KIND_D3D8_DEVICE);
            if (!dev || !p->vertex_data_ptr || !p->index_data_ptr || p->vertex_stride == 0) return UMESHU_D3DERR_INVALIDCALL;
            const uint32_t idx_count = (p->primitive_type == UMESHU_D3D8_PT_TRIANGLELIST)
                ? (p->primitive_count * 3u) : (p->primitive_count + 2u);
            const uint32_t idx_bytes = (p->index_format == UMESHU_D3D8_FMT_INDEX32) ? 4u : 2u;
            const auto* vdata = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(p->vertex_data_ptr));
            const auto* idata = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(p->index_data_ptr));
            rasterizePrimitives(renderer,
                *dev, p->primitive_type, p->primitive_count,
                vdata, static_cast<size_t>(p->min_vertex_index + p->num_vertices) * p->vertex_stride,
                p->vertex_stride, 0,
                idata, static_cast<size_t>(idx_count) * idx_bytes, p->index_format, 0, 0);
            dev->streams[0].vb.reset();
            dev->streams[0].stride = 0;
            dev->bound_ib.reset();
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        /* ---------- IDirect3DSwapChain8 ---------- */
        case UMESHU_DXMT_OP_D3D8_SC_PRESENT: {
            auto* p = static_cast<umeshu_d3d8_present_call_params_t*>(raw_params);
            auto sc = lookupShared<MockD3D8SwapChain>(handles, p->target, UMESHU_DXMT_KIND_D3D8_SWAPCHAIN);
            if (!sc) return E_INVALIDARG;
            if (p->dirty.present && !validPresentRect(p->dirty.bounds)) return E_INVALIDARG;
            if (renderer) {
                const auto hwnd = p->h_dest_window_override ? p->h_dest_window_override : sc->pp.h_device_window;
                renderer->present(colorTarget(*sc->backbuffer), hwnd ? hwnd : sc->h_focus_window, sc->window);
            }
            sc->last_dirty = p->dirty;
            counters.present.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_SC_GET_BACK_BUFFER: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto sc = lookupShared<MockD3D8SwapChain>(handles, p->object, UMESHU_DXMT_KIND_D3D8_SWAPCHAIN);
            if (!sc || !sc->backbuffer || p->index >= sc->pp.back_buffer_count) return UMESHU_D3DERR_INVALIDCALL;
            p->out_object = insertShared(handles, UMESHU_DXMT_KIND_D3D8_SURFACE, sc->backbuffer);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        /* ---------- IDirect3DSurface8 ---------- */
        case UMESHU_DXMT_OP_D3D8_SURF_GET_DESC: {
            auto* p = static_cast<umeshu_d3d8_surface_desc_params_t*>(raw_params);
            auto surf = lookupShared<MockD3D8Surface>(handles, p->object, UMESHU_DXMT_KIND_D3D8_SURFACE);
            if (!surf) return E_INVALIDARG;
            p->desc = surf->desc;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_SURF_LOCK_RECT: {
            auto* p = static_cast<umeshu_d3d8_lock_rect_params_t*>(raw_params);
            auto surf = lookupShared<MockD3D8Surface>(handles, p->object, UMESHU_DXMT_KIND_D3D8_SURFACE);
            if (!surf) return E_INVALIDARG;
            p->level = 0;
            return mockLockSurface(p, surf, counters);
        }

        case UMESHU_DXMT_OP_D3D8_SURF_UNLOCK_RECT: {
            auto* p = static_cast<umeshu_d3d8_unlock_rect_params_t*>(raw_params);
            if (!lookupShared<MockD3D8Surface>(handles, p->object, UMESHU_DXMT_KIND_D3D8_SURFACE)) return E_INVALIDARG;
            mockUnlockSurface(p->object, 0);
            return S_OK;
        }

        /* ---------- IDirect3DTexture8 ---------- */
        case UMESHU_DXMT_OP_D3D8_TEX_GET_LEVEL_COUNT: {
            auto* p = static_cast<umeshu_d3d8_u32_query_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D8Texture>(handles, p->object, UMESHU_DXMT_KIND_D3D8_TEXTURE);
            if (!tex) return E_INVALIDARG;
            p->out_value = static_cast<uint32_t>(tex->levels.size());
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_TEX_GET_LEVEL_DESC: {
            auto* p = static_cast<umeshu_d3d8_surface_desc_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D8Texture>(handles, p->object, UMESHU_DXMT_KIND_D3D8_TEXTURE);
            if (!tex || p->level >= tex->levels.size()) return UMESHU_D3DERR_INVALIDCALL;
            p->desc = tex->levels[p->level]->desc;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_TEX_GET_SURFACE_LEVEL: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D8Texture>(handles, p->object, UMESHU_DXMT_KIND_D3D8_TEXTURE);
            if (!tex || p->index >= tex->levels.size()) return UMESHU_D3DERR_INVALIDCALL;
            p->out_object = insertShared(handles, UMESHU_DXMT_KIND_D3D8_SURFACE, tex->levels[p->index]);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D8_TEX_LOCK_RECT: {
            auto* p = static_cast<umeshu_d3d8_lock_rect_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D8Texture>(handles, p->object, UMESHU_DXMT_KIND_D3D8_TEXTURE);
            if (!tex || p->level >= tex->levels.size()) return UMESHU_D3DERR_INVALIDCALL;
            const int32_t hr = mockLockSurface(p, tex->levels[p->level], counters);
            if (hr == S_OK && p->level == 0 &&
                (p->flags & (UMESHU_D3D8_LOCK_READONLY | UMESHU_D3D8_LOCK_NO_DIRTY_UPDATE)) == 0) {
                if (p->has_rect) {
                    if (!tex->full_dirty) tex->dirty_rects.push_back(p->rect);
                } else {
                    tex->full_dirty = true;
                    tex->dirty_rects.clear();
                }
            }
            return hr;
        }

        case UMESHU_DXMT_OP_D3D8_TEX_UNLOCK_RECT: {
            auto* p = static_cast<umeshu_d3d8_unlock_rect_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D8Texture>(handles, p->object, UMESHU_DXMT_KIND_D3D8_TEXTURE);
            if (!tex || p->level >= tex->levels.size()) return UMESHU_D3DERR_INVALIDCALL;
            mockUnlockSurface(p->object, p->level);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_TEX_ADD_DIRTY_RECT: {
            auto* p = static_cast<umeshu_d3d8_tex_add_dirty_rect_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D8Texture>(handles, p->texture, UMESHU_DXMT_KIND_D3D8_TEXTURE);
            if (!tex) return E_INVALIDARG;
            if (p->has_rect) {
                if (p->rect.left > p->rect.right || p->rect.top > p->rect.bottom) {
                    return UMESHU_D3DERR_INVALIDCALL;
                }
                if (!tex->full_dirty) tex->dirty_rects.push_back(p->rect);
            } else {
                tex->full_dirty = true;
                tex->dirty_rects.clear();
            }
            return S_OK;
        }

        /* ---------- IDirect3DVertexBuffer8 & IDirect3DIndexBuffer8 ---------- */
        case UMESHU_DXMT_OP_D3D8_BUF_GET_DESC: {
            auto* p = static_cast<umeshu_d3d8_buffer_desc_params_t*>(raw_params);
            auto obj = handles.lookup(p->buffer);
            if (!obj || (obj->kind != UMESHU_DXMT_KIND_D3D8_VERTEX_BUFFER &&
                         obj->kind != UMESHU_DXMT_KIND_D3D8_INDEX_BUFFER)) {
                return E_INVALIDARG;
            }
            auto buf = static_cast<SharedHolder<MockD3D8Buffer>*>(obj->ptr)->ptr;
            p->desc = buf->desc;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_BUF_LOCK: {
            auto* p = static_cast<umeshu_d3d8_buf_lock_params_t*>(raw_params);
            auto obj = handles.lookup(p->buffer);
            if (!obj || (obj->kind != UMESHU_DXMT_KIND_D3D8_VERTEX_BUFFER &&
                         obj->kind != UMESHU_DXMT_KIND_D3D8_INDEX_BUFFER)) {
                return E_INVALIDARG;
            }
            auto buf = static_cast<SharedHolder<MockD3D8Buffer>*>(obj->ptr)->ptr;
            if (p->offset_to_lock > buf->data.size()) return UMESHU_D3DERR_INVALIDCALL;
            uint64_t lock_bytes = p->size_to_lock;
            if (lock_bytes == 0) {
                lock_bytes = buf->data.size() - p->offset_to_lock;
            } else if (p->offset_to_lock + lock_bytes > buf->data.size()) {
                return UMESHU_D3DERR_INVALIDCALL;
            }

            uint8_t* base = buf->data.data() + p->offset_to_lock;
            p->required_bytes = lock_bytes;

            const uintptr_t va = reinterpret_cast<uintptr_t>(base);
            const bool fits_32bit = fitsGuestAddress(va, p->required_bytes) && !p->force_bounce;
            if (fits_32bit) {
                p->direct_ptr = static_cast<uint64_t>(va);
                p->used_bounce = 0;
                {
                    std::lock_guard<std::mutex> lock(mockLockState().mutex);
                    mockLockState().buf_locks[p->buffer] = MockBufLock{base, 0, lock_bytes, p->flags, false};
                }
                counters.map_direct.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            if (p->bounce_ptr == 0 || p->bounce_capacity < lock_bytes) {
                p->direct_ptr = 0;
                p->used_bounce = 1;
                return E_OUTOFMEMORY;
            }

            auto* guest_dst = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(p->bounce_ptr));
            if ((p->flags & UMESHU_D3D8_LOCK_DISCARD) == 0 && lock_bytes > 0) {
                std::memcpy(guest_dst, base, static_cast<size_t>(lock_bytes));
            }
            p->direct_ptr = 0;
            p->used_bounce = 1;
            {
                std::lock_guard<std::mutex> lock(mockLockState().mutex);
                mockLockState().buf_locks[p->buffer] = MockBufLock{base, p->bounce_ptr, lock_bytes, p->flags, true};
            }
            counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D8_BUF_UNLOCK: {
            auto* p = static_cast<umeshu_d3d8_buf_unlock_params_t*>(raw_params);
            auto obj = handles.lookup(p->buffer);
            if (!obj || (obj->kind != UMESHU_DXMT_KIND_D3D8_VERTEX_BUFFER &&
                         obj->kind != UMESHU_DXMT_KIND_D3D8_INDEX_BUFFER)) {
                return E_INVALIDARG;
            }
            std::lock_guard<std::mutex> lock(mockLockState().mutex);
            auto it = mockLockState().buf_locks.find(p->buffer);
            if (it != mockLockState().buf_locks.end()) {
                const MockBufLock al = it->second;
                if (al.used_bounce && (al.flags & UMESHU_D3D8_LOCK_READONLY) == 0 &&
                    al.bounce_ptr != 0 && al.base_ptr && al.byte_size > 0) {
                    const auto* guest_src = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(al.bounce_ptr));
                    std::memcpy(al.base_ptr, guest_src, static_cast<size_t>(al.byte_size));
                }
                mockLockState().buf_locks.erase(it);
            }
            return S_OK;
        }

        default:
            return E_NOTIMPL;
    }
}

} // namespace umeshu::dxmt_native
