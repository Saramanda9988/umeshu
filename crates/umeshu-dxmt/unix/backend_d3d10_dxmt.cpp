#include "backend_iface.hpp"
#include "umeshu_dxmt_d3d10_abi.h"
#include "umeshu_dxmt_d3d10_defs.h"

#include <dlfcn.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace umeshu::dxmt_native {

namespace {

using PfnD3D10CoreCreateDevice = HRESULT (*)(void*, void*, UINT, UINT, void**);

// Native signature from DXMT src/d3d11/d3d11.cpp.
struct IDXGIFactory;
struct IDXGIAdapter;
using D3D_FEATURE_LEVEL = UINT;
using ID3D11Device = UmeshuID3D11Device;
using PfnD3D11CoreCreateDevice = HRESULT (*)(
    IDXGIFactory*, IDXGIAdapter*, UINT, const D3D_FEATURE_LEVEL*, UINT, ID3D11Device**);

struct D3D10LibState {
    PfnD3D11CoreCreateDevice core11 = nullptr;
    std::once_flag once;
    void* so_handle = nullptr;
    void* d3d11_so = nullptr;
    PfnD3D10CoreCreateDevice create_device = nullptr;

    PfnD3D10CoreCreateDevice getCreateDevice() {
        std::call_once(once, [this]() {
            static const char* kCandidates[] = {
                "d3d10core.dylib", "libdxmt_d3d10core.dylib",
            };
            so_handle = openDxmtNativeLibrary("UMESHU_DXMT_NATIVE_D3D10CORE_DYLIB", kCandidates, 2);
            if (so_handle) {
                create_device = reinterpret_cast<PfnD3D10CoreCreateDevice>(
                    dlsym(so_handle, "D3D10CoreCreateDevice"));
                if (create_device) {
                    registerUmeshuWsiCallbacks(so_handle);
                } else {
                    dlclose(so_handle);
                    so_handle = nullptr;
                }
            }
            if (!create_device) {
                static const char* libs[] = {"d3d11.dylib", "libdxmt_d3d11.dylib"};
                void* lib = openDxmtNativeLibrary("UMESHU_DXMT_NATIVE_D3D11_DYLIB", libs, 2);
                if (lib) {
                    core11 = reinterpret_cast<PfnD3D11CoreCreateDevice>(dlsym(lib, "D3D11CoreCreateDevice"));
                    if (core11) {
                        d3d11_so = lib;
                    } else {
                        dlclose(lib);
                    }
                }
            }
        });
        return create_device;
    }
};

D3D10LibState& d3d10Lib() {
    static D3D10LibState state;
    return state;
}

void releaseCom10(void* ptr) {
    if (!ptr) return;
    auto* unk = static_cast<UmeshuIUnknown*>(ptr);
    unk->lpVtbl->Release(unk);
}

uint32_t formatBytesPerPixel10(uint32_t fmt) {
    switch (fmt) {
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

bool isReadMap10(uint32_t map_type) {
    return map_type == UMESHU_D3D10_MAP_READ || map_type == UMESHU_D3D10_MAP_READ_WRITE;
}

bool isWriteMap10(uint32_t map_type) {
    return map_type == UMESHU_D3D10_MAP_WRITE ||
           map_type == UMESHU_D3D10_MAP_READ_WRITE ||
           map_type == UMESHU_D3D10_MAP_WRITE_DISCARD ||
           map_type == UMESHU_D3D10_MAP_WRITE_NO_OVERWRITE;
}

struct ActiveDxmtMap10 {
    void*    mapped_va = nullptr;
    uint64_t bounce_ptr = 0;
    uint64_t byte_size = 0;
    uint32_t map_type = 0;
    bool     used_bounce = false;
};

struct D3D10MapTracker {
    std::mutex mutex;
    std::unordered_map<uint64_t, ActiveDxmtMap10> active;
};

D3D10MapTracker& d3d10MapTracker() {
    static D3D10MapTracker tracker;
    return tracker;
}

uint64_t mapKey10(umeshu_dxmt_handle_t res, uint32_t sub) {
    return res ^ (static_cast<uint64_t>(sub) * 0x9E3779B97F4A7C15ULL);
}

} // namespace

int32_t dispatchD3D10Dxmt(uint32_t opcode, void* raw_params, HandleTable& handles, BackendCounters& counters) {
    switch (opcode) {
        case UMESHU_DXMT_OP_D3D10_CREATE_DEVICE: {
            auto* p = static_cast<umeshu_d3d10_create_device_params_t*>(raw_params);
            auto f = handles.lookup(p->factory, UMESHU_DXMT_KIND_DXGI_FACTORY);
            auto a = handles.lookup(p->adapter, UMESHU_DXMT_KIND_DXGI_ADAPTER);
            if (!f || !a) return E_INVALIDARG;

            PfnD3D10CoreCreateDevice fn = d3d10Lib().getCreateDevice();
            if (!fn && !d3d10Lib().core11) return E_NOTIMPL;

            const UINT req_fl = p->feature_level ? p->feature_level : UMESHU_D3D10_FEATURE_LEVEL_10_0;
            void* dev = nullptr;
            HRESULT hr;
            if (fn) {
                hr = fn(f->ptr, a->ptr, p->flags, req_fl, &dev);
            } else {
                ID3D11Device* device11 = nullptr;
                hr = d3d10Lib().core11(static_cast<IDXGIFactory*>(f->ptr), static_cast<IDXGIAdapter*>(a->ptr),
                                       p->flags | 0x80000000u, &req_fl, 1, &device11);
                if (FAILED(hr) || !device11) return FAILED(hr) ? hr : E_FAIL;
                void* mt = nullptr;
                if (SUCCEEDED(device11->lpVtbl->QueryInterface(device11, &UMESHU_IID_ID3D10Multithread, &mt)) && mt) {
                    auto* lock = static_cast<UmeshuID3D11Multithread*>(mt);
                    lock->lpVtbl->SetMultithreadProtected(lock, !(p->flags & 1u));
                    releaseCom10(mt);
                }
                hr = device11->lpVtbl->QueryInterface(device11, &UMESHU_IID_ID3D10Device, &dev);
                releaseCom10(device11);
            }
            if (FAILED(hr) || !dev) return FAILED(hr) ? hr : E_FAIL;

            UINT actual_fl = req_fl;
            auto* unk = static_cast<UmeshuIUnknown*>(dev);
            void* dev1_raw = nullptr;
            if (SUCCEEDED(unk->lpVtbl->QueryInterface(unk, &UMESHU_IID_ID3D10Device1, &dev1_raw)) && dev1_raw) {
                auto* dev1 = static_cast<UmeshuID3D10Device1*>(dev1_raw);
                actual_fl = dev1->lpVtbl->GetFeatureLevel(dev1);
                unk->lpVtbl->Release(unk);
                dev = dev1_raw;
            }

            p->out_feature_level = actual_fl;
            p->out_device = handles.insert(UMESHU_DXMT_KIND_D3D10_DEVICE, dev, releaseCom10);
            if (!p->out_device) {
                releaseCom10(dev);
                return E_OUTOFMEMORY;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_SWAPCHAIN_GET_BUFFER: {
            auto* p = static_cast<umeshu_dxgi_swapchain_get_buffer_params_t*>(raw_params);
            auto s = handles.lookup(p->swapchain, UMESHU_DXMT_KIND_DXGI_SWAPCHAIN);
            if (!s) return E_INVALIDARG;
            auto* sc = static_cast<UmeshuIDXGISwapChain*>(s->ptr);
            void* tex = nullptr;
            HRESULT hr = sc->lpVtbl->GetBuffer(sc, p->buffer_index, &UMESHU_IID_ID3D10Texture2D, &tex);
            if (FAILED(hr) || !tex) return hr;
            p->out_texture2d = handles.insert(UMESHU_DXMT_KIND_D3D10_TEXTURE2D, tex, releaseCom10);
            if (!p->out_texture2d) {
                releaseCom10(tex);
                return E_OUTOFMEMORY;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_GET_FEATURE_LEVEL: {
            auto* p = static_cast<umeshu_d3d10_device_query_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* unk = static_cast<UmeshuIUnknown*>(d->ptr);
            void* dev1_raw = nullptr;
            if (SUCCEEDED(unk->lpVtbl->QueryInterface(unk, &UMESHU_IID_ID3D10Device1, &dev1_raw)) && dev1_raw) {
                auto* dev1 = static_cast<UmeshuID3D10Device1*>(dev1_raw);
                p->output_value = dev1->lpVtbl->GetFeatureLevel(dev1);
                dev1->lpVtbl->Release(dev1);
            } else {
                p->output_value = UMESHU_D3D10_FEATURE_LEVEL_10_0;
            }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CHECK_FORMAT_SUPPORT: {
            auto* p = static_cast<umeshu_d3d10_device_query_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UINT support = 0;
            HRESULT hr = dev->lpVtbl->CheckFormatSupport(dev, p->input_value, &support);
            p->output_value = support;
            return hr;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_BUFFER: {
            auto* p = static_cast<umeshu_d3d10_create_buffer_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_BUFFER_DESC bd{
                p->desc.byte_width, p->desc.usage, p->desc.bind_flags,
                p->desc.cpu_access_flags, p->desc.misc_flags
            };
            UMESHU_D3D10_SUBRESOURCE_DATA init{};
            const UMESHU_D3D10_SUBRESOURCE_DATA* init_ptr = nullptr;
            if (p->has_initial_data) {
                init.pSysMem = reinterpret_cast<const void*>(static_cast<uintptr_t>(p->initial_data.sys_mem_ptr));
                init.SysMemPitch = p->initial_data.sys_mem_pitch;
                init.SysMemSlicePitch = p->initial_data.sys_mem_slice_pitch;
                init_ptr = &init;
            }
            UmeshuID3D10Buffer* buf = nullptr;
            HRESULT hr = dev->lpVtbl->CreateBuffer(dev, &bd, init_ptr, &buf);
            if (FAILED(hr) || !buf) return hr;
            p->out_buffer = handles.insert(UMESHU_DXMT_KIND_D3D10_BUFFER, buf, releaseCom10);
            if (!p->out_buffer) { releaseCom10(buf); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_TEXTURE2D: {
            auto* p = static_cast<umeshu_d3d10_create_texture2d_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_TEXTURE2D_DESC td{
                p->desc.width, p->desc.height, p->desc.mip_levels, p->desc.array_size,
                p->desc.format, {p->desc.sample_desc.count, p->desc.sample_desc.quality},
                p->desc.usage, p->desc.bind_flags, p->desc.cpu_access_flags, p->desc.misc_flags
            };
            std::vector<UMESHU_D3D10_SUBRESOURCE_DATA> init_vec;
            if (p->initial_data_count > 0 && p->initial_data_ptr != 0) {
                const auto* in = reinterpret_cast<const umeshu_d3d11_subresource_data_t*>(
                    static_cast<uintptr_t>(p->initial_data_ptr));
                init_vec.resize(p->initial_data_count);
                for (uint32_t i = 0; i < p->initial_data_count; i++) {
                    init_vec[i].pSysMem = reinterpret_cast<const void*>(static_cast<uintptr_t>(in[i].sys_mem_ptr));
                    init_vec[i].SysMemPitch = in[i].sys_mem_pitch;
                    init_vec[i].SysMemSlicePitch = in[i].sys_mem_slice_pitch;
                }
            }
            UmeshuID3D10Texture2D* tex = nullptr;
            HRESULT hr = dev->lpVtbl->CreateTexture2D(
                dev, &td, init_vec.empty() ? nullptr : init_vec.data(), &tex);
            if (FAILED(hr) || !tex) return hr;
            p->out_texture = handles.insert(UMESHU_DXMT_KIND_D3D10_TEXTURE2D, tex, releaseCom10);
            if (!p->out_texture) { releaseCom10(tex); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_RTV: {
            auto* p = static_cast<umeshu_d3d10_create_rtv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto r = handles.lookup(p->resource);
            if (!d || !r) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_RENDER_TARGET_VIEW_DESC desc{
                p->desc.format, p->desc.view_dimension, p->desc.param0, p->desc.param1, p->desc.param2
            };
            UmeshuID3D10RenderTargetView* rtv = nullptr;
            HRESULT hr = dev->lpVtbl->CreateRenderTargetView(
                dev, static_cast<UmeshuID3D10Resource*>(r->ptr), p->has_desc ? &desc : nullptr, &rtv);
            if (FAILED(hr) || !rtv) return hr;
            p->out_rtv = handles.insert(UMESHU_DXMT_KIND_D3D10_RTV, rtv, releaseCom10);
            if (!p->out_rtv) { releaseCom10(rtv); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_DSV: {
            auto* p = static_cast<umeshu_d3d10_create_dsv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto r = handles.lookup(p->resource);
            if (!d || !r) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_DEPTH_STENCIL_VIEW_DESC desc{
                p->desc.format, p->desc.view_dimension, p->desc.param0, p->desc.param1, p->desc.param2
            };
            UmeshuID3D10DepthStencilView* dsv = nullptr;
            HRESULT hr = dev->lpVtbl->CreateDepthStencilView(
                dev, static_cast<UmeshuID3D10Resource*>(r->ptr), p->has_desc ? &desc : nullptr, &dsv);
            if (FAILED(hr) || !dsv) return hr;
            p->out_dsv = handles.insert(UMESHU_DXMT_KIND_D3D10_DSV, dsv, releaseCom10);
            if (!p->out_dsv) { releaseCom10(dsv); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_SRV: {
            auto* p = static_cast<umeshu_d3d10_create_srv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto r = handles.lookup(p->resource);
            if (!d || !r) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC desc{
                p->desc.format, p->desc.view_dimension, p->desc.param0, p->desc.param1, p->desc.param2, p->desc.param3
            };
            UmeshuID3D10ShaderResourceView* srv = nullptr;
            HRESULT hr = dev->lpVtbl->CreateShaderResourceView(
                dev, static_cast<UmeshuID3D10Resource*>(r->ptr), p->has_desc ? &desc : nullptr, &srv);
            if (FAILED(hr) || !srv) return hr;
            p->out_srv = handles.insert(UMESHU_DXMT_KIND_D3D10_SRV, srv, releaseCom10);
            if (!p->out_srv) { releaseCom10(srv); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_SRV1: {
            auto* p = static_cast<umeshu_d3d10_create_srv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto r = handles.lookup(p->resource);
            if (!d || !r) return E_INVALIDARG;
            auto* unk = static_cast<UmeshuIUnknown*>(d->ptr);
            void* dev1_raw = nullptr;
            if (FAILED(unk->lpVtbl->QueryInterface(unk, &UMESHU_IID_ID3D10Device1, &dev1_raw)) || !dev1_raw) {
                return E_NOINTERFACE;
            }
            auto* dev1 = static_cast<UmeshuID3D10Device1*>(dev1_raw);
            UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC1 desc{
                p->desc.format, p->desc.view_dimension, p->desc.param0, p->desc.param1, p->desc.param2, p->desc.param3
            };
            UmeshuID3D10ShaderResourceView1* srv = nullptr;
            HRESULT hr = dev1->lpVtbl->CreateShaderResourceView1(
                dev1, static_cast<UmeshuID3D10Resource*>(r->ptr), p->has_desc ? &desc : nullptr, &srv);
            dev1->lpVtbl->Release(dev1);
            if (FAILED(hr) || !srv) return hr;
            p->out_srv = handles.insert(UMESHU_DXMT_KIND_D3D10_SRV, srv, releaseCom10);
            if (!p->out_srv) { releaseCom10(srv); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_VS: {
            auto* p = static_cast<umeshu_d3d10_create_shader_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d || !p->bytecode_ptr) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UmeshuID3D10VertexShader* vs = nullptr;
            HRESULT hr = dev->lpVtbl->CreateVertexShader(
                dev, reinterpret_cast<const void*>(static_cast<uintptr_t>(p->bytecode_ptr)),
                static_cast<SIZE_T>(p->bytecode_length), &vs);
            if (FAILED(hr) || !vs) return hr;
            p->out_shader = handles.insert(UMESHU_DXMT_KIND_D3D10_VERTEX_SHADER, vs, releaseCom10);
            if (!p->out_shader) { releaseCom10(vs); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_PS: {
            auto* p = static_cast<umeshu_d3d10_create_shader_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d || !p->bytecode_ptr) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UmeshuID3D10PixelShader* ps = nullptr;
            HRESULT hr = dev->lpVtbl->CreatePixelShader(
                dev, reinterpret_cast<const void*>(static_cast<uintptr_t>(p->bytecode_ptr)),
                static_cast<SIZE_T>(p->bytecode_length), &ps);
            if (FAILED(hr) || !ps) return hr;
            p->out_shader = handles.insert(UMESHU_DXMT_KIND_D3D10_PIXEL_SHADER, ps, releaseCom10);
            if (!p->out_shader) { releaseCom10(ps); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_GS: {
            auto* p = static_cast<umeshu_d3d10_create_shader_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d || !p->bytecode_ptr) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UmeshuID3D10GeometryShader* gs = nullptr;
            HRESULT hr = dev->lpVtbl->CreateGeometryShader(
                dev, reinterpret_cast<const void*>(static_cast<uintptr_t>(p->bytecode_ptr)),
                static_cast<SIZE_T>(p->bytecode_length), &gs);
            if (FAILED(hr) || !gs) return hr;
            p->out_shader = handles.insert(UMESHU_DXMT_KIND_D3D10_GEOM_SHADER, gs, releaseCom10);
            if (!p->out_shader) { releaseCom10(gs); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_INPUT_LAYOUT: {
            auto* p = static_cast<umeshu_d3d10_create_input_layout_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d || !p->elements_ptr || !p->bytecode_ptr || p->num_elements == 0) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            const auto* in = reinterpret_cast<const umeshu_d3d11_input_element_desc_t*>(
                static_cast<uintptr_t>(p->elements_ptr));
            std::vector<UMESHU_D3D10_INPUT_ELEMENT_DESC> elems(p->num_elements);
            for (uint32_t i = 0; i < p->num_elements; i++) {
                elems[i].SemanticName = in[i].semantic_name;
                elems[i].SemanticIndex = in[i].semantic_index;
                elems[i].Format = in[i].format;
                elems[i].InputSlot = in[i].input_slot;
                elems[i].AlignedByteOffset = in[i].aligned_byte_offset;
                elems[i].InputSlotClass = in[i].input_slot_class;
                elems[i].InstanceDataStepRate = in[i].instance_data_step_rate;
            }
            UmeshuID3D10InputLayout* layout = nullptr;
            HRESULT hr = dev->lpVtbl->CreateInputLayout(
                dev, elems.data(), p->num_elements,
                reinterpret_cast<const void*>(static_cast<uintptr_t>(p->bytecode_ptr)),
                static_cast<SIZE_T>(p->bytecode_length), &layout);
            if (FAILED(hr) || !layout) return hr;
            p->out_layout = handles.insert(UMESHU_DXMT_KIND_D3D10_INPUT_LAYOUT, layout, releaseCom10);
            if (!p->out_layout) { releaseCom10(layout); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_RASTER_STATE: {
            auto* p = static_cast<umeshu_d3d10_create_raster_state_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_RASTERIZER_DESC desc{
                p->desc.fill_mode, p->desc.cull_mode, static_cast<BOOL>(p->desc.front_counter_clockwise),
                p->desc.depth_bias, p->desc.depth_bias_clamp, p->desc.slope_scaled_depth_bias,
                static_cast<BOOL>(p->desc.depth_clip_enable), static_cast<BOOL>(p->desc.scissor_enable),
                static_cast<BOOL>(p->desc.multisample_enable), static_cast<BOOL>(p->desc.antialiased_line_enable)
            };
            UmeshuID3D10RasterizerState* st = nullptr;
            HRESULT hr = dev->lpVtbl->CreateRasterizerState(dev, &desc, &st);
            if (FAILED(hr) || !st) return hr;
            p->out_state = handles.insert(UMESHU_DXMT_KIND_D3D10_RASTER_STATE, st, releaseCom10);
            if (!p->out_state) { releaseCom10(st); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_BLEND_STATE: {
            auto* p = static_cast<umeshu_d3d10_create_blend_state_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_BLEND_DESC desc{};
            desc.AlphaToCoverageEnable = static_cast<BOOL>(p->desc.alpha_to_coverage_enable);
            for (int i = 0; i < 8; i++) {
                desc.BlendEnable[i] = static_cast<BOOL>(p->desc.blend_enable[i]);
                desc.RenderTargetWriteMask[i] = static_cast<UINT8>(p->desc.render_target_write_mask[i]);
            }
            desc.SrcBlend = p->desc.src_blend;
            desc.DestBlend = p->desc.dest_blend;
            desc.BlendOp = p->desc.blend_op;
            desc.SrcBlendAlpha = p->desc.src_blend_alpha;
            desc.DestBlendAlpha = p->desc.dest_blend_alpha;
            desc.BlendOpAlpha = p->desc.blend_op_alpha;
            UmeshuID3D10BlendState* st = nullptr;
            HRESULT hr = dev->lpVtbl->CreateBlendState(dev, &desc, &st);
            if (FAILED(hr) || !st) return hr;
            p->out_state = handles.insert(UMESHU_DXMT_KIND_D3D10_BLEND_STATE, st, releaseCom10);
            if (!p->out_state) { releaseCom10(st); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_BLEND_STATE1: {
            auto* p = static_cast<umeshu_d3d10_create_blend_state1_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* unk = static_cast<UmeshuIUnknown*>(d->ptr);
            void* dev1_raw = nullptr;
            if (FAILED(unk->lpVtbl->QueryInterface(unk, &UMESHU_IID_ID3D10Device1, &dev1_raw)) || !dev1_raw) {
                return E_NOINTERFACE;
            }
            auto* dev1 = static_cast<UmeshuID3D10Device1*>(dev1_raw);
            UMESHU_D3D10_BLEND_DESC1 desc{};
            desc.AlphaToCoverageEnable = static_cast<BOOL>(p->desc.alpha_to_coverage_enable);
            desc.IndependentBlendEnable = static_cast<BOOL>(p->desc.independent_blend_enable);
            for (int i = 0; i < 8; i++) {
                desc.RenderTarget[i].BlendEnable = static_cast<BOOL>(p->desc.render_target[i].blend_enable);
                desc.RenderTarget[i].SrcBlend = p->desc.render_target[i].src_blend;
                desc.RenderTarget[i].DestBlend = p->desc.render_target[i].dest_blend;
                desc.RenderTarget[i].BlendOp = p->desc.render_target[i].blend_op;
                desc.RenderTarget[i].SrcBlendAlpha = p->desc.render_target[i].src_blend_alpha;
                desc.RenderTarget[i].DestBlendAlpha = p->desc.render_target[i].dest_blend_alpha;
                desc.RenderTarget[i].BlendOpAlpha = p->desc.render_target[i].blend_op_alpha;
                desc.RenderTarget[i].RenderTargetWriteMask = static_cast<UINT8>(p->desc.render_target[i].render_target_write_mask);
            }
            UmeshuID3D10BlendState1* st = nullptr;
            HRESULT hr = dev1->lpVtbl->CreateBlendState1(dev1, &desc, &st);
            dev1->lpVtbl->Release(dev1);
            if (FAILED(hr) || !st) return hr;
            p->out_state = handles.insert(UMESHU_DXMT_KIND_D3D10_BLEND_STATE, st, releaseCom10);
            if (!p->out_state) { releaseCom10(st); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_DEPTH_STATE: {
            auto* p = static_cast<umeshu_d3d10_create_depth_state_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_DEPTH_STENCIL_DESC desc{};
            desc.DepthEnable = static_cast<BOOL>(p->desc.depth_enable);
            desc.DepthWriteMask = p->desc.depth_write_mask;
            desc.DepthFunc = p->desc.depth_func;
            desc.StencilEnable = static_cast<BOOL>(p->desc.stencil_enable);
            desc.StencilReadMask = static_cast<UINT8>(p->desc.stencil_read_mask);
            desc.StencilWriteMask = static_cast<UINT8>(p->desc.stencil_write_mask);
            desc.FrontFace = {p->desc.front_face.stencil_fail_op, p->desc.front_face.stencil_depth_fail_op,
                              p->desc.front_face.stencil_pass_op, p->desc.front_face.stencil_func};
            desc.BackFace  = {p->desc.back_face.stencil_fail_op, p->desc.back_face.stencil_depth_fail_op,
                              p->desc.back_face.stencil_pass_op, p->desc.back_face.stencil_func};
            UmeshuID3D10DepthStencilState* st = nullptr;
            HRESULT hr = dev->lpVtbl->CreateDepthStencilState(dev, &desc, &st);
            if (FAILED(hr) || !st) return hr;
            p->out_state = handles.insert(UMESHU_DXMT_KIND_D3D10_DEPTH_STATE, st, releaseCom10);
            if (!p->out_state) { releaseCom10(st); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_SAMPLER_STATE: {
            auto* p = static_cast<umeshu_d3d10_create_sampler_state_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_SAMPLER_DESC desc{};
            desc.Filter = p->desc.filter;
            desc.AddressU = p->desc.address_u;
            desc.AddressV = p->desc.address_v;
            desc.AddressW = p->desc.address_w;
            desc.MipLODBias = p->desc.mip_lod_bias;
            desc.MaxAnisotropy = p->desc.max_anisotropy;
            desc.ComparisonFunc = p->desc.comparison_func;
            std::memcpy(desc.BorderColor, p->desc.border_color, sizeof(desc.BorderColor));
            desc.MinLOD = p->desc.min_lod;
            desc.MaxLOD = p->desc.max_lod;
            UmeshuID3D10SamplerState* st = nullptr;
            HRESULT hr = dev->lpVtbl->CreateSamplerState(dev, &desc, &st);
            if (FAILED(hr) || !st) return hr;
            p->out_state = handles.insert(UMESHU_DXMT_KIND_D3D10_SAMPLER_STATE, st, releaseCom10);
            if (!p->out_state) { releaseCom10(st); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DEVICE_CREATE_QUERY: {
            auto* p = static_cast<umeshu_d3d10_create_query_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_QUERY_DESC desc{ p->desc.query_type, p->desc.misc_flags };
            UmeshuID3D10Query* q = nullptr;
            HRESULT hr = dev->lpVtbl->CreateQuery(dev, &desc, &q);
            if (FAILED(hr) || !q) return hr;
            p->out_query = handles.insert(UMESHU_DXMT_KIND_D3D10_QUERY, q, releaseCom10);
            if (!p->out_query) { releaseCom10(q); return E_OUTOFMEMORY; }
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_RESOURCE_GET_INFO: {
            auto* p = static_cast<umeshu_d3d10_resource_info_params_t*>(raw_params);
            auto r = handles.lookup(p->resource);
            if (!r) return E_INVALIDARG;
            p->resource_kind = r->kind;
            if (r->kind == UMESHU_DXMT_KIND_D3D10_BUFFER) {
                auto* b = static_cast<UmeshuID3D10Buffer*>(r->ptr);
                UMESHU_D3D10_BUFFER_DESC bd{};
                b->lpVtbl->GetDesc(b, &bd);
                p->buffer_desc = {bd.ByteWidth, bd.Usage, bd.BindFlags, bd.CPUAccessFlags, bd.MiscFlags};
                p->mapped_byte_size = bd.ByteWidth;
                return S_OK;
            }
            if (r->kind == UMESHU_DXMT_KIND_D3D10_TEXTURE2D) {
                auto* t = static_cast<UmeshuID3D10Texture2D*>(r->ptr);
                UMESHU_D3D10_TEXTURE2D_DESC td{};
                t->lpVtbl->GetDesc(t, &td);
                p->texture2d_desc = {td.Width, td.Height, td.MipLevels, td.ArraySize, td.Format,
                                     {td.SampleDesc.Count, td.SampleDesc.Quality},
                                     td.Usage, td.BindFlags, td.CPUAccessFlags, td.MiscFlags};
                p->mapped_byte_size = td.Width * td.Height * formatBytesPerPixel10(td.Format);
                return S_OK;
            }
            return E_INVALIDARG;
        }

        /* ---------- Device pipeline state & draw commands ---------- */

        case UMESHU_DXMT_OP_D3D10_CLEAR_RTV: {
            auto* p = static_cast<umeshu_d3d10_clear_rtv_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto rtv = handles.lookup(p->rtv, UMESHU_DXMT_KIND_D3D10_RTV);
            if (!d || !rtv) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->ClearRenderTargetView(dev, static_cast<UmeshuID3D10RenderTargetView*>(rtv->ptr), p->color);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_CLEAR_DSV: {
            auto* p = static_cast<umeshu_d3d10_clear_dsv_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto dsv = handles.lookup(p->dsv, UMESHU_DXMT_KIND_D3D10_DSV);
            if (!d || !dsv) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->ClearDepthStencilView(
                dev, static_cast<UmeshuID3D10DepthStencilView*>(dsv->ptr),
                p->clear_flags, p->depth, static_cast<UINT8>(p->stencil));
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_IA_SET_INPUT_LAYOUT: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto obj = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D10_INPUT_LAYOUT) : nullptr;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->IASetInputLayout(dev, obj ? static_cast<UmeshuID3D10InputLayout*>(obj->ptr) : nullptr);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_IA_SET_VERTEX_BUFFERS: {
            auto* p = static_cast<umeshu_d3d10_ia_set_vb_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            const uint32_t n = std::min(p->num_buffers, 16u);
            std::shared_ptr<BackendObject> refs[16];
            UmeshuID3D10Buffer* ptrs[16]{};
            for (uint32_t i = 0; i < n; i++) {
                if (p->buffers[i]) {
                    refs[i] = handles.lookup(p->buffers[i], UMESHU_DXMT_KIND_D3D10_BUFFER);
                    ptrs[i] = refs[i] ? static_cast<UmeshuID3D10Buffer*>(refs[i]->ptr) : nullptr;
                }
            }
            dev->lpVtbl->IASetVertexBuffers(dev, p->start_slot, n, ptrs, p->strides, p->offsets);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_IA_SET_INDEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d10_ia_set_ib_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto b = p->buffer ? handles.lookup(p->buffer, UMESHU_DXMT_KIND_D3D10_BUFFER) : nullptr;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->IASetIndexBuffer(dev, b ? static_cast<UmeshuID3D10Buffer*>(b->ptr) : nullptr, p->format, p->offset);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_IA_SET_TOPOLOGY: {
            auto* p = static_cast<umeshu_d3d10_set_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->IASetPrimitiveTopology(dev, p->value);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_VS_SET_SHADER: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto sh = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D10_VERTEX_SHADER) : nullptr;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->VSSetShader(dev, sh ? static_cast<UmeshuID3D10VertexShader*>(sh->ptr) : nullptr);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_PS_SET_SHADER: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto sh = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D10_PIXEL_SHADER) : nullptr;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->PSSetShader(dev, sh ? static_cast<UmeshuID3D10PixelShader*>(sh->ptr) : nullptr);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_GS_SET_SHADER: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto sh = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D10_GEOM_SHADER) : nullptr;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->GSSetShader(dev, sh ? static_cast<UmeshuID3D10GeometryShader*>(sh->ptr) : nullptr);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_VS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D10_PS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D10_GS_SET_CBUFFERS:
        case UMESHU_DXMT_OP_D3D10_PS_SET_SRVS:
        case UMESHU_DXMT_OP_D3D10_PS_SET_SAMPLERS: {
            auto* p = static_cast<umeshu_d3d10_set_slots_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            const uint32_t n = std::min(p->count, 16u);
            std::shared_ptr<BackendObject> refs[16];
            void* ptrs[16]{};
            for (uint32_t i = 0; i < n; i++) {
                if (p->handles[i]) {
                    refs[i] = handles.lookup(p->handles[i]);
                    ptrs[i] = refs[i] ? refs[i]->ptr : nullptr;
                }
            }
            if (opcode == UMESHU_DXMT_OP_D3D10_VS_SET_CBUFFERS)
                dev->lpVtbl->VSSetConstantBuffers(dev, p->start_slot, n, reinterpret_cast<UmeshuID3D10Buffer* const*>(ptrs));
            else if (opcode == UMESHU_DXMT_OP_D3D10_PS_SET_CBUFFERS)
                dev->lpVtbl->PSSetConstantBuffers(dev, p->start_slot, n, reinterpret_cast<UmeshuID3D10Buffer* const*>(ptrs));
            else if (opcode == UMESHU_DXMT_OP_D3D10_GS_SET_CBUFFERS)
                dev->lpVtbl->GSSetConstantBuffers(dev, p->start_slot, n, reinterpret_cast<UmeshuID3D10Buffer* const*>(ptrs));
            else if (opcode == UMESHU_DXMT_OP_D3D10_PS_SET_SRVS)
                dev->lpVtbl->PSSetShaderResources(dev, p->start_slot, n, reinterpret_cast<UmeshuID3D10ShaderResourceView* const*>(ptrs));
            else
                dev->lpVtbl->PSSetSamplers(dev, p->start_slot, n, reinterpret_cast<UmeshuID3D10SamplerState* const*>(ptrs));
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_RS_SET_STATE: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto st = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D10_RASTER_STATE) : nullptr;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->RSSetState(dev, st ? static_cast<UmeshuID3D10RasterizerState*>(st->ptr) : nullptr);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_RS_SET_VIEWPORTS: {
            auto* p = static_cast<umeshu_d3d10_rs_set_viewports_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            const uint32_t n = std::min(p->num_viewports, 16u);
            UMESHU_D3D10_VIEWPORT vps[16]{};
            for (uint32_t i = 0; i < n; i++) {
                vps[i] = {p->viewports[i].top_left_x, p->viewports[i].top_left_y,
                          p->viewports[i].width, p->viewports[i].height,
                          p->viewports[i].min_depth, p->viewports[i].max_depth};
            }
            dev->lpVtbl->RSSetViewports(dev, n, vps);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_RS_SET_SCISSOR_RECTS: {
            auto* p = static_cast<umeshu_d3d10_rs_set_scissors_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            const uint32_t n = std::min(p->num_rects, 16u);
            RECT rects[16]{};
            for (uint32_t i = 0; i < n; i++) {
                rects[i] = {p->rects[i].left, p->rects[i].top, p->rects[i].right, p->rects[i].bottom};
            }
            dev->lpVtbl->RSSetScissorRects(dev, n, rects);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_OM_SET_RENDER_TARGETS: {
            auto* p = static_cast<umeshu_d3d10_om_set_rtvs_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            const uint32_t n = std::min(p->num_views, 8u);
            std::shared_ptr<BackendObject> refs[8];
            UmeshuID3D10RenderTargetView* rtvs[8]{};
            for (uint32_t i = 0; i < n; i++) {
                if (p->rtvs[i]) {
                    refs[i] = handles.lookup(p->rtvs[i], UMESHU_DXMT_KIND_D3D10_RTV);
                    rtvs[i] = refs[i] ? static_cast<UmeshuID3D10RenderTargetView*>(refs[i]->ptr) : nullptr;
                }
            }
            auto dsv = p->dsv ? handles.lookup(p->dsv, UMESHU_DXMT_KIND_D3D10_DSV) : nullptr;
            dev->lpVtbl->OMSetRenderTargets(dev, n, rtvs, dsv ? static_cast<UmeshuID3D10DepthStencilView*>(dsv->ptr) : nullptr);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_OM_SET_BLEND_STATE: {
            auto* p = static_cast<umeshu_d3d10_om_set_blend_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto st = p->blend_state ? handles.lookup(p->blend_state, UMESHU_DXMT_KIND_D3D10_BLEND_STATE) : nullptr;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->OMSetBlendState(dev, st ? static_cast<UmeshuID3D10BlendState*>(st->ptr) : nullptr, p->blend_factor, p->sample_mask);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_OM_SET_DEPTH_STATE: {
            auto* p = static_cast<umeshu_d3d10_om_set_depth_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto st = p->depth_state ? handles.lookup(p->depth_state, UMESHU_DXMT_KIND_D3D10_DEPTH_STATE) : nullptr;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->OMSetDepthStencilState(dev, st ? static_cast<UmeshuID3D10DepthStencilState*>(st->ptr) : nullptr, p->stencil_ref);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DRAW: {
            auto* p = static_cast<umeshu_d3d10_draw_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->Draw(dev, p->count, p->start_location);
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DRAW_INDEXED: {
            auto* p = static_cast<umeshu_d3d10_draw_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->DrawIndexed(dev, p->count, p->start_location, p->base_vertex_location);
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DRAW_INSTANCED: {
            auto* p = static_cast<umeshu_d3d10_draw_instanced_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->DrawInstanced(dev, p->count_per_instance, p->instance_count, p->start_location, p->start_instance_location);
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_DRAW_INDEXED_INSTANCED: {
            auto* p = static_cast<umeshu_d3d10_draw_instanced_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->DrawIndexedInstanced(
                dev, p->count_per_instance, p->instance_count,
                p->start_location, p->base_vertex_location, p->start_instance_location);
            counters.draw.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_UPDATE_SUBRESOURCE: {
            auto* p = static_cast<umeshu_d3d10_update_subresource_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto r = handles.lookup(p->dst_resource);
            if (!d || !r || !p->src_data_ptr) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_BOX box{p->dst_box.left, p->dst_box.top, p->dst_box.front,
                                 p->dst_box.right, p->dst_box.bottom, p->dst_box.back};
            dev->lpVtbl->UpdateSubresource(
                dev, static_cast<UmeshuID3D10Resource*>(r->ptr), p->dst_subresource,
                p->has_dst_box ? &box : nullptr,
                reinterpret_cast<const void*>(static_cast<uintptr_t>(p->src_data_ptr)),
                p->src_row_pitch, p->src_depth_pitch);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_COPY_RESOURCE: {
            auto* p = static_cast<umeshu_d3d10_copy_resource_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto dst = handles.lookup(p->dst_resource);
            auto src = handles.lookup(p->src_resource);
            if (!d || !dst || !src) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->CopyResource(dev, static_cast<UmeshuID3D10Resource*>(dst->ptr),
                                      static_cast<UmeshuID3D10Resource*>(src->ptr));
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_COPY_SUBRESOURCE_REGION: {
            auto* p = static_cast<umeshu_d3d10_copy_region_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto dst = handles.lookup(p->dst_resource);
            auto src = handles.lookup(p->src_resource);
            if (!d || !dst || !src) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            UMESHU_D3D10_BOX box{p->src_box.left, p->src_box.top, p->src_box.front,
                                 p->src_box.right, p->src_box.bottom, p->src_box.back};
            dev->lpVtbl->CopySubresourceRegion(
                dev, static_cast<UmeshuID3D10Resource*>(dst->ptr), p->dst_subresource,
                p->dst_x, p->dst_y, p->dst_z,
                static_cast<UmeshuID3D10Resource*>(src->ptr), p->src_subresource,
                p->has_src_box ? &box : nullptr);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_FLUSH: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->Flush(dev);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_CLEAR_STATE: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->ClearState(dev);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_GENERATE_MIPS: {
            auto* p = static_cast<umeshu_d3d10_set_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->context, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto srv = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D10_SRV);
            if (!d || !srv) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->GenerateMips(dev, static_cast<UmeshuID3D10ShaderResourceView*>(srv->ptr));
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_RESOLVE_SUBRESOURCE: {
            auto* p = static_cast<umeshu_d3d10_resolve_subresource_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D10_DEVICE);
            auto dst = handles.lookup(p->dst_resource);
            auto src = handles.lookup(p->src_resource);
            if (!d || !dst || !src) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuID3D10Device*>(d->ptr);
            dev->lpVtbl->ResolveSubresource(
                dev, static_cast<UmeshuID3D10Resource*>(dst->ptr), p->dst_subresource,
                static_cast<UmeshuID3D10Resource*>(src->ptr), p->src_subresource, p->format);
            return S_OK;
        }

        /* ---------- Resource Map / Unmap (Buffer & Texture2D) ---------- */

        case UMESHU_DXMT_OP_D3D10_BUFFER_MAP: {
            auto* p = static_cast<umeshu_d3d10_map_params_t*>(raw_params);
            auto r = handles.lookup(p->resource, UMESHU_DXMT_KIND_D3D10_BUFFER);
            if (!r) return E_INVALIDARG;
            auto* buf = static_cast<UmeshuID3D10Buffer*>(r->ptr);

            void* mapped_ptr = nullptr;
            HRESULT hr = buf->lpVtbl->Map(buf, p->map_type, p->map_flags, &mapped_ptr);
            if (FAILED(hr)) return hr;

            UMESHU_D3D10_BUFFER_DESC bd{};
            buf->lpVtbl->GetDesc(buf, &bd);
            const uint64_t byte_size = bd.ByteWidth;
            p->required_bytes = byte_size;
            p->row_pitch = bd.ByteWidth;

            const uintptr_t va = reinterpret_cast<uintptr_t>(mapped_ptr);
            const bool fits_32bit = fitsGuestAddress(va, p->required_bytes) && !p->force_bounce;
            if (fits_32bit) {
                p->direct_ptr = static_cast<uint64_t>(va);
                p->used_bounce = 0;
                auto& tracker = d3d10MapTracker();
                std::lock_guard<std::mutex> lock(tracker.mutex);
                tracker.active[mapKey10(p->resource, 0)] =
                    ActiveDxmtMap10{mapped_ptr, 0, byte_size, p->map_type, false};
                counters.map_direct.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            if (p->bounce_ptr == 0 || p->bounce_capacity < byte_size) {
                buf->lpVtbl->Unmap(buf);
                p->direct_ptr = 0;
                p->used_bounce = 1;
                return E_OUTOFMEMORY;
            }

            void* guest_dst = reinterpret_cast<void*>(static_cast<uintptr_t>(p->bounce_ptr));
            if (isReadMap10(p->map_type) && byte_size > 0 && mapped_ptr) {
                std::memcpy(guest_dst, mapped_ptr, static_cast<size_t>(byte_size));
            }
            p->direct_ptr = 0;
            p->used_bounce = 1;
            {
                auto& tracker = d3d10MapTracker();
                std::lock_guard<std::mutex> lock(tracker.mutex);
                tracker.active[mapKey10(p->resource, 0)] =
                    ActiveDxmtMap10{mapped_ptr, p->bounce_ptr, byte_size, p->map_type, true};
            }
            counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_BUFFER_UNMAP: {
            auto* p = static_cast<umeshu_d3d10_unmap_params_t*>(raw_params);
            auto r = handles.lookup(p->resource, UMESHU_DXMT_KIND_D3D10_BUFFER);
            if (!r) return E_INVALIDARG;
            {
                auto& tracker = d3d10MapTracker();
                std::lock_guard<std::mutex> lock(tracker.mutex);
                auto it = tracker.active.find(mapKey10(p->resource, 0));
                if (it != tracker.active.end()) {
                    const ActiveDxmtMap10 am = it->second;
                    if (am.used_bounce && isWriteMap10(am.map_type) && am.bounce_ptr != 0 && am.mapped_va && am.byte_size > 0) {
                        const void* guest_src = reinterpret_cast<const void*>(static_cast<uintptr_t>(am.bounce_ptr));
                        std::memcpy(am.mapped_va, guest_src, static_cast<size_t>(am.byte_size));
                    }
                    tracker.active.erase(it);
                }
            }
            auto* buf = static_cast<UmeshuID3D10Buffer*>(r->ptr);
            buf->lpVtbl->Unmap(buf);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_TEX2D_MAP: {
            auto* p = static_cast<umeshu_d3d10_map_params_t*>(raw_params);
            auto r = handles.lookup(p->resource, UMESHU_DXMT_KIND_D3D10_TEXTURE2D);
            if (!r) return E_INVALIDARG;
            auto* tex = static_cast<UmeshuID3D10Texture2D*>(r->ptr);

            UMESHU_D3D10_MAPPED_TEXTURE2D mapped{};
            HRESULT hr = tex->lpVtbl->Map(tex, p->subresource, p->map_type, p->map_flags, &mapped);
            if (FAILED(hr)) return hr;

            UMESHU_D3D10_TEXTURE2D_DESC td{};
            tex->lpVtbl->GetDesc(tex, &td);
            const uint32_t mip_levels = td.MipLevels ? td.MipLevels : 1u;
            const uint32_t mip = p->subresource % mip_levels;
            const uint32_t mip_w = std::max(1u, td.Width >> mip);
            const uint32_t mip_h = std::max(1u, td.Height >> mip);
            const uint32_t row_pitch = mapped.RowPitch ? mapped.RowPitch : (mip_w * formatBytesPerPixel10(td.Format));
            const uint64_t byte_size = static_cast<uint64_t>(row_pitch) * mip_h;

            p->required_bytes = byte_size;
            p->row_pitch = row_pitch;

            const uintptr_t va = reinterpret_cast<uintptr_t>(mapped.pData);
            const bool fits_32bit = fitsGuestAddress(va, p->required_bytes) && !p->force_bounce;
            if (fits_32bit) {
                p->direct_ptr = static_cast<uint64_t>(va);
                p->used_bounce = 0;
                auto& tracker = d3d10MapTracker();
                std::lock_guard<std::mutex> lock(tracker.mutex);
                tracker.active[mapKey10(p->resource, p->subresource)] =
                    ActiveDxmtMap10{mapped.pData, 0, byte_size, p->map_type, false};
                counters.map_direct.fetch_add(1, std::memory_order_relaxed);
                return S_OK;
            }

            if (p->bounce_ptr == 0 || p->bounce_capacity < byte_size) {
                tex->lpVtbl->Unmap(tex, p->subresource);
                p->direct_ptr = 0;
                p->used_bounce = 1;
                return E_OUTOFMEMORY;
            }

            void* guest_dst = reinterpret_cast<void*>(static_cast<uintptr_t>(p->bounce_ptr));
            if (isReadMap10(p->map_type) && byte_size > 0 && mapped.pData) {
                std::memcpy(guest_dst, mapped.pData, static_cast<size_t>(byte_size));
            }
            p->direct_ptr = 0;
            p->used_bounce = 1;
            {
                auto& tracker = d3d10MapTracker();
                std::lock_guard<std::mutex> lock(tracker.mutex);
                tracker.active[mapKey10(p->resource, p->subresource)] =
                    ActiveDxmtMap10{mapped.pData, p->bounce_ptr, byte_size, p->map_type, true};
            }
            counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_TEX2D_UNMAP: {
            auto* p = static_cast<umeshu_d3d10_unmap_params_t*>(raw_params);
            auto r = handles.lookup(p->resource, UMESHU_DXMT_KIND_D3D10_TEXTURE2D);
            if (!r) return E_INVALIDARG;
            {
                auto& tracker = d3d10MapTracker();
                std::lock_guard<std::mutex> lock(tracker.mutex);
                auto it = tracker.active.find(mapKey10(p->resource, p->subresource));
                if (it != tracker.active.end()) {
                    const ActiveDxmtMap10 am = it->second;
                    if (am.used_bounce && isWriteMap10(am.map_type) && am.bounce_ptr != 0 && am.mapped_va && am.byte_size > 0) {
                        const void* guest_src = reinterpret_cast<const void*>(static_cast<uintptr_t>(am.bounce_ptr));
                        std::memcpy(am.mapped_va, guest_src, static_cast<size_t>(am.byte_size));
                    }
                    tracker.active.erase(it);
                }
            }
            auto* tex = static_cast<UmeshuID3D10Texture2D*>(r->ptr);
            tex->lpVtbl->Unmap(tex, p->subresource);
            return S_OK;
        }

        /* ---------- Query / Asynchronous ---------- */

        case UMESHU_DXMT_OP_D3D10_QUERY_BEGIN: {
            auto* p = static_cast<umeshu_d3d10_query_op_params_t*>(raw_params);
            auto q = handles.lookup(p->query, UMESHU_DXMT_KIND_D3D10_QUERY);
            if (!q) return E_INVALIDARG;
            auto* query = static_cast<UmeshuID3D10Query*>(q->ptr);
            query->lpVtbl->Begin(query);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_QUERY_END: {
            auto* p = static_cast<umeshu_d3d10_query_op_params_t*>(raw_params);
            auto q = handles.lookup(p->query, UMESHU_DXMT_KIND_D3D10_QUERY);
            if (!q) return E_INVALIDARG;
            auto* query = static_cast<UmeshuID3D10Query*>(q->ptr);
            query->lpVtbl->End(query);
            return S_OK;
        }

        case UMESHU_DXMT_OP_D3D10_QUERY_GET_DATA: {
            auto* p = static_cast<umeshu_d3d10_query_get_data_params_t*>(raw_params);
            auto q = handles.lookup(p->query, UMESHU_DXMT_KIND_D3D10_QUERY);
            if (!q) return E_INVALIDARG;
            auto* query = static_cast<UmeshuID3D10Query*>(q->ptr);
            return query->lpVtbl->GetData(
                query,
                p->data_ptr ? reinterpret_cast<void*>(static_cast<uintptr_t>(p->data_ptr)) : nullptr,
                p->data_size, p->get_data_flags);
        }

        case UMESHU_DXMT_OP_D3D10_QUERY_GET_DATA_SIZE: {
            auto* p = static_cast<umeshu_d3d10_query_op_params_t*>(raw_params);
            auto q = handles.lookup(p->query, UMESHU_DXMT_KIND_D3D10_QUERY);
            if (!q) return E_INVALIDARG;
            auto* query = static_cast<UmeshuID3D10Query*>(q->ptr);
            p->out_value = query->lpVtbl->GetDataSize(query);
            return S_OK;
        }

        default:
            return E_NOTIMPL;
    }
}

} // namespace umeshu::dxmt_native
