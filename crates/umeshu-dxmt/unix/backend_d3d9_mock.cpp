#include "d3d9_common.hpp"
#include "backend_iface.hpp"
#include "surface_dc.hpp"
#include "present.hpp"
#include "umeshu_dxmt_d3d9_abi.h"
#include "umeshu_dxmt_d3d9_defs.h"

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

template <typename T>
umeshu_dxmt_handle_t insertShared(HandleTable& handles, uint32_t kind, std::shared_ptr<T> obj) {
    if (!obj) return UMESHU_DXMT_HANDLE_INVALID;
    auto* box = new std::shared_ptr<T>(std::move(obj));
    umeshu_dxmt_handle_t h = handles.insert(kind, box, [](void* ptr) {
        delete static_cast<std::shared_ptr<T>*>(ptr);
    });
    if (!h) {
        delete box;
    }
    return h;
}

template <typename T>
std::shared_ptr<T> lookupShared(HandleTable& handles, umeshu_dxmt_handle_t h, uint32_t kind) {
    auto entry = handles.lookup(h, kind);
    if (!entry || !entry->ptr) return nullptr;
    return *static_cast<std::shared_ptr<T>*>(entry->ptr);
}

uint32_t d3d9BytesPerPixel(uint32_t fmt) {
    if (isPlanar420(fmt)) return 1u;
    if (isBlockCompressedFormat(fmt)) return 0u;
    switch (fmt) {
        case UMESHU_D3DFMT_A8:
        case UMESHU_D3DFMT_L8:
            return 1u;
        case UMESHU_D3DFMT_R5G6B5:
        case UMESHU_D3DFMT_X1R5G5B5:
        case UMESHU_D3DFMT_A1R5G5B5:
        case UMESHU_D3DFMT_A4R4G4B4:
        case UMESHU_D3DFMT_A8L8:
        case UMESHU_D3DFMT_D16:
        case UMESHU_D3DFMT_D15S1:
        case UMESHU_D3DFMT_D16_LOCKABLE:
            return 2u;
        case UMESHU_D3DFMT_R8G8B8:
            return 3u;
        case UMESHU_D3DFMT_A16B16G16R16:
        case UMESHU_D3DFMT_A16B16G16R16F:
            return 8u;
        case UMESHU_D3DFMT_A32B32G32R32F:
            return 16u;
        default:
            return 4u;
    }
}

bool isRgbaOrderFormat(uint32_t fmt) {
    return fmt == UMESHU_D3DFMT_A8B8G8R8 || fmt == UMESHU_D3DFMT_X8B8G8R8;
}

uint8_t clampUnorm8(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    return static_cast<uint8_t>(std::lround(v * 255.0f));
}

void writePixelColor(uint8_t* dst, uint32_t fmt, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (isRgbaOrderFormat(fmt)) {
        dst[0] = r;
        dst[1] = g;
        dst[2] = b;
        dst[3] = a;
    } else {
        /* Standard D3D9 A8R8G8B8 / X8R8G8B8 little-endian memory order: B, G, R, A */
        dst[0] = b;
        dst[1] = g;
        dst[2] = r;
        dst[3] = a;
    }
}

void fillMockCaps(UMESHU_D3DCAPS9& caps, uint32_t adapter, uint32_t dev_type) {
    std::memset(&caps, 0, sizeof(caps));
    caps.DeviceType = dev_type ? dev_type : UMESHU_D3DDEVTYPE_HAL;
    caps.AdapterOrdinal = adapter;
    caps.Caps = 0x00020000u; /* D3DCAPS_READ_SCANLINE */
    caps.Caps2 = 0x20020000u; /* DYNAMICTEXTURES | FULLSCREENGAMMA */
    caps.PresentationIntervals = UMESHU_D3DPRESENT_INTERVAL_DEFAULT |
                                 UMESHU_D3DPRESENT_INTERVAL_ONE |
                                 UMESHU_D3DPRESENT_INTERVAL_IMMEDIATE;
    caps.DevCaps = 0x001BBEF0u; /* HWTRANSFORMANDLIGHT | HWRASTERIZATION | PUREDEVICE */
    caps.PrimitiveMiscCaps = 0x000F0FF2u;
    caps.RasterCaps = 0x07732191u;
    caps.ZCmpCaps = 0xFFu;
    caps.SrcBlendCaps = 0x3FFFu;
    caps.DestBlendCaps = 0x3FFFu;
    caps.AlphaCmpCaps = 0xFFu;
    caps.ShadeCaps = 0x84208u;
    caps.TextureCaps = 0x0001ECC5u;
    caps.TextureFilterCaps = 0x03030700u;
    caps.CubeTextureFilterCaps = caps.TextureFilterCaps;
    caps.VolumeTextureFilterCaps = caps.TextureFilterCaps;
    caps.TextureAddressCaps = 0x3Fu;
    caps.VolumeTextureAddressCaps = 0x3Fu;
    caps.MaxTextureWidth = 16384u;
    caps.MaxTextureHeight = 16384u;
    caps.MaxVolumeExtent = 8192u;
    caps.MaxTextureRepeat = 8192u;
    caps.MaxTextureAspectRatio = 8192u;
    caps.MaxAnisotropy = 16u;
    caps.MaxVertexW = 1e10f;
    caps.GuardBandLeft = -32768.0f;
    caps.GuardBandTop = -32768.0f;
    caps.GuardBandRight = 32768.0f;
    caps.GuardBandBottom = 32768.0f;
    caps.StencilCaps = 0x1FFu;
    caps.FVFCaps = 0x00100008u;
    caps.TextureOpCaps = 0x03FFFFFFu;
    caps.MaxTextureBlendStages = 8u;
    caps.MaxSimultaneousTextures = 8u;
    caps.VertexProcessingCaps = 0x0000017Bu;
    caps.MaxActiveLights = 8u;
    caps.MaxUserClipPlanes = 6u;
    caps.MaxVertexBlendMatrices = 4u;
    caps.MaxPointSize = 256.0f;
    caps.MaxPrimitiveCount = 0x00555555u;
    caps.MaxVertexIndex = 0x00FFFFFFu;
    caps.MaxStreams = 16u;
    caps.MaxStreamStride = 508u;
    caps.VertexShaderVersion = 0xFFFE0300u;
    caps.MaxVertexShaderConst = 256u;
    caps.PixelShaderVersion = 0xFFFF0300u;
    caps.PixelShader1xMaxValue = 65504.0f;
    caps.DevCaps2 = 0x00000051u;
    caps.MasterAdapterOrdinal = 0u;
    caps.AdapterOrdinalInGroup = 0u;
    caps.NumberOfAdaptersInGroup = 1u;
    caps.NumSimultaneousRTs = 4u;
    caps.StretchRectFilterCaps = 0x03000300u;
    caps.VS20Caps = { 1u, 24, 32, 4 };
    caps.PS20Caps = { 0x1Fu, 24, 32, 4, 512 };
    caps.VertexTextureFilterCaps = 0x03000300u;
    caps.MaxVShaderInstructionsExecuted = 0xFFFFFFFFu;
    caps.MaxPShaderInstructionsExecuted = 0xFFFFFFFFu;
    caps.MaxVertexShader30InstructionSlots = 32768u;
    caps.MaxPixelShader30InstructionSlots = 32768u;
}

struct MockD3D9Interface {
    uint32_t sdk_version = UMESHU_D3D_SDK_VERSION;
    bool is_ex = false;
};

struct MockD3D9Surface {
    uint32_t dc = 0;
    umeshu_d3d9_surface_desc_t desc{};
    uint32_t row_pitch = 0;
    std::vector<uint8_t> pixels;

    void allocate(uint32_t w, uint32_t h, uint32_t fmt, uint32_t usage, uint32_t pool, uint32_t ms = 0, uint32_t msq = 0) {
        desc.width = w ? w : 1u;
        desc.height = h ? h : 1u;
        desc.format = fmt ? fmt : UMESHU_D3DFMT_A8R8G8B8;
        desc.type = UMESHU_D3DRTYPE_SURFACE;
        desc.usage = usage;
        desc.pool = pool;
        desc.multi_sample_type = ms;
        desc.multi_sample_quality = msq;
        row_pitch = desc.width * d3d9BytesPerPixel(desc.format);
        if (isPlanar420(desc.format)) row_pitch = (row_pitch + 3u) & ~3u;
        if (isBlockCompressedFormat(desc.format)) row_pitch = computeD3D9RowBytes(desc.format, desc.width, 0);
        pixels.assign(computeLockedRectLayout(desc.format, desc.width, desc.height, row_pitch, nullptr).required_bytes, 0u);
    }
};

struct MockD3D9Texture {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t format = UMESHU_D3DFMT_A8R8G8B8;
    uint32_t usage = 0;
    uint32_t pool = UMESHU_D3DPOOL_DEFAULT;
    uint32_t filter = UMESHU_D3DTEXF_LINEAR;
    bool full_dirty = true;
    std::vector<umeshu_d3d9_rect_t> dirty_rects;
    std::vector<std::shared_ptr<MockD3D9Surface>> levels;
    uint32_t exposedLevels() const {
        return (usage & UMESHU_D3DUSAGE_AUTOGENMIPMAP) ? 1u : uint32_t(levels.size());
    }
};

struct MockD3D9Buffer {
    umeshu_d3d9_buffer_desc_t desc{};
    std::vector<uint8_t> data;
};

struct MockD3D9VertexDecl {
    std::vector<umeshu_d3d9_vertex_element_t> elements;
    bool has_position_t = false;
    bool has_color = false;
    uint16_t pos_offset = 0;
    uint16_t color_offset = 0;
    uint8_t color_type = UMESHU_D3DDECLTYPE_D3DCOLOR;
};

struct MockD3D9Shader {
    std::vector<uint32_t> tokens;
};

struct MockD3D9SwapChain {
    uint64_t focus_window = 0;
    umeshu_d3d_dirty_region_t last_dirty{};
    umeshu_d3d9_present_params_t pp{};
    umeshu_d3d9_display_mode_t mode{};
    std::shared_ptr<MockD3D9Surface> backbuffer;
    std::vector<uint8_t> front;
    uint32_t present_count = 0;
};

uint32_t defaultTextureStage(uint32_t stage, uint32_t type) {
    switch (type) {
        case 1: return stage ? 1 : 4; // COLOROP: DISABLE or MODULATE
        case 4: return stage ? 1 : 2; // ALPHAOP: DISABLE or SELECTARG1
        case 2: case 5: return 2; // ARG1: TEXTURE
        case 3: case 6: case 26: case 27: case 28: return 1; // CURRENT
        case 11: return stage; // TEXCOORDINDEX
        default: return 0;
    }
}

uint32_t defaultSampler(uint32_t type) {
    switch (type) {
        case 1: case 2: case 3: return 1; // WRAP
        case 5: case 6: return UMESHU_D3DTEXF_POINT;
        case 10: return 1; // MAXANISOTROPY
        default: return 0;
    }
}

struct MockD3D9StateSnapshot {
    MockClipState clip;
    std::unordered_map<uint64_t, uint32_t> tex_stage_states;
    std::unordered_map<uint64_t, uint32_t> sampler_states;
    uint32_t fvf = 0;
    std::shared_ptr<MockD3D9VertexDecl> vdecl;
    std::shared_ptr<MockD3D9Shader> vs;
    std::shared_ptr<MockD3D9Shader> ps;
    std::shared_ptr<MockD3D9Buffer> ib;
    std::shared_ptr<MockD3D9Buffer> streams[16];
    uint32_t stream_offset[16]{};
    uint32_t stream_stride[16]{};
    uint32_t stream_freq[16]{};
    std::shared_ptr<MockD3D9Texture> textures[16];
    umeshu_d3d9_viewport_t viewport{};
    umeshu_d3d9_rect_t scissor{};
    std::unordered_map<uint32_t, uint32_t> render_states;
    std::unordered_map<uint32_t, umeshu_d3d9_matrix_t> transforms;
    std::unordered_map<uint32_t, umeshu_d3d9_light_t> lights;
    std::unordered_map<uint32_t, bool> light_enabled;
    umeshu_d3d9_material_t material{};
};

struct MockD3D9Device;

struct MockD3D9StateBlock {
    std::weak_ptr<MockD3D9Device> device;
    uint32_t type = UMESHU_D3DSBT_ALL;
    MockD3D9StateSnapshot snapshot;

    // A Begin/End block records individual texture keys. Capture refreshes
    // those values without extending the set; Apply leaves other keys alone.
    void transfer(MockD3D9StateSnapshot& live, bool capture) {
        auto& dst = capture ? snapshot : live;
        const auto& src = capture ? live : snapshot;
        if (type == UMESHU_D3DSBT_ALL) {
            dst = src;
            return;
        }
        auto stages = std::move(dst.tex_stage_states);
        auto samplers = std::move(dst.sampler_states);
        dst = src;
        if (type) {
            const bool vertex = type == UMESHU_D3DSBT_VERTEXSTATE;
            if (vertex) dst.tex_stage_states = std::move(stages);
            // Vertex blocks capture displacement offsets, pixel blocks capture
            // address/filter settings on the pixel and displacement samplers.
            auto selected = [vertex](uint64_t key) {
                uint32_t sampler = uint32_t(key >> 32), setting = uint32_t(key);
                return vertex ? sampler >= 257 && setting == 13 : sampler <= 256 && setting <= 12;
            };
            for (auto it = samplers.begin(); it != samplers.end();) {
                if (selected(it->first)) it = samplers.erase(it);
                else ++it;
            }
            for (auto [key, value] : src.sampler_states)
                if (selected(key)) samplers[key] = value;
            dst.sampler_states = std::move(samplers);
        } else {
            auto transferKeys = [capture](auto& saved, const auto& input, auto& output, auto initial) {
                if (capture) {
                    for (auto& [key, value] : saved) {
                        auto it = input.find(key);
                        value = it == input.end() ? initial(uint32_t(key >> 32), uint32_t(key)) : it->second;
                    }
                } else {
                    for (auto [key, value] : input) saved[key] = value;
                }
                output = std::move(saved);
            };
            transferKeys(stages, src.tex_stage_states, dst.tex_stage_states, defaultTextureStage);
            transferKeys(samplers, src.sampler_states, dst.sampler_states,
                         [](uint32_t, uint32_t key) { return defaultSampler(key); });
        }
    }
};

struct MockD3D9Query {
    uint32_t type = UMESHU_D3DQUERYTYPE_EVENT;
    bool issued_end = false;
    uint32_t pixels_drawn = 0;
};

struct MockD3D9Device {
    MockColorState color;
    std::shared_ptr<MockD3D9Interface> parent;
    uint32_t adapter = 0;
    uint32_t dev_type = UMESHU_D3DDEVTYPE_HAL;
    uint64_t focus_window = 0;
    uint32_t behavior_flags = 0;
    bool is_ex = false;
    bool in_scene = false;
    bool recording_state_block = false;
    uint32_t pixels_drawn_total = 0;

    std::vector<std::shared_ptr<MockD3D9SwapChain>> swapchains;
    std::shared_ptr<MockD3D9Surface> render_targets[4];
    std::shared_ptr<MockD3D9Surface> depth_stencil;

    MockD3D9StateSnapshot state;
    MockD3D9StateSnapshot pending;
    MockD3D9StateSnapshot& writeState() {
        return recording_state_block ? pending : state;
    }
    float vs_const_f[256 * 4]{};
    int32_t vs_const_i[16 * 4]{};
    uint32_t vs_const_b[16]{};
    float ps_const_f[224 * 4]{};
    int32_t ps_const_i[16 * 4]{};
    uint32_t ps_const_b[16]{};
};

struct MockD3D9LockTable {
    std::mutex mutex;
    std::unordered_map<D3D9LockKey, ActiveD3D9Lock, D3D9LockKeyHash> locks;
};

MockD3D9LockTable& mockLocks() {
    static MockD3D9LockTable tbl;
    return tbl;
}

D3D9LockKey mockLockKey(umeshu_dxmt_handle_t h, uint32_t level) {
    return D3D9LockKey{h, level};
}

umeshu_d3d9_matrix_t identityMatrix() {
    umeshu_d3d9_matrix_t m{};
    m.m[0] = 1.0f; m.m[5] = 1.0f; m.m[10] = 1.0f; m.m[15] = 1.0f;
    return m;
}

umeshu_d3d9_matrix_t mulMat4(const umeshu_d3d9_matrix_t& a, const umeshu_d3d9_matrix_t& b) {
    umeshu_d3d9_matrix_t r{};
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

umeshu_d3d9_matrix_t getTransformOrIdentity(const MockD3D9Device& dev, uint32_t state) {
    auto it = dev.state.transforms.find(state);
    return it != dev.state.transforms.end() ? it->second : identityMatrix();
}

float edge2d(float ax, float ay, float bx, float by, float cx, float cy) {
    return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
}

struct SwVertex {
    float sx, sy;
    float r, g, b, a;
};

bool fetchVertex(
    const MockD3D9Device& dev,
    const uint8_t* vb_data,
    size_t vb_size,
    uint32_t stride,
    uint32_t base_offset,
    uint32_t vertex_index,
    const umeshu_d3d9_matrix_t& wvp,
    const umeshu_d3d9_viewport_t& vp,
    SwVertex& out)
{
    if (!vb_data || stride < 12) return false;
    const size_t base = static_cast<size_t>(base_offset) + static_cast<size_t>(vertex_index) * stride;
    if (base + 12 > vb_size) return false;

    bool pretransformed = false;
    bool has_diffuse_d3dcolor = false;
    bool has_diffuse_float4 = false;
    size_t pos_off = 0;
    size_t col_off = 0;

    if (dev.state.fvf != 0) {
        const uint32_t fvf = dev.state.fvf;
        pretransformed = ((fvf & UMESHU_D3DFVF_POSITION_MASK) == UMESHU_D3DFVF_XYZRHW);
        size_t off = pretransformed ? 16u : 12u;
        if (fvf & UMESHU_D3DFVF_NORMAL) off += 12u;
        if (fvf & UMESHU_D3DFVF_PSIZE)  off += 4u;
        if (fvf & UMESHU_D3DFVF_DIFFUSE) {
            has_diffuse_d3dcolor = true;
            col_off = off;
        }
    } else if (dev.state.vdecl) {
        pretransformed = dev.state.vdecl->has_position_t;
        pos_off = dev.state.vdecl->pos_offset;
        if (dev.state.vdecl->has_color) {
            col_off = dev.state.vdecl->color_offset;
            if (dev.state.vdecl->color_type == UMESHU_D3DDECLTYPE_FLOAT4) {
                has_diffuse_float4 = true;
            } else {
                has_diffuse_d3dcolor = true;
            }
        }
    } else {
        /* Fallback: assume XYZRHW + D3DCOLOR when stride == 20, else XYZ + D3DCOLOR */
        if (stride == 20) {
            pretransformed = true;
            has_diffuse_d3dcolor = true;
            col_off = 16;
        } else if (stride >= 16) {
            has_diffuse_d3dcolor = true;
            col_off = 12;
        }
    }

    float pos[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    if (base + pos_off + 12 > vb_size) return false;
    std::memcpy(pos, vb_data + base + pos_off, 12);

    if (pretransformed) {
        out.sx = pos[0];
        out.sy = pos[1];
    } else {
        /* Row-vector multiplication: v * WVP (standard D3D9 convention) */
        const float cx = pos[0] * wvp.m[0] + pos[1] * wvp.m[4] + pos[2] * wvp.m[8]  + wvp.m[12];
        const float cy = pos[0] * wvp.m[1] + pos[1] * wvp.m[5] + pos[2] * wvp.m[9]  + wvp.m[13];
        const float cw = pos[0] * wvp.m[3] + pos[1] * wvp.m[7] + pos[2] * wvp.m[11] + wvp.m[15];
        const float inv_w = (std::fabs(cw) > 1e-6f) ? (1.0f / cw) : 1.0f;
        const float ndc_x = cx * inv_w;
        const float ndc_y = cy * inv_w;
        out.sx = static_cast<float>(vp.x) + (ndc_x * 0.5f + 0.5f) * static_cast<float>(vp.width);
        out.sy = static_cast<float>(vp.y) + (0.5f - ndc_y * 0.5f) * static_cast<float>(vp.height);
    }

    if (has_diffuse_d3dcolor && base + col_off + 4 <= vb_size) {
        uint32_t argb = 0;
        std::memcpy(&argb, vb_data + base + col_off, 4);
        out.a = static_cast<float>((argb >> 24) & 0xFFu) / 255.0f;
        out.r = static_cast<float>((argb >> 16) & 0xFFu) / 255.0f;
        out.g = static_cast<float>((argb >> 8)  & 0xFFu) / 255.0f;
        out.b = static_cast<float>( argb        & 0xFFu) / 255.0f;
    } else if (has_diffuse_float4 && base + col_off + 16 <= vb_size) {
        float rgba[4];
        std::memcpy(rgba, vb_data + base + col_off, 16);
        out.r = rgba[0]; out.g = rgba[1]; out.b = rgba[2]; out.a = rgba[3];
    } else {
        out.r = 1.0f; out.g = 1.0f; out.b = 1.0f; out.a = 1.0f;
    }
    return true;
}

uint32_t rasterizeTriangle(MockD3D9Surface* rt, const SwVertex v[3]) {
    if (!rt || d3d9BytesPerPixel(rt->desc.format) != 4u) return 0;

    float area = edge2d(v[0].sx, v[0].sy, v[1].sx, v[1].sy, v[2].sx, v[2].sy);
    if (std::fabs(area) < 1e-6f) return 0;
    const bool flip = area < 0.0f;
    if (flip) area = -area;

    const int min_x = std::max(0, static_cast<int>(std::floor(std::min({v[0].sx, v[1].sx, v[2].sx}))));
    const int max_x = std::min(static_cast<int>(rt->desc.width) - 1,
                               static_cast<int>(std::ceil(std::max({v[0].sx, v[1].sx, v[2].sx}))));
    const int min_y = std::max(0, static_cast<int>(std::floor(std::min({v[0].sy, v[1].sy, v[2].sy}))));
    const int max_y = std::min(static_cast<int>(rt->desc.height) - 1,
                               static_cast<int>(std::ceil(std::max({v[0].sy, v[1].sy, v[2].sy}))));

    uint32_t pixels_written = 0;
    const float inv_area = 1.0f / area;
    for (int y = min_y; y <= max_y; y++) {
        for (int x = min_x; x <= max_x; x++) {
            const float px = static_cast<float>(x) + 0.5f;
            const float py = static_cast<float>(y) + 0.5f;
            float w0 = edge2d(v[1].sx, v[1].sy, v[2].sx, v[2].sy, px, py);
            float w1 = edge2d(v[2].sx, v[2].sy, v[0].sx, v[0].sy, px, py);
            float w2 = edge2d(v[0].sx, v[0].sy, v[1].sx, v[1].sy, px, py);
            if (flip) { w0 = -w0; w1 = -w1; w2 = -w2; }
            if (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) {
                const float l0 = w0 * inv_area;
                const float l1 = w1 * inv_area;
                const float l2 = w2 * inv_area;
                const uint8_t r = clampUnorm8(l0 * v[0].r + l1 * v[1].r + l2 * v[2].r);
                const uint8_t g = clampUnorm8(l0 * v[0].g + l1 * v[1].g + l2 * v[2].g);
                const uint8_t b = clampUnorm8(l0 * v[0].b + l1 * v[1].b + l2 * v[2].b);
                const uint8_t a = clampUnorm8(l0 * v[0].a + l1 * v[1].a + l2 * v[2].a);
                uint8_t* dst = rt->pixels.data() + static_cast<size_t>(y) * rt->row_pitch + static_cast<size_t>(x) * 4u;
                writePixelColor(dst, rt->desc.format, r, g, b, a);
                pixels_written++;
            }
        }
    }
    return pixels_written;
}

void drawTrianglesFromStream(
    MockD3D9Device& dev,
    uint32_t prim_type,
    uint32_t prim_count,
    const uint8_t* vb_data,
    size_t vb_size,
    uint32_t stride,
    uint32_t base_offset,
    uint32_t start_vertex,
    const uint8_t* ib_data,
    size_t ib_size,
    uint32_t index_format,
    uint32_t start_index,
    int32_t base_vertex_index)
{
    auto rt = dev.render_targets[0];
    if (!rt || !vb_data || prim_count == 0) return;

    umeshu_d3d9_viewport_t vp = dev.state.viewport;
    if (vp.width == 0 || vp.height == 0) {
        vp.x = 0; vp.y = 0;
        vp.width = rt->desc.width;
        vp.height = rt->desc.height;
        vp.min_z = 0.0f; vp.max_z = 1.0f;
    }

    const umeshu_d3d9_matrix_t world = getTransformOrIdentity(dev, UMESHU_D3DTS_WORLD);
    const umeshu_d3d9_matrix_t view  = getTransformOrIdentity(dev, UMESHU_D3DTS_VIEW);
    const umeshu_d3d9_matrix_t proj  = getTransformOrIdentity(dev, UMESHU_D3DTS_PROJECTION);
    const umeshu_d3d9_matrix_t wvp   = mulMat4(mulMat4(world, view), proj);

    auto readIndex = [&](uint32_t idx_pos, uint32_t& out_vi) -> bool {
        if (!ib_data) {
            out_vi = start_vertex + idx_pos;
            return true;
        }
        const uint32_t pos = start_index + idx_pos;
        if (index_format == UMESHU_D3DFMT_INDEX32) {
            if (static_cast<size_t>(pos + 1) * 4u > ib_size) return false;
            uint32_t raw = 0;
            std::memcpy(&raw, ib_data + static_cast<size_t>(pos) * 4u, 4);
            const int64_t shifted = static_cast<int64_t>(raw) + static_cast<int64_t>(base_vertex_index);
            if (shifted < 0) return false;
            out_vi = static_cast<uint32_t>(shifted);
            return true;
        } else {
            if (static_cast<size_t>(pos + 1) * 2u > ib_size) return false;
            uint16_t raw = 0;
            std::memcpy(&raw, ib_data + static_cast<size_t>(pos) * 2u, 2);
            const int64_t shifted = static_cast<int64_t>(raw) + static_cast<int64_t>(base_vertex_index);
            if (shifted < 0) return false;
            out_vi = static_cast<uint32_t>(shifted);
            return true;
        }
    };

    for (uint32_t p = 0; p < prim_count; p++) {
        uint32_t i0 = 0, i1 = 0, i2 = 0;
        if (prim_type == UMESHU_D3DPT_TRIANGLELIST) {
            if (!readIndex(p * 3u + 0u, i0) || !readIndex(p * 3u + 1u, i1) || !readIndex(p * 3u + 2u, i2)) break;
        } else if (prim_type == UMESHU_D3DPT_TRIANGLESTRIP) {
            if (!readIndex(p + 0u, i0) || !readIndex(p + 1u, i1) || !readIndex(p + 2u, i2)) break;
        } else if (prim_type == UMESHU_D3DPT_TRIANGLEFAN) {
            if (!readIndex(0u, i0) || !readIndex(p + 1u, i1) || !readIndex(p + 2u, i2)) break;
        } else {
            break;
        }

        SwVertex tri[3];
        if (fetchVertex(dev, vb_data, vb_size, stride, base_offset, i0, wvp, vp, tri[0]) &&
            fetchVertex(dev, vb_data, vb_size, stride, base_offset, i1, wvp, vp, tri[1]) &&
            fetchVertex(dev, vb_data, vb_size, stride, base_offset, i2, wvp, vp, tri[2])) {
            dev.pixels_drawn_total += rasterizeTriangle(rt.get(), tri);
        }
    }
}

std::shared_ptr<MockD3D9SwapChain> lookupSwapChain(
    HandleTable& handles, umeshu_dxmt_handle_t object, uint32_t index, bool from_chain) {
    if (from_chain) return lookupShared<MockD3D9SwapChain>(handles, object, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN);
    auto dev = lookupShared<MockD3D9Device>(handles, object, UMESHU_DXMT_KIND_D3D9_DEVICE);
    return dev && index < dev->swapchains.size() ? dev->swapchains[index] : nullptr;
}

void initSwapChainFromPP(MockD3D9SwapChain& sc, umeshu_d3d9_present_params_t& pp,
                         const umeshu_d3d9_display_mode_ex_t* mode = nullptr) {
    if (pp.back_buffer_width == 0)  pp.back_buffer_width  = pp.client_width  ? pp.client_width  : 640u;
    if (pp.back_buffer_height == 0) pp.back_buffer_height = pp.client_height ? pp.client_height : 480u;
    if (pp.back_buffer_format == UMESHU_D3DFMT_UNKNOWN) pp.back_buffer_format = UMESHU_D3DFMT_A8R8G8B8;
    if (pp.back_buffer_count == 0)  pp.back_buffer_count = 1u;
    sc.pp = pp;
    sc.mode = {1280, 720, 60, UMESHU_D3DFMT_X8R8G8B8};
    if (!pp.windowed) {
        sc.mode = {pp.back_buffer_width, pp.back_buffer_height, pp.fullscreen_refresh_rate_hz, pp.back_buffer_format};
        if (mode) sc.mode = {mode->width, mode->height, mode->refresh_rate, mode->format};
        if (!sc.mode.refresh_rate) sc.mode.refresh_rate = 60;
    }
    sc.front.clear();
    sc.backbuffer = std::make_shared<MockD3D9Surface>();
    sc.backbuffer->allocate(
        pp.back_buffer_width, pp.back_buffer_height, pp.back_buffer_format,
        UMESHU_D3DUSAGE_RENDERTARGET, UMESHU_D3DPOOL_DEFAULT,
        pp.multi_sample_type, pp.multi_sample_quality);
}

int32_t lockMockSurfaceRect(
    umeshu_dxmt_handle_t handle,
    uint32_t level,
    MockD3D9Surface& surf,
    std::shared_ptr<BackendObject> owner_ref,
    umeshu_d3d9_lock_rect_params_t* p,
    const umeshu::guest::BridgeContext& ctx,
    BackendCounters& counters)
{
    const auto layout = computeLockedRectLayout(surf.desc.format, surf.desc.width, surf.desc.height,
                                                surf.row_pitch, p->has_rect ? &p->rect : nullptr);
    if (!layout.required_bytes) return UMESHU_D3DERR_INVALIDCALL;
    uint8_t* bits = surf.pixels.data();
    if (p->has_rect && !isPlanar420(surf.desc.format)) {
        const uint32_t block = isBlockCompressedFormat(surf.desc.format) ? 4u : 1u;
        if (p->rect.left % block || p->rect.top % block) return UMESHU_D3DERR_INVALIDCALL;
        bits += size_t(p->rect.top / block) * surf.row_pitch
              + computeD3D9RowBytes(surf.desc.format, p->rect.left, p->rect.left * d3d9BytesPerPixel(surf.desc.format));
    }
    auto& tbl = mockLocks();
    std::lock_guard<std::mutex> lock(tbl.mutex);
    const auto key = mockLockKey(handle, level);
    if (surf.dc || tbl.locks.count(key)) return UMESHU_D3DERR_INVALIDCALL;
    ActiveD3D9Lock active{};
    HRESULT hr = prepareD3D9Lock(*p, bits, surf.row_pitch, layout, std::move(owner_ref), ctx, active, counters);
    if (SUCCEEDED(hr)) tbl.locks[key] = std::move(active);
    return hr;
}

int32_t unlockMockKey(umeshu_dxmt_handle_t handle, uint32_t level, const umeshu::guest::BridgeContext& ctx) {
    ActiveD3D9Lock active{};
    bool found = false;
    {
        auto& tbl = mockLocks();
        std::lock_guard<std::mutex> lock(tbl.mutex);
        auto it = tbl.locks.find(mockLockKey(handle, level));
        if (it != tbl.locks.end()) {
            active = std::move(it->second);
            found = true;
            tbl.locks.erase(it);
        }
    }
    if (found) {
        if (!active.matchesInstance(ctx)) return UMESHU_D3DERR_INVALIDCALL;
        active.copyBack();
    }
    return UMESHU_D3D_OK;
}

} // namespace

int32_t dispatchD3D9State(
    uint32_t opcode,
    void* raw_params,
    HandleTable& handles,
    BackendCounters& counters,
    const umeshu::guest::BridgeContext& ctx) {
    switch (opcode) {
        case UMESHU_DXMT_OP_D3D9_CREATE: {
            auto* p = static_cast<umeshu_d3d9_create_params_t*>(raw_params);
            auto d3d = std::make_shared<MockD3D9Interface>();
            d3d->sdk_version = p->sdk_version;
            d3d->is_ex = (p->is_ex != 0);
            p->out_d3d9 = insertShared(handles, UMESHU_DXMT_KIND_D3D9_INTERFACE, std::move(d3d));
            return p->out_d3d9 ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_COUNT: {
            auto* p = static_cast<umeshu_d3d9_adapter_count_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Interface>(handles, p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            p->out_count = 1u;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_IDENTIFIER: {
            auto* p = static_cast<umeshu_d3d9_adapter_identifier_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Interface>(handles, p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            if (p->adapter != 0) return UMESHU_D3DERR_INVALIDCALL;
            std::memset(&p->identifier, 0, sizeof(p->identifier));
            std::strncpy(p->identifier.driver, "umeshu_d3d9.dll", sizeof(p->identifier.driver) - 1);
            std::strncpy(p->identifier.description, "Umeshu DXMT Mock", sizeof(p->identifier.description) - 1);
            std::strncpy(p->identifier.device_name, "\\\\.\\DISPLAY1", sizeof(p->identifier.device_name) - 1);
            p->identifier.driver_version_low = 0x00010000u;
            p->identifier.driver_version_high = 0x00090000;
            p->identifier.vendor_id = 0x5143u;
            p->identifier.device_id = 0x0740u;
            p->identifier.guid_data1 = 0x554D4553u;
            p->identifier.whql_level = 1u;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MODE_COUNT: {
            auto* p = static_cast<umeshu_d3d9_adapter_mode_count_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Interface>(handles, p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE) || p->adapter != 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            p->out_count = (p->format == UMESHU_D3DFMT_X8R8G8B8 || p->format == UMESHU_D3DFMT_A8R8G8B8) ? 2u : 0u;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_ENUM_ADAPTER_MODES: {
            auto* p = static_cast<umeshu_d3d9_enum_adapter_modes_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Interface>(handles, p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE) || p->adapter != 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            if (p->mode_index == 0) {
                p->out_mode = { 1280u, 720u, 60u, p->format ? p->format : UMESHU_D3DFMT_X8R8G8B8 };
                return UMESHU_D3D_OK;
            }
            if (p->mode_index == 1) {
                p->out_mode = { 1920u, 1080u, 60u, p->format ? p->format : UMESHU_D3DFMT_X8R8G8B8 };
                return UMESHU_D3D_OK;
            }
            return UMESHU_D3DERR_INVALIDCALL;
        }

        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_DISPLAY_MODE: {
            auto* p = static_cast<umeshu_d3d9_adapter_display_mode_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Interface>(handles, p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE) || p->adapter != 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            p->out_mode = { 1280u, 720u, 60u, UMESHU_D3DFMT_X8R8G8B8 };
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_TYPE:
        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT:
        case UMESHU_DXMT_OP_D3D9_CHECK_DEPTH_STENCIL_MATCH:
        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT_CONV: {
            auto* p = static_cast<umeshu_d3d9_check_device_type_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Interface>(handles, p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE) || p->adapter != 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_MULTISAMPLE: {
            auto* p = static_cast<umeshu_d3d9_check_multisample_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Interface>(handles, p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE) || p->adapter != 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            p->out_quality_levels = 1u;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_GET_DEVICE_CAPS: {
            auto* p = static_cast<umeshu_d3d9_get_caps_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Interface>(handles, p->object, UMESHU_DXMT_KIND_D3D9_INTERFACE) || p->adapter != 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            UMESHU_D3DCAPS9 caps{};
            fillMockCaps(caps, p->adapter, p->dev_type);
            std::memcpy(&p->out_caps, &caps, sizeof(caps));
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MONITOR: {
            auto* p = static_cast<umeshu_d3d9_get_monitor_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Interface>(handles, p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE) || p->adapter != 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            p->out_monitor = 1ULL;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_CREATE_DEVICE: {
            auto* p = static_cast<umeshu_d3d9_create_device_params_t*>(raw_params);
            auto d3d = lookupShared<MockD3D9Interface>(handles, p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!d3d || p->adapter != 0) return UMESHU_D3DERR_INVALIDCALL;

            auto dev = std::make_shared<MockD3D9Device>();
            dev->parent = d3d;
            dev->adapter = p->adapter;
            dev->dev_type = p->dev_type;
            dev->focus_window = p->focus_window;
            dev->behavior_flags = p->behavior_flags;
            dev->is_ex = (p->is_ex != 0) || d3d->is_ex;

            auto sc = std::make_shared<MockD3D9SwapChain>();
            sc->focus_window = dev->focus_window;
            initSwapChainFromPP(*sc, p->present_params, p->has_fullscreen_mode ? &p->fullscreen_mode : nullptr);
            dev->swapchains.push_back(sc);
            dev->render_targets[0] = sc->backbuffer;
            if (p->present_params.enable_auto_depth_stencil) {
                dev->depth_stencil = std::make_shared<MockD3D9Surface>();
                dev->depth_stencil->allocate(
                    p->present_params.back_buffer_width, p->present_params.back_buffer_height,
                    p->present_params.auto_depth_stencil_format ? p->present_params.auto_depth_stencil_format : UMESHU_D3DFMT_D24S8,
                    UMESHU_D3DUSAGE_DEPTHSTENCIL, UMESHU_D3DPOOL_DEFAULT);
            }
            dev->state.viewport = { 0u, 0u, p->present_params.back_buffer_width, p->present_params.back_buffer_height, 0.0f, 1.0f };
            dev->state.scissor = { 0, 0, static_cast<int32_t>(p->present_params.back_buffer_width),
                                   static_cast<int32_t>(p->present_params.back_buffer_height) };
            dev->state.render_states[UMESHU_D3DRS_CULLMODE] = UMESHU_D3DCULL_CCW;
            dev->state.render_states[UMESHU_D3DRS_LIGHTING] = 1u;

            p->out_device = insertShared(handles, UMESHU_DXMT_KIND_D3D9_DEVICE, std::move(dev));
            return p->out_device ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        /* ---------- IDirect3DDevice9 / Ex ---------- */

        case UMESHU_DXMT_OP_D3D9_DEV_TEST_COOPERATIVE_LEVEL: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_AVAIL_TEX_MEM: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            p->out_value = 2u * 1024u * 1024u * 1024u;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_DIRECT3D: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || !dev->parent) return UMESHU_D3DERR_INVALIDCALL;
            p->out_handle = insertShared(handles, UMESHU_DXMT_KIND_D3D9_INTERFACE, dev->parent);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_DEVICE_CAPS: {
            auto* p = static_cast<umeshu_d3d9_get_caps_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->object, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            UMESHU_D3DCAPS9 caps{};
            fillMockCaps(caps, dev->adapter, dev->dev_type);
            std::memcpy(&p->out_caps, &caps, sizeof(caps));
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CLIP_STATE: {
            auto* p = static_cast<umeshu_d3d_clip_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            auto& state = p->op == UMESHU_SET_CLIP_PLANE ? dev->writeState() : dev->state;
            return state.clip.apply(*p);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE: {
            auto* p = static_cast<umeshu_d3d_color_params_t*>(raw_params);
            if ((p->op == UMESHU_GET_GAMMA || p->op == UMESHU_SET_GAMMA) && p->index)
                return UMESHU_D3DERR_INVALIDCALL;
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            return dev->color.apply(*p);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_RASTER_STATUS:
        case UMESHU_DXMT_OP_D3D9_SC_GET_RASTER_STATUS:
        case UMESHU_DXMT_OP_D3D9_DEV_WAIT_VBLANK: {
            auto* p = static_cast<umeshu_d3d9_raster_params_t*>(raw_params);
            auto sc = lookupSwapChain(handles, p->object, p->swapchain_index,
                                      opcode == UMESHU_DXMT_OP_D3D9_SC_GET_RASTER_STATUS);
            if (!sc) return UMESHU_D3DERR_INVALIDCALL;
            return rasterStatus(*p, sc->mode.height, sc->mode.refresh_rate,
                                opcode == UMESHU_DXMT_OP_D3D9_DEV_WAIT_VBLANK);
        }

        case UMESHU_DXMT_OP_D3D9_SC_GET_FRONT_BUFFER:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_FRONT_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_front_buffer_params_t*>(raw_params);
            auto sc = lookupSwapChain(handles, p->object, p->swapchain_index,
                                      opcode == UMESHU_DXMT_OP_D3D9_SC_GET_FRONT_BUFFER);
            if (!sc) return UMESHU_D3DERR_INVALIDCALL;
            auto dst = lookupShared<MockD3D9Surface>(handles, p->destination, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!dst || dst->desc.pool != UMESHU_D3DPOOL_SYSTEMMEM ||
                dst->desc.width != sc->pp.back_buffer_width || dst->desc.height != sc->pp.back_buffer_height ||
                dst->pixels.size() != sc->backbuffer->pixels.size()) return UMESHU_D3DERR_INVALIDCALL;
            const auto& frame = sc->front.empty() ? sc->backbuffer->pixels : sc->front;
            std::memcpy(dst->pixels.data(), frame.data(), frame.size());
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_DISPLAY_MODE: {
            auto* p = static_cast<umeshu_d3d9_dev_display_mode_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || p->swapchain_index >= dev->swapchains.size()) return UMESHU_D3DERR_INVALIDCALL;
            p->out_mode = dev->swapchains[p->swapchain_index]->mode;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_CREATION_PARAMS: {
            auto* p = static_cast<umeshu_d3d9_dev_creation_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            p->adapter_ordinal = dev->adapter;
            p->device_type = dev->dev_type;
            p->focus_window = dev->focus_window;
            p->behavior_flags = dev->behavior_flags;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_RESET: {
            auto* p = static_cast<umeshu_d3d9_dev_reset_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || dev->swapchains.empty()) return UMESHU_D3DERR_INVALIDCALL;
            if (!p->is_ex) dev->state = MockD3D9StateSnapshot{};
            auto sc = dev->swapchains[0];
            initSwapChainFromPP(*sc, p->present_params, p->has_fullscreen_mode ? &p->fullscreen_mode : nullptr);
            dev->render_targets[0] = sc->backbuffer;
            for (int i = 1; i < 4; i++) dev->render_targets[i].reset();
            if (p->present_params.enable_auto_depth_stencil) {
                dev->depth_stencil = std::make_shared<MockD3D9Surface>();
                dev->depth_stencil->allocate(
                    p->present_params.back_buffer_width, p->present_params.back_buffer_height,
                    p->present_params.auto_depth_stencil_format ? p->present_params.auto_depth_stencil_format : UMESHU_D3DFMT_D24S8,
                    UMESHU_D3DUSAGE_DEPTHSTENCIL, UMESHU_D3DPOOL_DEFAULT);
            } else {
                dev->depth_stencil.reset();
            }
            dev->state.viewport = { 0u, 0u, p->present_params.back_buffer_width, p->present_params.back_buffer_height, 0.0f, 1.0f };
            dev->state.scissor = { 0, 0, static_cast<int32_t>(p->present_params.back_buffer_width),
                                   static_cast<int32_t>(p->present_params.back_buffer_height) };
            dev->in_scene = false;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_PRESENT: {
            auto* p = static_cast<umeshu_d3d9_present_call_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->object, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || dev->swapchains.empty()) return UMESHU_D3DERR_INVALIDCALL;
            if (p->dirty.present && !validPresentRect(p->dirty.bounds)) return E_INVALIDARG;
            dev->swapchains[0]->last_dirty = p->dirty;
            dev->swapchains[0]->front = dev->swapchains[0]->backbuffer->pixels;
            dev->swapchains[0]->present_count++;
            counters.present.fetch_add(1, std::memory_order_relaxed);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_BACK_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_get_back_buffer_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->object, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || p->swapchain_index >= dev->swapchains.size() || p->back_buffer_index != 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            p->out_surface = insertShared(handles, UMESHU_DXMT_KIND_D3D9_SURFACE, dev->swapchains[p->swapchain_index]->backbuffer);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_ADD_SWAPCHAIN: {
            auto* p = static_cast<umeshu_d3d9_create_swapchain_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            auto sc = std::make_shared<MockD3D9SwapChain>();
            sc->focus_window = dev->focus_window;
            initSwapChainFromPP(*sc, p->present_params);
            // Only implicit heads are indexed by the device. The handle owns this chain.
            p->out_swapchain = insertShared(handles, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN, std::move(sc));
            return p->out_swapchain ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_SWAPCHAIN: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || p->index >= dev->swapchains.size()) return UMESHU_D3DERR_INVALIDCALL;
            p->out_handle = insertShared(handles, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN, dev->swapchains[p->index]);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_NUM_SWAPCHAINS: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            p->out_value = static_cast<uint32_t>(dev->swapchains.size());
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_BEGIN_SCENE: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            dev->in_scene = true;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_END_SCENE: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            dev->in_scene = false;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CLEAR: {
            auto* p = static_cast<umeshu_d3d9_clear_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            const umeshu_d3d9_rect_t* rects = nullptr;
            if (p->count > 0) {
                if (!p->rects_ptr ||
                    !umeshu::guest::decodeGuestArrayConst(ctx, p->rects_ptr, p->count, &rects)) {
                    return UMESHU_D3DERR_INVALIDCALL;
                }
            }
            if ((p->flags & UMESHU_D3DCLEAR_TARGET) && dev->render_targets[0]) {
                auto& rt = *dev->render_targets[0];
                if (d3d9BytesPerPixel(rt.desc.format) == 4u) {
                    const uint8_t a = static_cast<uint8_t>((p->color >> 24) & 0xFFu);
                    const uint8_t r = static_cast<uint8_t>((p->color >> 16) & 0xFFu);
                    const uint8_t g = static_cast<uint8_t>((p->color >> 8)  & 0xFFu);
                    const uint8_t b = static_cast<uint8_t>( p->color        & 0xFFu);
                    auto clearRect = [&](int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
                        x1 = std::max(0, std::min(x1, static_cast<int32_t>(rt.desc.width)));
                        y1 = std::max(0, std::min(y1, static_cast<int32_t>(rt.desc.height)));
                        x2 = std::max(x1, std::min(x2, static_cast<int32_t>(rt.desc.width)));
                        y2 = std::max(y1, std::min(y2, static_cast<int32_t>(rt.desc.height)));
                        for (int32_t y = y1; y < y2; y++) {
                            uint8_t* row = rt.pixels.data() + static_cast<size_t>(y) * rt.row_pitch;
                            for (int32_t x = x1; x < x2; x++) {
                                writePixelColor(row + static_cast<size_t>(x) * 4u, rt.desc.format, r, g, b, a);
                            }
                        }
                    };
                    if (p->count > 0 && rects) {
                        for (uint32_t i = 0; i < p->count; i++) {
                            clearRect(rects[i].left, rects[i].top, rects[i].right, rects[i].bottom);
                        }
                    } else {
                        clearRect(0, 0, static_cast<int32_t>(rt.desc.width), static_cast<int32_t>(rt.desc.height));
                    }
                }
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_TRANSFORM: {
            auto* p = static_cast<umeshu_d3d9_transform_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            dev->state.transforms[p->state] = p->matrix;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_TRANSFORM: {
            auto* p = static_cast<umeshu_d3d9_transform_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            p->matrix = getTransformOrIdentity(*dev, p->state);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VIEWPORT: {
            auto* p = static_cast<umeshu_d3d9_viewport_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            dev->state.viewport = p->viewport;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_VIEWPORT: {
            auto* p = static_cast<umeshu_d3d9_viewport_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            p->viewport = dev->state.viewport;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_MATERIAL:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_MATERIAL: {
            auto* p = static_cast<umeshu_d3d9_material_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_MATERIAL) p->material = dev->state.material;
            else dev->writeState().material = p->material;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_LIGHT: {
            auto* p = static_cast<umeshu_d3d9_light_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT) {
                auto it = dev->state.lights.find(p->index);
                if (it == dev->state.lights.end()) return UMESHU_D3DERR_INVALIDCALL;
                p->light = it->second;
            } else {
                dev->writeState().lights[p->index] = p->light;
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT_ENABLE:
        case UMESHU_DXMT_OP_D3D9_DEV_LIGHT_ENABLE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT_ENABLE) {
                if (!dev->state.lights.count(p->index)) return UMESHU_D3DERR_INVALIDCALL;
                p->value = dev->state.light_enabled[p->index] ? 128u : 0u;
            } else {
                auto& lights = dev->writeState().lights;
                if (!lights.count(p->index)) {
                    auto& light = lights[p->index];
                    light.type = 3; // D3DLIGHT_DIRECTIONAL
                    light.direction[2] = 1;
                    light.diffuse[0] = light.diffuse[1] = light.diffuse[2] = 1;
                }
                dev->writeState().light_enabled[p->index] = p->value != 0;
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            dev->writeState().render_states[p->key] = p->value;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            auto it = dev->state.render_states.find(p->key);
            p->value = (it != dev->state.render_states.end()) ? it->second : 0u;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d9_state_block_create_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            auto sb = std::make_shared<MockD3D9StateBlock>();
            sb->device = dev;
            sb->type = p->sb_type;
            sb->snapshot = dev->state;
            p->out_state_block = insertShared(handles, UMESHU_DXMT_KIND_D3D9_STATE_BLOCK, std::move(sb));
            return p->out_state_block ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_BEGIN_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || dev->recording_state_block) return UMESHU_D3DERR_INVALIDCALL;
            dev->pending = dev->state;
            dev->pending.tex_stage_states.clear();
            dev->pending.sampler_states.clear();
            dev->recording_state_block = true;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_END_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d9_state_block_create_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || !dev->recording_state_block) return UMESHU_D3DERR_INVALIDCALL;
            dev->recording_state_block = false;
            auto sb = std::make_shared<MockD3D9StateBlock>();
            sb->device = dev;
            sb->type = 0; // Recorded, not a predefined D3DSBT_* block
            sb->snapshot = std::move(dev->pending);
            p->out_state_block = insertShared(handles, UMESHU_DXMT_KIND_D3D9_STATE_BLOCK, std::move(sb));
            return p->out_state_block ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_set_texture_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || p->stage >= 16u) return UMESHU_D3DERR_INVALIDCALL;
            dev->state.textures[p->stage] = p->texture
                ? lookupShared<MockD3D9Texture>(handles, p->texture, UMESHU_DXMT_KIND_D3D9_TEXTURE)
                : nullptr;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_set_texture_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || p->stage >= 16u) return UMESHU_D3DERR_INVALIDCALL;
            auto tex = dev->state.textures[p->stage];
            p->texture = tex ? insertShared(handles, UMESHU_DXMT_KIND_D3D9_TEXTURE, tex) : UMESHU_DXMT_HANDLE_INVALID;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_TEX_STAGE_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_TEX_STAGE_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            const uint32_t stage = std::min(7u, p->index);
            const uint32_t type = std::min(31u, p->key - 1) + 1;
            const uint64_t key = (uint64_t(stage) << 32) | type;
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_TEX_STAGE_STATE) {
                const auto& states = dev->state.tex_stage_states;
                auto it = states.find(key);
                p->value = it == states.end() ? defaultTextureStage(stage, type) : it->second;
            } else {
                dev->writeState().tex_stage_states[key] = p->value;
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_SAMPLER_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_SAMPLER_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            if (!p->key || p->key > 13) return UMESHU_D3DERR_INVALIDCALL;
            if (p->index >= 16 && (p->index < 256 || p->index > 260)) {
                p->value = 0;
                return UMESHU_D3D_OK;
            }
            const uint64_t key = (uint64_t(p->index) << 32) | p->key;
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_SAMPLER_STATE) {
                const auto& states = dev->state.sampler_states;
                auto it = states.find(key);
                p->value = it == states.end() ? defaultSampler(p->key) : it->second;
            } else {
                dev->writeState().sampler_states[key] = p->value;
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_SCISSOR_RECT:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_SCISSOR_RECT: {
            auto* p = static_cast<umeshu_d3d9_scissor_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_SCISSOR_RECT) p->rect = dev->state.scissor;
            else dev->writeState().scissor = p->rect;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_create_texture_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            if (p->width == 0 || p->height == 0) return UMESHU_D3DERR_INVALIDCALL;
            auto tex = std::make_shared<MockD3D9Texture>();
            tex->width = p->width;
            tex->height = p->height;
            tex->format = p->format ? p->format : UMESHU_D3DFMT_A8R8G8B8;
            tex->usage = p->usage;
            tex->pool = p->pool;

            uint32_t lvls = (p->usage & UMESHU_D3DUSAGE_AUTOGENMIPMAP) ? 0 : p->levels;
            if (lvls == 0) {
                uint32_t m = std::max(p->width, p->height);
                lvls = 1;
                while (m > 1) { m >>= 1; lvls++; }
            }
            uint32_t w = p->width, h = p->height;
            for (uint32_t i = 0; i < lvls; i++) {
                auto s = std::make_shared<MockD3D9Surface>();
                s->allocate(w, h, tex->format, p->usage, p->pool);
                tex->levels.push_back(std::move(s));
                if (w > 1) w >>= 1;
                if (h > 1) h >>= 1;
            }
            p->out_texture = insertShared(handles, UMESHU_DXMT_KIND_D3D9_TEXTURE, std::move(tex));
            return p->out_texture ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_create_buffer_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE) || p->length == 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto buf = std::make_shared<MockD3D9Buffer>();
            buf->desc.format = UMESHU_D3DFMT_VERTEXDATA;
            buf->desc.type = UMESHU_D3DRTYPE_VERTEXBUFFER;
            buf->desc.usage = p->usage;
            buf->desc.pool = p->pool;
            buf->desc.size = p->length;
            buf->desc.fvf = p->fvf_or_format;
            buf->data.assign(p->length, 0u);
            p->out_buffer = insertShared(handles, UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER, std::move(buf));
            return p->out_buffer ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_INDEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_create_buffer_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE) || p->length == 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto buf = std::make_shared<MockD3D9Buffer>();
            buf->desc.format = p->fvf_or_format ? p->fvf_or_format : UMESHU_D3DFMT_INDEX16;
            buf->desc.type = UMESHU_D3DRTYPE_INDEXBUFFER;
            buf->desc.usage = p->usage;
            buf->desc.pool = p->pool;
            buf->desc.size = p->length;
            buf->data.assign(p->length, 0u);
            p->out_buffer = insertShared(handles, UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER, std::move(buf));
            return p->out_buffer ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_RENDER_TARGET:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_DEPTH_STENCIL:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_OFFSCREEN_SURFACE: {
            auto* p = static_cast<umeshu_d3d9_create_surface_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE) ||
                p->width == 0 || p->height == 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto surf = std::make_shared<MockD3D9Surface>();
            uint32_t usage = 0;
            uint32_t pool = UMESHU_D3DPOOL_DEFAULT;
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_CREATE_RENDER_TARGET) {
                usage = UMESHU_D3DUSAGE_RENDERTARGET;
            } else if (opcode == UMESHU_DXMT_OP_D3D9_DEV_CREATE_DEPTH_STENCIL) {
                usage = UMESHU_D3DUSAGE_DEPTHSTENCIL;
            } else {
                pool = p->pool_or_flag;
            }
            surf->allocate(p->width, p->height, p->format, usage, pool, p->multi_sample_type, p->multi_sample_quality);
            p->out_surface = insertShared(handles, UMESHU_DXMT_KIND_D3D9_SURFACE, std::move(surf));
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_UPDATE_SURFACE: {
            auto* p = static_cast<umeshu_d3d9_update_surface_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto src = lookupShared<MockD3D9Surface>(handles, p->src_surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
            auto dst = lookupShared<MockD3D9Surface>(handles, p->dst_surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            const size_t copy_bytes = std::min(src->pixels.size(), dst->pixels.size());
            if (copy_bytes > 0) std::memcpy(dst->pixels.data(), src->pixels.data(), copy_bytes);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_UPDATE_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_two_handle_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto src = lookupShared<MockD3D9Texture>(handles, p->src, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            auto dst = lookupShared<MockD3D9Texture>(handles, p->dst, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            const size_t n = std::min(src->exposedLevels(), dst->exposedLevels());
            if (src->full_dirty) {
                for (size_t i = 0; i < n; i++) {
                    const size_t bytes = std::min(src->levels[i]->pixels.size(), dst->levels[i]->pixels.size());
                    if (bytes > 0) std::memcpy(dst->levels[i]->pixels.data(), src->levels[i]->pixels.data(), bytes);
                }
            } else if (!src->dirty_rects.empty() && n > 0) {
                auto& s0 = *src->levels[0];
                auto& d0 = *dst->levels[0];
                const uint32_t bpp = d3d9BytesPerPixel(s0.desc.format);
                const int32_t max_w = static_cast<int32_t>(std::min(s0.desc.width, d0.desc.width));
                const int32_t max_h = static_cast<int32_t>(std::min(s0.desc.height, d0.desc.height));
                if (isPlanar420(s0.desc.format)) {
                    if (s0.desc.format != d0.desc.format || s0.desc.width != d0.desc.width ||
                        s0.desc.height != d0.desc.height) return UMESHU_D3DERR_INVALIDCALL;
                    for (const auto& r : src->dirty_rects) {
                        auto layout = computeLockedRectLayout(s0.desc.format, s0.desc.width, s0.desc.height,
                                                              s0.row_pitch, &r);
                        if (!layout.required_bytes) return UMESHU_D3DERR_INVALIDCALL;
                        for (auto& plane : layout.planes) plane.guest_offset = plane.native_offset;
                        copyD3D9RectRows(s0.pixels.data(), d0.pixels.data(), layout, false);
                    }
                } else if (bpp == d3d9BytesPerPixel(d0.desc.format) && bpp > 0) {
                    for (const auto& r : src->dirty_rects) {
                        const int32_t x1 = std::max(0, std::min(r.left, max_w));
                        const int32_t y1 = std::max(0, std::min(r.top, max_h));
                        const int32_t x2 = std::max(x1, std::min(r.right, max_w));
                        const int32_t y2 = std::max(y1, std::min(r.bottom, max_h));
                        const size_t row_bytes = static_cast<size_t>(x2 - x1) * bpp;
                        if (row_bytes == 0) continue;
                        for (int32_t y = y1; y < y2; y++) {
                            std::memcpy(
                                d0.pixels.data() + static_cast<size_t>(y) * d0.row_pitch + static_cast<size_t>(x1) * bpp,
                                s0.pixels.data() + static_cast<size_t>(y) * s0.row_pitch + static_cast<size_t>(x1) * bpp,
                                row_bytes);
                        }
                    }
                }
                for (size_t i = 1; i < n; i++) {
                    const size_t bytes = std::min(src->levels[i]->pixels.size(), dst->levels[i]->pixels.size());
                    if (bytes > 0) std::memcpy(dst->levels[i]->pixels.data(), src->levels[i]->pixels.data(), bytes);
                }
            }
            src->full_dirty = false;
            src->dirty_rects.clear();
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_RT_DATA: {
            auto* p = static_cast<umeshu_d3d9_two_handle_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto src = lookupShared<MockD3D9Surface>(handles, p->src, UMESHU_DXMT_KIND_D3D9_SURFACE);
            auto dst = lookupShared<MockD3D9Surface>(handles, p->dst, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            if (src->desc.width != dst->desc.width || src->desc.height != dst->desc.height) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            const size_t bytes = std::min(src->pixels.size(), dst->pixels.size());
            if (bytes > 0) std::memcpy(dst->pixels.data(), src->pixels.data(), bytes);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_STRETCH_RECT: {
            auto* p = static_cast<umeshu_d3d9_stretch_rect_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto src = lookupShared<MockD3D9Surface>(handles, p->src_surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
            auto dst = lookupShared<MockD3D9Surface>(handles, p->dst_surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            const size_t bytes = std::min(src->pixels.size(), dst->pixels.size());
            if (bytes > 0) std::memcpy(dst->pixels.data(), src->pixels.data(), bytes);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_COLOR_FILL: {
            auto* p = static_cast<umeshu_d3d9_color_fill_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto surf = lookupShared<MockD3D9Surface>(handles, p->surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!surf) return UMESHU_D3DERR_INVALIDCALL;
            if (d3d9BytesPerPixel(surf->desc.format) == 4u) {
                const uint8_t a = static_cast<uint8_t>((p->color >> 24) & 0xFFu);
                const uint8_t r = static_cast<uint8_t>((p->color >> 16) & 0xFFu);
                const uint8_t g = static_cast<uint8_t>((p->color >> 8)  & 0xFFu);
                const uint8_t b = static_cast<uint8_t>( p->color        & 0xFFu);
                int32_t x1 = p->has_rect ? std::max(0, p->rect.left) : 0;
                int32_t y1 = p->has_rect ? std::max(0, p->rect.top) : 0;
                int32_t x2 = p->has_rect ? std::min(static_cast<int32_t>(surf->desc.width), p->rect.right) : static_cast<int32_t>(surf->desc.width);
                int32_t y2 = p->has_rect ? std::min(static_cast<int32_t>(surf->desc.height), p->rect.bottom) : static_cast<int32_t>(surf->desc.height);
                for (int32_t y = y1; y < y2; y++) {
                    uint8_t* row = surf->pixels.data() + static_cast<size_t>(y) * surf->row_pitch;
                    for (int32_t x = x1; x < x2; x++) {
                        writePixelColor(row + static_cast<size_t>(x) * 4u, surf->desc.format, r, g, b, a);
                    }
                }
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d9_set_target_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || p->index >= 4u) return UMESHU_D3DERR_INVALIDCALL;
            auto surf = p->surface ? lookupShared<MockD3D9Surface>(handles, p->surface, UMESHU_DXMT_KIND_D3D9_SURFACE) : nullptr;
            if (p->index == 0 && !surf) return UMESHU_D3DERR_INVALIDCALL;
            dev->render_targets[p->index] = surf;
            if (p->index == 0 && surf) {
                dev->state.viewport = { 0u, 0u, surf->desc.width, surf->desc.height, 0.0f, 1.0f };
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || p->index >= 4u || !dev->render_targets[p->index]) return UMESHU_D3DERR_NOTFOUND;
            p->out_handle = insertShared(handles, UMESHU_DXMT_KIND_D3D9_SURFACE, dev->render_targets[p->index]);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d9_set_target_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            dev->depth_stencil = p->surface
                ? lookupShared<MockD3D9Surface>(handles, p->surface, UMESHU_DXMT_KIND_D3D9_SURFACE)
                : nullptr;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || !dev->depth_stencil) return UMESHU_D3DERR_NOTFOUND;
            p->out_handle = insertShared(handles, UMESHU_DXMT_KIND_D3D9_SURFACE, dev->depth_stencil);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_DECL: {
            auto* p = static_cast<umeshu_d3d9_create_vertex_decl_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE) ||
                !p->elements_ptr || p->num_elements == 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            const umeshu_d3d9_vertex_element_t* elems = nullptr;
            if (!umeshu::guest::decodeGuestArrayConst(ctx, p->elements_ptr, p->num_elements, &elems) ||
                !umeshu::guest::validateD3D9VertexElements(elems, p->num_elements)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto decl = std::make_shared<MockD3D9VertexDecl>();
            decl->elements.assign(elems, elems + p->num_elements);
            for (const auto& e : decl->elements) {
                if (e.stream == 0xFFu) break;
                if (e.usage == UMESHU_D3DDECLUSAGE_POSITIONT) {
                    decl->has_position_t = true;
                    decl->pos_offset = e.offset;
                } else if (e.usage == UMESHU_D3DDECLUSAGE_POSITION) {
                    decl->has_position_t = false;
                    decl->pos_offset = e.offset;
                } else if (e.usage == UMESHU_D3DDECLUSAGE_COLOR && e.usage_index == 0) {
                    decl->has_color = true;
                    decl->color_offset = e.offset;
                    decl->color_type = e.type;
                }
            }
            p->out_decl = insertShared(handles, UMESHU_DXMT_KIND_D3D9_VERTEX_DECL, std::move(decl));
            return p->out_decl ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VERTEX_DECL: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            auto& state = dev->writeState();
            state.vdecl = p->object
                ? lookupShared<MockD3D9VertexDecl>(handles, p->object, UMESHU_DXMT_KIND_D3D9_VERTEX_DECL)
                : nullptr;
            state.fvf = 0;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_FVF: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            p->out_value = dev->state.fvf;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_FVF: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            if (p->in_value) {
                auto& state = dev->writeState();
                state.fvf = p->in_value;
                state.vdecl.reset();
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VS:
        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_PS: {
            auto* p = static_cast<umeshu_d3d9_create_shader_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE) ||
                !p->bytecode_ptr || p->bytecode_dwords == 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            const uint32_t* src = nullptr;
            if (!umeshu::guest::decodeGuestArrayConst(ctx, p->bytecode_ptr, p->bytecode_dwords, &src) ||
                !umeshu::guest::validateD3D9ShaderBytecode(src, p->bytecode_dwords)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto sh = std::make_shared<MockD3D9Shader>();
            sh->tokens.assign(src, src + p->bytecode_dwords);
            const uint32_t kind = (opcode == UMESHU_DXMT_OP_D3D9_DEV_CREATE_VS)
                ? UMESHU_DXMT_KIND_D3D9_VERTEX_SHADER
                : UMESHU_DXMT_KIND_D3D9_PIXEL_SHADER;
            p->out_shader = insertShared(handles, kind, std::move(sh));
            return p->out_shader ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            dev->state.vs = p->object
                ? lookupShared<MockD3D9Shader>(handles, p->object, UMESHU_DXMT_KIND_D3D9_VERTEX_SHADER)
                : nullptr;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            dev->state.ps = p->object
                ? lookupShared<MockD3D9Shader>(handles, p->object, UMESHU_DXMT_KIND_D3D9_PIXEL_SHADER)
                : nullptr;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_F:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_F: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            if (p->count == 0) return UMESHU_D3D_OK;
            uint64_t bytes = 0;
            const void* data_host = nullptr;
            if (!umeshu::guest::checkedMulU64(p->count, 16u, &bytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->data_ptr, bytes, &data_host)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            const uint32_t max_reg = (opcode == UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_F) ? 256u : 224u;
            float* dst = (opcode == UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_F) ? dev->vs_const_f : dev->ps_const_f;
            if (p->start_register < max_reg) {
                const uint32_t n = std::min(p->count, max_reg - p->start_register);
                std::memcpy(dst + p->start_register * 4u, data_host, static_cast<size_t>(n) * 16u);
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_I:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_I: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            if (p->count == 0) return UMESHU_D3D_OK;
            uint64_t bytes = 0;
            const void* data_host = nullptr;
            if (!umeshu::guest::checkedMulU64(p->count, 16u, &bytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->data_ptr, bytes, &data_host)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            int32_t* dst = (opcode == UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_I) ? dev->vs_const_i : dev->ps_const_i;
            if (p->start_register < 16u) {
                const uint32_t n = std::min(p->count, 16u - p->start_register);
                std::memcpy(dst + p->start_register * 4u, data_host, static_cast<size_t>(n) * 16u);
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_B:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_B: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            if (p->count == 0) return UMESHU_D3D_OK;
            uint64_t bytes = 0;
            const void* data_host = nullptr;
            if (!umeshu::guest::checkedMulU64(p->count, 4u, &bytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->data_ptr, bytes, &data_host)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            uint32_t* dst = (opcode == UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_B) ? dev->vs_const_b : dev->ps_const_b;
            if (p->start_register < 16u) {
                const uint32_t n = std::min(p->count, 16u - p->start_register);
                std::memcpy(dst + p->start_register, data_host, static_cast<size_t>(n) * 4u);
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE: {
            auto* p = static_cast<umeshu_d3d9_set_stream_source_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || p->stream_number >= 16u) return UMESHU_D3DERR_INVALIDCALL;
            dev->state.streams[p->stream_number] = p->vb
                ? lookupShared<MockD3D9Buffer>(handles, p->vb, UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER)
                : nullptr;
            dev->state.stream_offset[p->stream_number] = p->offset_in_bytes;
            dev->state.stream_stride[p->stream_number] = p->stride;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_STREAM_SOURCE_FREQ:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE_FREQ: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || p->index >= 16u) return UMESHU_D3DERR_INVALIDCALL;
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_STREAM_SOURCE_FREQ)
                p->value = dev->state.stream_freq[p->index] ? dev->state.stream_freq[p->index] : 1;
            else
                dev->writeState().stream_freq[p->index] = p->value;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_INDICES: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            dev->state.ib = p->object
                ? lookupShared<MockD3D9Buffer>(handles, p->object, UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER)
                : nullptr;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE: {
            auto* p = static_cast<umeshu_d3d9_draw_primitive_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            auto vb = dev->state.streams[0];
            if (vb && !vb->data.empty()) {
                drawTrianglesFromStream(
                    *dev, p->primitive_type, p->primitive_count,
                    vb->data.data(), vb->data.size(),
                    dev->state.stream_stride[0], dev->state.stream_offset[0], p->start_vertex,
                    nullptr, 0, 0, 0, 0);
            }
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM: {
            auto* p = static_cast<umeshu_d3d9_draw_indexed_prim_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev) return UMESHU_D3DERR_INVALIDCALL;
            auto vb = dev->state.streams[0];
            auto ib = dev->state.ib;
            if (vb && ib && !vb->data.empty() && !ib->data.empty()) {
                drawTrianglesFromStream(
                    *dev, p->primitive_type, p->primitive_count,
                    vb->data.data(), vb->data.size(),
                    dev->state.stream_stride[0], dev->state.stream_offset[0], 0,
                    ib->data.data(), ib->data.size(), ib->desc.format, p->start_index, p->base_vertex_index);
            }
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE_UP: {
            auto* p = static_cast<umeshu_d3d9_draw_up_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || !p->vertex_data_ptr || p->vertex_stride == 0) return UMESHU_D3DERR_INVALIDCALL;
            uint64_t vcount = 0;
            uint64_t vbytes = 0;
            const void* vhost = nullptr;
            if (!umeshu::guest::computeD3D9PrimitiveElementCount(p->primitive_type, p->primitive_count, &vcount) ||
                !umeshu::guest::checkedMulU64(vcount, p->vertex_stride, &vbytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->vertex_data_ptr, vbytes, &vhost)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            drawTrianglesFromStream(
                *dev, p->primitive_type, p->primitive_count,
                static_cast<const uint8_t*>(vhost), static_cast<size_t>(vbytes),
                p->vertex_stride, 0, 0,
                nullptr, 0, 0, 0, 0);
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM_UP: {
            auto* p = static_cast<umeshu_d3d9_draw_up_params_t*>(raw_params);
            auto dev = lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!dev || !p->vertex_data_ptr || !p->index_data_ptr ||
                p->vertex_stride == 0 || p->num_vertices == 0) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            if (p->index_format != UMESHU_D3DFMT_INDEX16 && p->index_format != UMESHU_D3DFMT_INDEX32) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            const uint64_t ielem = (p->index_format == UMESHU_D3DFMT_INDEX32) ? 4u : 2u;
            uint64_t icount = 0, ibytes = 0, total_verts = 0, vbytes = 0;
            const void* ihost = nullptr;
            const void* vhost = nullptr;
            if (!umeshu::guest::computeD3D9PrimitiveElementCount(p->primitive_type, p->primitive_count, &icount) ||
                !umeshu::guest::checkedMulU64(icount, ielem, &ibytes) ||
                !umeshu::guest::checkedAddU64(p->min_vertex_index, p->num_vertices, &total_verts) ||
                !umeshu::guest::checkedMulU64(total_verts, p->vertex_stride, &vbytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->index_data_ptr, ibytes, &ihost) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->vertex_data_ptr, vbytes, &vhost)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            drawTrianglesFromStream(
                *dev, p->primitive_type, p->primitive_count,
                static_cast<const uint8_t*>(vhost), static_cast<size_t>(vbytes), p->vertex_stride, 0, 0,
                static_cast<const uint8_t*>(ihost), static_cast<size_t>(ibytes), p->index_format, 0, 0);
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_QUERY: {
            auto* p = static_cast<umeshu_d3d9_create_query_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Device>(handles, p->device, UMESHU_DXMT_KIND_D3D9_DEVICE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto q = std::make_shared<MockD3D9Query>();
            q->type = p->query_type;
            p->out_query = insertShared(handles, UMESHU_DXMT_KIND_D3D9_QUERY, std::move(q));
            return p->out_query ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        /* ---------- IDirect3DSwapChain9 ---------- */

        case UMESHU_DXMT_OP_D3D9_SC_PRESENT: {
            auto* p = static_cast<umeshu_d3d9_present_call_params_t*>(raw_params);
            auto sc = lookupShared<MockD3D9SwapChain>(handles, p->object, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN);
            if (!sc) return UMESHU_D3DERR_INVALIDCALL;
            if (p->dirty.present && !validPresentRect(p->dirty.bounds)) return E_INVALIDARG;
            sc->last_dirty = p->dirty;
            sc->front = sc->backbuffer->pixels;
            sc->present_count++;
            counters.present.fetch_add(1, std::memory_order_relaxed);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_SC_GET_BACK_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_get_back_buffer_params_t*>(raw_params);
            auto sc = lookupShared<MockD3D9SwapChain>(handles, p->object, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN);
            if (!sc || p->back_buffer_index != 0) return UMESHU_D3DERR_INVALIDCALL;
            p->out_surface = insertShared(handles, UMESHU_DXMT_KIND_D3D9_SURFACE, sc->backbuffer);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_SC_GET_PRESENT_PARAMS: {
            auto* p = static_cast<umeshu_d3d9_sc_present_params_t*>(raw_params);
            auto sc = lookupShared<MockD3D9SwapChain>(handles, p->swapchain, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN);
            if (!sc) return UMESHU_D3DERR_INVALIDCALL;
            p->out_present_params = sc->pp;
            return UMESHU_D3D_OK;
        }

        /* ---------- IDirect3DSurface9 ---------- */

        case UMESHU_DXMT_OP_D3D9_SURF_GET_DESC: {
            auto* p = static_cast<umeshu_d3d9_surf_desc_params_t*>(raw_params);
            auto surf = lookupShared<MockD3D9Surface>(handles, p->object, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!surf) return UMESHU_D3DERR_INVALIDCALL;
            p->out_desc = surf->desc;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_SURF_GET_DC:
        case UMESHU_DXMT_OP_D3D9_SURF_RELEASE_DC: {
            auto* p = static_cast<umeshu_d3d9_surf_dc_params_t*>(raw_params);
            const bool acquire = opcode == UMESHU_DXMT_OP_D3D9_SURF_GET_DC;
            auto surf = lookupShared<MockD3D9Surface>(handles, p->object, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!surf || (surf->desc.format != UMESHU_D3DFMT_A8R8G8B8 &&
                          surf->desc.format != UMESHU_D3DFMT_X8R8G8B8) || surf->desc.multi_sample_type)
                return UMESHU_D3DERR_INVALIDCALL;
            auto& tbl = mockLocks();
            std::lock_guard<std::mutex> lock(tbl.mutex);
            if (tbl.locks.count(mockLockKey(p->object, 0)) ||
                (acquire ? surf->dc != 0 : !surf->dc || surf->dc != p->dc))
                return UMESHU_D3DERR_INVALIDCALL;
            if (p->dib.bits) {
                uint8_t* dib_host = nullptr;
                if (!resolveDibBits(ctx, p->dib, surf->desc.width, surf->desc.height, acquire, &dib_host)) {
                    return UMESHU_D3DERR_INVALIDCALL;
                }
                copyDibHost(dib_host, p->dib.width, surf->pixels.data(), surf->row_pitch, acquire,
                            {0, 0, p->dib.width, p->dib.height});
            }
            if (acquire) surf->dc = p->dc = umeshu_dxmt_handle_slot(p->object);
            else surf->dc = 0;
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D9_SURF_LOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_lock_rect_params_t*>(raw_params);
            auto obj = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!obj || !obj->ptr) return UMESHU_D3DERR_INVALIDCALL;
            auto surf = *static_cast<std::shared_ptr<MockD3D9Surface>*>(obj->ptr);
            if (!surf) return UMESHU_D3DERR_INVALIDCALL;
            return lockMockSurfaceRect(p->object, 0, *surf, std::move(obj), p, ctx, counters);
        }

        case UMESHU_DXMT_OP_D3D9_SURF_UNLOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_unlock_rect_params_t*>(raw_params);
            if (!lookupShared<MockD3D9Surface>(handles, p->object, UMESHU_DXMT_KIND_D3D9_SURFACE)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            return unlockMockKey(p->object, 0, ctx);
        }

        /* ---------- IDirect3DTexture9 ---------- */

        case UMESHU_DXMT_OP_D3D9_TEX_SET_AUTOGEN_FILTER: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D9Texture>(handles, p->device, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!tex) return UMESHU_D3DERR_INVALIDCALL;
            if (p->in_value != UMESHU_D3DTEXF_POINT && p->in_value != UMESHU_D3DTEXF_LINEAR)
                return UMESHU_D3DERR_INVALIDCALL;
            tex->filter = p->in_value;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_GENERATE_MIPS: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D9Texture>(handles, p->device, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!tex) return UMESHU_D3DERR_INVALIDCALL;
            if (!(tex->usage & UMESHU_D3DUSAGE_AUTOGENMIPMAP)) return UMESHU_D3D_OK;
            if (isPlanar420(tex->format) || isBlockCompressedFormat(tex->format)) return UMESHU_D3DERR_INVALIDCALL;
            const uint32_t bpp = d3d9BytesPerPixel(tex->format);
            for (size_t i = 1; i < tex->levels.size(); ++i) {
                const auto& src = *tex->levels[i - 1];
                auto& dst = *tex->levels[i];
                for (uint32_t y = 0; y < dst.desc.height; ++y) {
                    for (uint32_t x = 0; x < dst.desc.width; ++x) {
                        const auto* pixel = src.pixels.data() + 2 * (y * src.row_pitch + x * bpp);
                        auto* out = dst.pixels.data() + y * dst.row_pitch + x * bpp;
                        const auto dx = src.desc.width > 1 ? bpp : 0;
                        const auto dy = src.desc.height > 1 ? src.row_pitch : 0;
                        for (uint32_t c = 0; c < bpp; ++c)
                            out[c] = tex->filter == UMESHU_D3DTEXF_POINT ? pixel[c] :
                                (pixel[c] + pixel[c + dx] + pixel[c + dy] + pixel[c + dx + dy] + 2) / 4;
                    }
                }
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_COUNT: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D9Texture>(handles, p->device, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!tex) return UMESHU_D3DERR_INVALIDCALL;
            p->out_value = tex->exposedLevels();
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_DESC: {
            auto* p = static_cast<umeshu_d3d9_surf_desc_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D9Texture>(handles, p->object, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!tex || p->level >= tex->exposedLevels()) return UMESHU_D3DERR_INVALIDCALL;
            p->out_desc = tex->levels[p->level]->desc;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_GET_SURFACE_LEVEL: {
            auto* p = static_cast<umeshu_d3d9_tex_surface_level_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D9Texture>(handles, p->texture, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!tex || p->level >= tex->exposedLevels()) return UMESHU_D3DERR_INVALIDCALL;
            p->out_surface = insertShared(handles, UMESHU_DXMT_KIND_D3D9_SURFACE, tex->levels[p->level]);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_LOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_lock_rect_params_t*>(raw_params);
            auto obj = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!obj || !obj->ptr) return UMESHU_D3DERR_INVALIDCALL;
            auto tex = *static_cast<std::shared_ptr<MockD3D9Texture>*>(obj->ptr);
            if (!tex || p->level >= tex->exposedLevels()) return UMESHU_D3DERR_INVALIDCALL;
            const int32_t hr = lockMockSurfaceRect(p->object, p->level, *tex->levels[p->level], std::move(obj), p, ctx, counters);
            if (hr == UMESHU_D3D_OK && p->level == 0 &&
                (p->flags & (UMESHU_D3DLOCK_READONLY | UMESHU_D3DLOCK_NO_DIRTY_UPDATE)) == 0) {
                if (p->has_rect) {
                    if (!tex->full_dirty) tex->dirty_rects.push_back(p->rect);
                } else {
                    tex->full_dirty = true;
                    tex->dirty_rects.clear();
                }
            }
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_UNLOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_unlock_rect_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D9Texture>(handles, p->object, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!tex || p->level >= tex->exposedLevels()) return UMESHU_D3DERR_INVALIDCALL;
            return unlockMockKey(p->object, p->level, ctx);
        }

        case UMESHU_DXMT_OP_D3D9_TEX_ADD_DIRTY_RECT: {
            auto* p = static_cast<umeshu_d3d9_tex_add_dirty_rect_params_t*>(raw_params);
            auto tex = lookupShared<MockD3D9Texture>(handles, p->texture, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!tex) return UMESHU_D3DERR_INVALIDCALL;
            if (p->has_rect) {
                if (p->rect.left > p->rect.right || p->rect.top > p->rect.bottom) {
                    return UMESHU_D3DERR_INVALIDCALL;
                }
                if (!tex->full_dirty) tex->dirty_rects.push_back(p->rect);
            } else {
                tex->full_dirty = true;
                tex->dirty_rects.clear();
            }
            return UMESHU_D3D_OK;
        }

        /* ---------- IDirect3DVertexBuffer9 & IDirect3DIndexBuffer9 ---------- */

        case UMESHU_DXMT_OP_D3D9_BUF_LOCK: {
            auto* p = static_cast<umeshu_d3d9_buf_lock_params_t*>(raw_params);
            auto obj = handles.lookup(p->buffer, UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER);
            if (!obj) obj = handles.lookup(p->buffer, UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER);
            if (!obj || !obj->ptr) return UMESHU_D3DERR_INVALIDCALL;
            auto buf = *static_cast<std::shared_ptr<MockD3D9Buffer>*>(obj->ptr);
            if (!buf) return UMESHU_D3DERR_INVALIDCALL;

            const uint32_t total = static_cast<uint32_t>(buf->data.size());
            if (p->offset_to_lock > total) return UMESHU_D3DERR_INVALIDCALL;
            uint64_t req = p->size_to_lock ? p->size_to_lock : static_cast<uint64_t>(total - p->offset_to_lock);
            if (req > total - p->offset_to_lock) req = total - p->offset_to_lock;

            uint8_t* host_ptr = buf->data.data() + p->offset_to_lock;
            ActiveD3D9Lock active{};
            const HRESULT hr = prepareD3D9BufLock(*p, host_ptr, req, std::move(obj), ctx, active, counters);
            if (FAILED(hr)) return hr;
            {
                auto& tbl = mockLocks();
                std::lock_guard<std::mutex> lock(tbl.mutex);
                tbl.locks[mockLockKey(p->buffer, 0)] = std::move(active);
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_BUF_UNLOCK: {
            auto* p = static_cast<umeshu_d3d9_unlock_rect_params_t*>(raw_params);
            auto buf = lookupShared<MockD3D9Buffer>(handles, p->object, UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER);
            if (!buf) buf = lookupShared<MockD3D9Buffer>(handles, p->object, UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER);
            if (!buf) return UMESHU_D3DERR_INVALIDCALL;
            return unlockMockKey(p->object, 0, ctx);
        }

        case UMESHU_DXMT_OP_D3D9_BUF_GET_DESC: {
            auto* p = static_cast<umeshu_d3d9_buf_desc_params_t*>(raw_params);
            auto buf = lookupShared<MockD3D9Buffer>(handles, p->buffer, UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER);
            if (!buf) buf = lookupShared<MockD3D9Buffer>(handles, p->buffer, UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER);
            if (!buf) return UMESHU_D3DERR_INVALIDCALL;
            p->out_desc = buf->desc;
            return UMESHU_D3D_OK;
        }

        /* ---------- IDirect3DStateBlock9 ---------- */

        case UMESHU_DXMT_OP_D3D9_SB_CAPTURE: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto sb = lookupShared<MockD3D9StateBlock>(handles, p->device, UMESHU_DXMT_KIND_D3D9_STATE_BLOCK);
            if (!sb) return UMESHU_D3DERR_INVALIDCALL;
            if (auto dev = sb->device.lock()) {
                sb->transfer(dev->state, true);
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_SB_APPLY: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto sb = lookupShared<MockD3D9StateBlock>(handles, p->device, UMESHU_DXMT_KIND_D3D9_STATE_BLOCK);
            if (!sb) return UMESHU_D3DERR_INVALIDCALL;
            if (auto dev = sb->device.lock()) {
                sb->transfer(dev->state, false);
            }
            return UMESHU_D3D_OK;
        }

        /* ---------- IDirect3DQuery9 ---------- */

        case UMESHU_DXMT_OP_D3D9_QUERY_GET_TYPE: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto q = lookupShared<MockD3D9Query>(handles, p->device, UMESHU_DXMT_KIND_D3D9_QUERY);
            if (!q) return UMESHU_D3DERR_INVALIDCALL;
            p->out_value = q->type;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA_SIZE: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto q = lookupShared<MockD3D9Query>(handles, p->device, UMESHU_DXMT_KIND_D3D9_QUERY);
            if (!q) return UMESHU_D3DERR_INVALIDCALL;
            switch (q->type) {
                case UMESHU_D3DQUERYTYPE_TIMESTAMP:
                case UMESHU_D3DQUERYTYPE_TIMESTAMPFREQ:
                    p->out_value = sizeof(uint64_t);
                    break;
                default:
                    p->out_value = sizeof(uint32_t);
                    break;
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_QUERY_ISSUE: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto q = lookupShared<MockD3D9Query>(handles, p->device, UMESHU_DXMT_KIND_D3D9_QUERY);
            if (!q) return UMESHU_D3DERR_INVALIDCALL;
            if (p->in_value & UMESHU_D3DISSUE_END) {
                q->issued_end = true;
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA: {
            auto* p = static_cast<umeshu_d3d9_query_get_data_params_t*>(raw_params);
            auto q = lookupShared<MockD3D9Query>(handles, p->query, UMESHU_DXMT_KIND_D3D9_QUERY);
            if (!q) return UMESHU_D3DERR_INVALIDCALL;
            if (p->data_size > 0) {
                void* dst = nullptr;
                if (!p->data_ptr ||
                    !umeshu::guest::decodeGuestSpan(ctx, p->data_ptr, p->data_size, true, &dst)) {
                    return UMESHU_D3DERR_INVALIDCALL;
                }
                std::memset(dst, 0, p->data_size);
                if (q->type == UMESHU_D3DQUERYTYPE_EVENT && p->data_size >= sizeof(BOOL)) {
                    BOOL done = TRUE;
                    std::memcpy(dst, &done, sizeof(done));
                } else if (q->type == UMESHU_D3DQUERYTYPE_TIMESTAMPFREQ && p->data_size >= sizeof(uint64_t)) {
                    uint64_t freq = 1000000000ULL;
                    std::memcpy(dst, &freq, sizeof(freq));
                } else if (q->type == UMESHU_D3DQUERYTYPE_TIMESTAMP && p->data_size >= sizeof(uint64_t)) {
                    uint64_t ts = 1000ULL;
                    std::memcpy(dst, &ts, sizeof(ts));
                } else if (q->type == UMESHU_D3DQUERYTYPE_OCCLUSION && p->data_size >= sizeof(DWORD)) {
                    DWORD occ = q->pixels_drawn ? q->pixels_drawn : 1u;
                    std::memcpy(dst, &occ, sizeof(occ));
                }
            }
            return S_OK;
        }

        default:
            return E_NOTIMPL;
    }
}

} // namespace umeshu::dxmt_native
