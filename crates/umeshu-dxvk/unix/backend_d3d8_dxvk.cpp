#include "backend_iface.hpp"
#include "present.hpp"
#include "umeshu_dxvk_d3d8_abi.h"
#include "umeshu_dxvk_d3d8_defs.h"
#include "d3d_raster.hpp"
#include "../../umeshu-guest/include/umeshu_guest_d3d8.hpp"

#include <dlfcn.h>

#include "d3d_fixed_function.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace umeshu::dxvk_native {

namespace {

using PfnDirect3DCreate8 = UmeshuIDirect3D8* (*)(UINT);

struct D3D8NativeLoader {
    std::once_flag once;
    void* d3d9_so = nullptr;
    void* d3d8_so = nullptr;
    PfnDirect3DCreate8 create_d3d8 = nullptr;

    bool ensureLoaded() {
        std::call_once(once, [this]() {
            static const char* kD3d9Candidates[] = { "libdxvk_d3d9.so", "libdxvk_d3d9.so.0" };
            static const char* kD3d8Candidates[] = { "libdxvk_d3d8.so", "libdxvk_d3d8.so.0" };

            d3d9_so = openDxvkNativeLibrary("UMESHU_DXVK_NATIVE_D3D9_SO", kD3d9Candidates, 2);
            if (d3d9_so) {
                registerUmeshuWsiCallbacks(d3d9_so);
            }
            d3d8_so = openDxvkNativeLibrary("UMESHU_DXVK_NATIVE_D3D8_SO", kD3d8Candidates, 2);
            if (d3d8_so) {
                registerUmeshuWsiCallbacks(d3d8_so);
                create_d3d8 = reinterpret_cast<PfnDirect3DCreate8>(dlsym(d3d8_so, "Direct3DCreate8"));
            }
        });
        return create_d3d8 != nullptr;
    }
};

D3D8NativeLoader& d3d8Loader() {
    static D3D8NativeLoader loader;
    return loader;
}

void releaseD3D8ComObject(void* ptr) {
    if (!ptr) return;
    auto* unk = static_cast<UmeshuIUnknown*>(ptr);
    unk->lpVtbl->Release(unk);
}

void toNativePresentParams(const umeshu_d3d8_present_params_t& in, UMESHU_D3DPRESENT_PARAMETERS8& out) {
    std::memset(&out, 0, sizeof(out));
    out.BackBufferWidth = in.back_buffer_width;
    out.BackBufferHeight = in.back_buffer_height;
    out.BackBufferFormat = in.back_buffer_format;
    out.BackBufferCount = in.back_buffer_count;
    out.MultiSampleType = in.multi_sample_type;
    out.SwapEffect = in.swap_effect;
    out.hDeviceWindow = reinterpret_cast<HWND>(static_cast<uintptr_t>(in.h_device_window));
    out.Windowed = in.windowed ? TRUE : FALSE;
    out.EnableAutoDepthStencil = in.enable_auto_depth_stencil ? TRUE : FALSE;
    out.AutoDepthStencilFormat = in.auto_depth_stencil_format;
    out.Flags = in.flags;
    out.FullScreen_RefreshRateInHz = in.fullscreen_refresh_rate_hz;
    out.FullScreen_PresentationInterval = in.fullscreen_presentation_interval;
}

void fromNativePresentParams(const UMESHU_D3DPRESENT_PARAMETERS8& in, umeshu_d3d8_present_params_t& out) {
    out.back_buffer_width = in.BackBufferWidth;
    out.back_buffer_height = in.BackBufferHeight;
    out.back_buffer_format = in.BackBufferFormat;
    out.back_buffer_count = in.BackBufferCount;
    out.multi_sample_type = in.MultiSampleType;
    out.swap_effect = in.SwapEffect;
    out.h_device_window = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(in.hDeviceWindow));
    out.windowed = in.Windowed ? 1u : 0u;
    out.enable_auto_depth_stencil = in.EnableAutoDepthStencil ? 1u : 0u;
    out.auto_depth_stencil_format = in.AutoDepthStencilFormat;
    out.flags = in.Flags;
    out.fullscreen_refresh_rate_hz = in.FullScreen_RefreshRateInHz;
    out.fullscreen_presentation_interval = in.FullScreen_PresentationInterval;
}

void fromNativeCaps(const UMESHU_D3DCAPS8& in, umeshu_d3d8_caps_t& out) {
    static_assert(sizeof(UMESHU_D3DCAPS8) == sizeof(umeshu_d3d8_caps_t), "D3DCAPS8 ABI parity");
    std::memcpy(&out, &in, sizeof(out));
}

void fromNativeSurfaceDesc(const UMESHU_D3DSURFACE_DESC8& in, umeshu_d3d8_surface_desc_t& out) {
    out.format = in.Format;
    out.type = in.Type;
    out.usage = in.Usage;
    out.pool = in.Pool;
    out.size = in.Size;
    out.multi_sample_type = in.MultiSampleType;
    out.width = in.Width;
    out.height = in.Height;
}

void hintPresentWindowSize(uint64_t focus_hwnd, const umeshu_d3d8_present_params_t& pp) {
    const uint64_t hwnd = pp.h_device_window ? pp.h_device_window : focus_hwnd;
    const uint32_t w = pp.client_width ? pp.client_width : pp.back_buffer_width;
    const uint32_t h = pp.client_height ? pp.client_height : pp.back_buffer_height;
    if (hwnd && w && h) {
        registerWindowSizeHint(hwnd, w, h);
    }
    if (focus_hwnd && focus_hwnd != hwnd && w && h) {
        registerWindowSizeHint(focus_hwnd, w, h);
    }
}

template<class Buffer, class Desc>
HRESULT lockBuffer(const std::shared_ptr<BackendObject>& owner, umeshu_d3d8_buf_lock_params_t& p,
                   const umeshu::guest::BridgeContext& ctx, BackendCounters& counters) {
    namespace d8 = umeshu::guest::d3d8;
    auto* buffer = static_cast<Buffer*>(owner->ptr);
    Desc desc{};
    HRESULT hr = buffer->lpVtbl->GetDesc(buffer, &desc);
    if (FAILED(hr)) return hr;
    d8::Rows rows{};
    if (!d8::bufferRows(p, desc.Size, rows)) return UMESHU_D3DERR_INVALIDCALL;
    return d8::locks(*owner).begin(ctx, 0, p, rows, counters, [&](void*& bits, d8::Rows&) {
        BYTE* data = nullptr;
        auto result = buffer->lpVtbl->Lock(buffer, p.offset_to_lock, p.size_to_lock, &data, p.flags);
        bits = data;
        return result;
    }, [](void* ptr, uint32_t) -> int32_t {
        auto* object = static_cast<Buffer*>(ptr);
        return object->lpVtbl->Unlock(object);
    });
}

} // namespace

int32_t dispatchD3D8Dxvk(
    uint32_t opcode,
    void* raw_params,
    HandleTable& handles,
    BackendCounters& counters,
    const umeshu::guest::BridgeContext& bridge_ctx)
{
    namespace d8 = umeshu::guest::d3d8;
    switch (opcode) {
        /* ---------- Direct3DCreate8 & IDirect3D8 ---------- */
        case UMESHU_DXVK_OP_D3D8_CREATE: {
            auto* p = static_cast<umeshu_d3d8_create_params_t*>(raw_params);
            if (!d3d8Loader().ensureLoaded()) {
                return UMESHU_D3DERR_NOTAVAILABLE;
            }
            UmeshuIDirect3D8* d3d = d3d8Loader().create_d3d8(p->sdk_version);
            if (!d3d) return UMESHU_D3DERR_NOTAVAILABLE;
            p->out_d3d8 = handles.insert(UMESHU_DXVK_KIND_D3D8_INTERFACE, d3d, releaseD3D8ComObject);
            return p->out_d3d8 ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_GET_ADAPTER_COUNT: {
            auto* p = static_cast<umeshu_d3d8_u32_query_params_t*>(raw_params);
            auto o = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            p->out_value = d3d->lpVtbl->GetAdapterCount(d3d);
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_GET_ADAPTER_IDENTIFIER: {
            auto* p = static_cast<umeshu_d3d8_adapter_ident_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d8, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            UMESHU_D3DADAPTER_IDENTIFIER8 ident{};
            HRESULT hr = d3d->lpVtbl->GetAdapterIdentifier(d3d, p->adapter, p->flags, &ident);
            if (FAILED(hr)) return hr;
            std::memset(&p->identifier, 0, sizeof(p->identifier));
            std::memcpy(p->identifier.driver, ident.Driver, sizeof(p->identifier.driver));
            std::memcpy(p->identifier.description, ident.Description, sizeof(p->identifier.description));
            p->identifier.driver_version = ident.DriverVersion;
            p->identifier.vendor_id = ident.VendorId;
            p->identifier.device_id = ident.DeviceId;
            p->identifier.sub_sys_id = ident.SubSysId;
            p->identifier.revision = ident.Revision;
            std::memcpy(p->identifier.device_identifier, &ident.DeviceIdentifier, sizeof(p->identifier.device_identifier));
            p->identifier.whql_level = ident.WHQLLevel;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_GET_ADAPTER_MODE_COUNT: {
            auto* p = static_cast<umeshu_d3d8_u32_query_params_t*>(raw_params);
            auto o = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            p->out_value = d3d->lpVtbl->GetAdapterModeCount(d3d, p->arg0);
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_ENUM_ADAPTER_MODES: {
            auto* p = static_cast<umeshu_d3d8_display_mode_params_t*>(raw_params);
            auto o = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            UMESHU_D3DDISPLAYMODE8 m{};
            HRESULT hr = d3d->lpVtbl->EnumAdapterModes(d3d, p->adapter, p->mode_index, &m);
            if (FAILED(hr)) return hr;
            p->mode = { m.Width, m.Height, m.RefreshRate, m.Format };
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_GET_ADAPTER_DISPLAY_MODE: {
            auto* p = static_cast<umeshu_d3d8_display_mode_params_t*>(raw_params);
            auto o = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            UMESHU_D3DDISPLAYMODE8 m{};
            HRESULT hr = d3d->lpVtbl->GetAdapterDisplayMode(d3d, p->adapter, &m);
            if (FAILED(hr)) return hr;
            p->mode = { m.Width, m.Height, m.RefreshRate, m.Format };
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_CHECK_DEVICE_TYPE: {
            auto* p = static_cast<umeshu_d3d8_check_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d8, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            return d3d->lpVtbl->CheckDeviceType(d3d, p->adapter, p->device_type, p->arg0, p->arg1, p->arg2 ? TRUE : FALSE);
        }

        case UMESHU_DXVK_OP_D3D8_CHECK_DEVICE_FORMAT: {
            auto* p = static_cast<umeshu_d3d8_check_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d8, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            return d3d->lpVtbl->CheckDeviceFormat(d3d, p->adapter, p->device_type, p->arg0, p->arg1, p->arg2, p->arg3);
        }

        case UMESHU_DXVK_OP_D3D8_CHECK_DEVICE_MULTISAMPLE: {
            auto* p = static_cast<umeshu_d3d8_check_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d8, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            return d3d->lpVtbl->CheckDeviceMultiSampleType(d3d, p->adapter, p->device_type, p->arg0, p->arg1 ? TRUE : FALSE, p->arg2);
        }

        case UMESHU_DXVK_OP_D3D8_CHECK_DEPTH_STENCIL_MATCH: {
            auto* p = static_cast<umeshu_d3d8_check_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d8, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            return d3d->lpVtbl->CheckDepthStencilMatch(d3d, p->adapter, p->device_type, p->arg0, p->arg1, p->arg2);
        }

        case UMESHU_DXVK_OP_D3D8_GET_DEVICE_CAPS: {
            auto* p = static_cast<umeshu_d3d8_caps_params_t*>(raw_params);
            auto o = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            UMESHU_D3DCAPS8 caps{};
            HRESULT hr = d3d->lpVtbl->GetDeviceCaps(d3d, p->adapter, p->device_type, &caps);
            if (FAILED(hr)) return hr;
            fromNativeCaps(caps, p->caps);
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_GET_ADAPTER_MONITOR: {
            auto* p = static_cast<umeshu_d3d8_u64_query_params_t*>(raw_params);
            auto o = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            HMONITOR mon = d3d->lpVtbl->GetAdapterMonitor(d3d, p->arg0);
            p->out_value = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(mon));
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_CREATE_DEVICE: {
            auto* p = static_cast<umeshu_d3d8_create_device_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d8, UMESHU_DXVK_KIND_D3D8_INTERFACE);
            if (!o) return E_INVALIDARG;
            auto* d3d = static_cast<UmeshuIDirect3D8*>(o->ptr);
            hintPresentWindowSize(p->h_focus_window, p->present_params);
            UMESHU_D3DPRESENT_PARAMETERS8 pp{};
            toNativePresentParams(p->present_params, pp);
            UmeshuIDirect3DDevice8* dev = nullptr;
            HRESULT hr = d3d->lpVtbl->CreateDevice(
                d3d, p->adapter, p->device_type,
                reinterpret_cast<HWND>(static_cast<uintptr_t>(p->h_focus_window)),
                p->behavior_flags, &pp, &dev);
            if (FAILED(hr) || !dev) return hr;
            fromNativePresentParams(pp, p->present_params);
            p->out_device = handles.insert(UMESHU_DXVK_KIND_D3D8_DEVICE, dev, releaseD3D8ComObject);
            return p->out_device ? S_OK : E_OUTOFMEMORY;
        }

        /* ---------- IDirect3DDevice8 lifecycle & presentation ---------- */
        case UMESHU_DXVK_OP_D3D8_DEV_TEST_COOP_LEVEL: {
            auto* p = static_cast<umeshu_d3d8_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->TestCooperativeLevel(dev);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_AVAIL_TEX_MEM: {
            auto* p = static_cast<umeshu_d3d8_u32_query_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            p->out_value = dev->lpVtbl->GetAvailableTextureMem(dev);
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_DIRECT3D: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3D8* d3d = nullptr;
            HRESULT hr = dev->lpVtbl->GetDirect3D(dev, &d3d);
            if (FAILED(hr) || !d3d) return hr;
            p->out_object = handles.insert(UMESHU_DXVK_KIND_D3D8_INTERFACE, d3d, releaseD3D8ComObject);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_DEVICE_CAPS: {
            auto* p = static_cast<umeshu_d3d8_caps_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UMESHU_D3DCAPS8 caps{};
            HRESULT hr = dev->lpVtbl->GetDeviceCaps(dev, &caps);
            if (FAILED(hr)) return hr;
            fromNativeCaps(caps, p->caps);
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CLIP_STATE: {
            auto* p = static_cast<umeshu_d3d_clip_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            return nativeClipState<UMESHU_D3DCLIPSTATUS8>(static_cast<UmeshuIDirect3DDevice8*>(d->ptr), *p);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_COLOR_STATE: {
            auto* p = static_cast<umeshu_d3d_color_params_t*>(raw_params);
            if ((p->op == UMESHU_GET_GAMMA || p->op == UMESHU_SET_GAMMA) && p->index)
                return UMESHU_D3DERR_INVALIDCALL;
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            return nativeColorState<UmeshuIDirect3DDevice8, UMESHU_D3DGAMMARAMP8>(static_cast<UmeshuIDirect3DDevice8*>(d->ptr), *p);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_RASTER_STATUS: {
            auto* p = static_cast<umeshu_d3d8_raster_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UMESHU_D3DDISPLAYMODE8 m{};
            HRESULT hr = dev->lpVtbl->GetDisplayMode(dev, &m);
            if (FAILED(hr)) return hr;
            return rasterStatus(*p, m.Height, m.RefreshRate, false);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_DISPLAY_MODE: {
            auto* p = static_cast<umeshu_d3d8_display_mode_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UMESHU_D3DDISPLAYMODE8 m{};
            HRESULT hr = dev->lpVtbl->GetDisplayMode(dev, &m);
            if (FAILED(hr)) return hr;
            p->mode = { m.Width, m.Height, m.RefreshRate, m.Format };
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_CREATION_PARAMS: {
            auto* p = static_cast<umeshu_d3d8_creation_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UMESHU_D3DDEVICE_CREATION_PARAMETERS8 cp{};
            HRESULT hr = dev->lpVtbl->GetCreationParameters(dev, &cp);
            if (FAILED(hr)) return hr;
            p->adapter_ordinal = cp.AdapterOrdinal;
            p->device_type = cp.DeviceType;
            p->h_focus_window = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cp.hFocusWindow));
            p->behavior_flags = cp.BehaviorFlags;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_RESET: {
            auto* p = static_cast<umeshu_d3d8_reset_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            hintPresentWindowSize(0, p->present_params);
            UMESHU_D3DPRESENT_PARAMETERS8 pp{};
            toNativePresentParams(p->present_params, pp);
            HRESULT hr = dev->lpVtbl->Reset(dev, &pp);
            if (FAILED(hr)) return hr;
            fromNativePresentParams(pp, p->present_params);
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_PRESENT: {
            auto* p = static_cast<umeshu_d3d8_present_call_params_t*>(raw_params);
            NativeDirtyRegion region;
            const RGNDATA* dirty = region.pack(p->dirty);
            auto d = handles.lookup(p->target, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            RECT src{ p->src_rect.left, p->src_rect.top, p->src_rect.right, p->src_rect.bottom };
            RECT dst{ p->dst_rect.left, p->dst_rect.top, p->dst_rect.right, p->dst_rect.bottom };
            HRESULT hr = dev->lpVtbl->Present(
                dev,
                p->has_src_rect ? &src : nullptr,
                p->has_dst_rect ? &dst : nullptr,
                reinterpret_cast<HWND>(static_cast<uintptr_t>(p->h_dest_window_override)),
                dirty);
            if (SUCCEEDED(hr)) counters.present.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_BACK_BUFFER: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3DSurface8* surf = nullptr;
            HRESULT hr = dev->lpVtbl->GetBackBuffer(dev, p->index, p->type, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_object = handles.insert(UMESHU_DXVK_KIND_D3D8_SURFACE, surf, releaseD3D8ComObject);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CREATE_SWAPCHAIN: {
            auto* p = static_cast<umeshu_d3d8_create_swapchain_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            hintPresentWindowSize(0, p->present_params);
            UMESHU_D3DPRESENT_PARAMETERS8 pp{};
            toNativePresentParams(p->present_params, pp);
            UmeshuIDirect3DSwapChain8* sc = nullptr;
            HRESULT hr = dev->lpVtbl->CreateAdditionalSwapChain(dev, &pp, &sc);
            if (FAILED(hr) || !sc) return hr;
            fromNativePresentParams(pp, p->present_params);
            p->out_swapchain = handles.insert(UMESHU_DXVK_KIND_D3D8_SWAPCHAIN, sc, releaseD3D8ComObject);
            return p->out_swapchain ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_BEGIN_SCENE: {
            auto* p = static_cast<umeshu_d3d8_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->BeginScene(dev);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_END_SCENE: {
            auto* p = static_cast<umeshu_d3d8_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->EndScene(dev);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CLEAR: {
            auto* p = static_cast<umeshu_d3d8_clear_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            const UMESHU_D3DRECT8* rects = nullptr;
            if (p->count && !guest::decodeGuestArrayConst(bridge_ctx, p->rects_ptr, p->count, &rects))
                return UMESHU_D3DERR_INVALIDCALL;
            return dev->lpVtbl->Clear(dev, p->count, rects, p->flags, p->color, p->z, p->stencil);
        }

        /* ---------- Fixed-function, state, stateblocks & textures ---------- */
        case UMESHU_DXVK_OP_D3D8_DEV_SET_TRANSFORM: {
            auto* p = static_cast<umeshu_d3d8_transform_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UMESHU_D3DMATRIX8 mat{};
            std::memcpy(mat.m, p->matrix.m, sizeof(mat.m));
            return dev->lpVtbl->SetTransform(dev, p->state, &mat);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_TRANSFORM: {
            auto* p = static_cast<umeshu_d3d8_transform_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UMESHU_D3DMATRIX8 mat{};
            HRESULT hr = dev->lpVtbl->GetTransform(dev, p->state, &mat);
            if (FAILED(hr)) return hr;
            std::memcpy(p->matrix.m, mat.m, sizeof(p->matrix.m));
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_VIEWPORT: {
            auto* p = static_cast<umeshu_d3d8_viewport_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UMESHU_D3DVIEWPORT8 vp{ p->viewport.x, p->viewport.y, p->viewport.width, p->viewport.height, p->viewport.min_z, p->viewport.max_z };
            return dev->lpVtbl->SetViewport(dev, &vp);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_VIEWPORT: {
            auto* p = static_cast<umeshu_d3d8_viewport_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UMESHU_D3DVIEWPORT8 vp{};
            HRESULT hr = dev->lpVtbl->GetViewport(dev, &vp);
            if (FAILED(hr)) return hr;
            p->viewport = { vp.X, vp.Y, vp.Width, vp.Height, vp.MinZ, vp.MaxZ };
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_MATERIAL:
        case UMESHU_DXVK_OP_D3D8_DEV_SET_MATERIAL: {
            auto* p = static_cast<umeshu_d3d8_material_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UMESHU_D3DMATERIAL8 mat{};
            static_assert(sizeof(UMESHU_D3DMATERIAL8) == sizeof(umeshu_d3d8_material_t), "D3DMATERIAL8 parity");
            if (opcode == UMESHU_DXVK_OP_D3D8_DEV_GET_MATERIAL) {
                HRESULT hr = dev->lpVtbl->GetMaterial(dev, &mat);
                if (SUCCEEDED(hr)) std::memcpy(&p->material, &mat, sizeof(mat));
                return hr;
            }
            std::memcpy(&mat, &p->material, sizeof(mat));
            return dev->lpVtbl->SetMaterial(dev, &mat);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_LIGHT:
        case UMESHU_DXVK_OP_D3D8_DEV_SET_LIGHT: {
            auto* p = static_cast<umeshu_d3d8_light_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UMESHU_D3DLIGHT8 lt{};
            static_assert(sizeof(UMESHU_D3DLIGHT8) == sizeof(umeshu_d3d8_light_t), "D3DLIGHT8 parity");
            if (opcode == UMESHU_DXVK_OP_D3D8_DEV_GET_LIGHT) {
                HRESULT hr = dev->lpVtbl->GetLight(dev, p->index, &lt);
                if (SUCCEEDED(hr)) std::memcpy(&p->light, &lt, sizeof(lt));
                return hr;
            }
            std::memcpy(&lt, &p->light, sizeof(lt));
            return dev->lpVtbl->SetLight(dev, p->index, &lt);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_LIGHT_ENABLE:
        case UMESHU_DXVK_OP_D3D8_DEV_LIGHT_ENABLE: {
            auto* p = static_cast<umeshu_d3d8_light_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            if (opcode == UMESHU_DXVK_OP_D3D8_DEV_GET_LIGHT_ENABLE) {
                BOOL enabled = FALSE;
                HRESULT hr = dev->lpVtbl->GetLightEnable(dev, p->index, &enabled);
                p->enable = enabled;
                return hr;
            }
            return dev->lpVtbl->LightEnable(dev, p->index, p->enable ? TRUE : FALSE);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_RENDER_STATE: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->SetRenderState(dev, p->arg0, p->value);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_RENDER_STATE: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            DWORD val = 0;
            HRESULT hr = dev->lpVtbl->GetRenderState(dev, p->arg0, &val);
            p->value = val;
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_BEGIN_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->BeginStateBlock(dev);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_END_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            DWORD tok = 0;
            HRESULT hr = dev->lpVtbl->EndStateBlock(dev, &tok);
            p->value = tok;
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_APPLY_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->ApplyStateBlock(dev, p->arg0);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CAPTURE_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->CaptureStateBlock(dev, p->arg0);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_DELETE_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->DeleteStateBlock(dev, p->arg0);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CREATE_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            DWORD tok = 0;
            HRESULT hr = dev->lpVtbl->CreateStateBlock(dev, p->arg0, &tok);
            p->value = tok;
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_TEXTURE: {
            auto* p = static_cast<umeshu_d3d8_texture_stage_obj_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto t = p->texture ? handles.lookup(p->texture, UMESHU_DXVK_KIND_D3D8_TEXTURE) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->SetTexture(dev, p->stage, t ? static_cast<UmeshuIDirect3DBaseTexture8*>(t->ptr) : nullptr);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_TEXTURE: {
            auto* p = static_cast<umeshu_d3d8_texture_stage_obj_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3DBaseTexture8* tex = nullptr;
            HRESULT hr = dev->lpVtbl->GetTexture(dev, p->stage, &tex);
            if (FAILED(hr)) return hr;
            p->texture = tex ? handles.insert(UMESHU_DXVK_KIND_D3D8_TEXTURE, tex, releaseD3D8ComObject) : UMESHU_DXVK_HANDLE_INVALID;
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_TSS: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->SetTextureStageState(dev, p->arg0, p->arg1, p->value);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_TSS: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            DWORD val = 0;
            HRESULT hr = dev->lpVtbl->GetTextureStageState(dev, p->arg0, p->arg1, &val);
            p->value = val;
            return hr;
        }

        /* ---------- Resource creation & surface transfers ---------- */
        case UMESHU_DXVK_OP_D3D8_DEV_CREATE_TEXTURE: {
            auto* p = static_cast<umeshu_d3d8_create_texture_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3DTexture8* tex = nullptr;
            HRESULT hr = dev->lpVtbl->CreateTexture(dev, p->width, p->height, p->levels, p->usage, p->format, p->pool, &tex);
            if (FAILED(hr) || !tex) return hr;
            p->out_texture = handles.insert(UMESHU_DXVK_KIND_D3D8_TEXTURE, tex, releaseD3D8ComObject);
            return p->out_texture ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CREATE_VERTEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d8_create_buffer_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3DVertexBuffer8* vb = nullptr;
            HRESULT hr = dev->lpVtbl->CreateVertexBuffer(dev, p->length, p->usage, p->fvf_or_format, p->pool, &vb);
            if (FAILED(hr) || !vb) return hr;
            p->out_buffer = handles.insert(UMESHU_DXVK_KIND_D3D8_VERTEX_BUFFER, vb, releaseD3D8ComObject);
            return p->out_buffer ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CREATE_INDEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d8_create_buffer_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3DIndexBuffer8* ib = nullptr;
            HRESULT hr = dev->lpVtbl->CreateIndexBuffer(dev, p->length, p->usage, p->fvf_or_format, p->pool, &ib);
            if (FAILED(hr) || !ib) return hr;
            p->out_buffer = handles.insert(UMESHU_DXVK_KIND_D3D8_INDEX_BUFFER, ib, releaseD3D8ComObject);
            return p->out_buffer ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CREATE_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d8_create_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3DSurface8* surf = nullptr;
            HRESULT hr = dev->lpVtbl->CreateRenderTarget(dev, p->width, p->height, p->format, p->multi_sample, p->lockable ? TRUE : FALSE, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXVK_KIND_D3D8_SURFACE, surf, releaseD3D8ComObject);
            return p->out_surface ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CREATE_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d8_create_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3DSurface8* surf = nullptr;
            HRESULT hr = dev->lpVtbl->CreateDepthStencilSurface(dev, p->width, p->height, p->format, p->multi_sample, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXVK_KIND_D3D8_SURFACE, surf, releaseD3D8ComObject);
            return p->out_surface ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CREATE_IMAGE_SURFACE: {
            auto* p = static_cast<umeshu_d3d8_create_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3DSurface8* surf = nullptr;
            HRESULT hr = dev->lpVtbl->CreateImageSurface(dev, p->width, p->height, p->format, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXVK_KIND_D3D8_SURFACE, surf, releaseD3D8ComObject);
            return p->out_surface ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_COPY_RECTS: {
            auto* p = static_cast<umeshu_d3d8_copy_rects_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            auto s = handles.lookup(p->src_surface, UMESHU_DXVK_KIND_D3D8_SURFACE);
            auto dst = handles.lookup(p->dst_surface, UMESHU_DXVK_KIND_D3D8_SURFACE);
            if (!d || !s || !dst) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            const RECT* src_rects;
            const POINT* dst_pts;
            if (!d8::copyArrays(bridge_ctx, *p, src_rects, dst_pts)) return UMESHU_D3DERR_INVALIDCALL;
            return dev->lpVtbl->CopyRects(
                dev,
                static_cast<UmeshuIDirect3DSurface8*>(s->ptr),
                src_rects, p->rect_count,
                static_cast<UmeshuIDirect3DSurface8*>(dst->ptr),
                dst_pts);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_UPDATE_TEXTURE: {
            auto* p = static_cast<umeshu_d3d8_two_obj_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            auto src = handles.lookup(p->obj0, UMESHU_DXVK_KIND_D3D8_TEXTURE);
            auto dst = handles.lookup(p->obj1, UMESHU_DXVK_KIND_D3D8_TEXTURE);
            if (!d || !src || !dst) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->UpdateTexture(
                dev,
                static_cast<UmeshuIDirect3DBaseTexture8*>(src->ptr),
                static_cast<UmeshuIDirect3DBaseTexture8*>(dst->ptr));
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_FRONT_BUFFER: {
            auto* p = static_cast<umeshu_d3d8_two_obj_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            auto dst = handles.lookup(p->obj0, UMESHU_DXVK_KIND_D3D8_SURFACE);
            if (!d || !dst) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->GetFrontBuffer(dev, static_cast<UmeshuIDirect3DSurface8*>(dst->ptr));
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d8_two_obj_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto rt = p->obj0 ? handles.lookup(p->obj0, UMESHU_DXVK_KIND_D3D8_SURFACE) : nullptr;
            auto ds = p->obj1 ? handles.lookup(p->obj1, UMESHU_DXVK_KIND_D3D8_SURFACE) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->SetRenderTarget(
                dev,
                rt ? static_cast<UmeshuIDirect3DSurface8*>(rt->ptr) : nullptr,
                ds ? static_cast<UmeshuIDirect3DSurface8*>(ds->ptr) : nullptr);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3DSurface8* rt = nullptr;
            HRESULT hr = dev->lpVtbl->GetRenderTarget(dev, &rt);
            if (FAILED(hr) || !rt) return hr;
            p->out_object = handles.insert(UMESHU_DXVK_KIND_D3D8_SURFACE, rt, releaseD3D8ComObject);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            UmeshuIDirect3DSurface8* ds = nullptr;
            HRESULT hr = dev->lpVtbl->GetDepthStencilSurface(dev, &ds);
            if (FAILED(hr) || !ds) return hr;
            p->out_object = handles.insert(UMESHU_DXVK_KIND_D3D8_SURFACE, ds, releaseD3D8ComObject);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        /* ---------- Shaders, streams & draws ---------- */
        case UMESHU_DXVK_OP_D3D8_DEV_CREATE_VERTEX_SHADER: {
            auto* p = static_cast<umeshu_d3d8_create_shader_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            const DWORD *decl, *func;
            if (!d8::shader(bridge_ctx, *p, true, decl, func)) return UMESHU_D3DERR_INVALIDCALL;
            DWORD h = 0;
            HRESULT hr = dev->lpVtbl->CreateVertexShader(dev, decl, func, &h, p->usage);
            p->out_shader_handle = h;
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_VERTEX_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->SetVertexShader(dev, p->arg0);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_VERTEX_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            DWORD h = 0;
            HRESULT hr = dev->lpVtbl->GetVertexShader(dev, &h);
            p->value = h;
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_DELETE_VERTEX_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->DeleteVertexShader(dev, p->arg0);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_VS_CONST: {
            auto* p = static_cast<umeshu_d3d8_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d || !p->data_ptr) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            const void* data;
            if (!d8::constants(bridge_ctx, *p, data)) return UMESHU_D3DERR_INVALIDCALL;
            return dev->lpVtbl->SetVertexShaderConstant(dev, p->start_register, data, p->constant_count);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_CREATE_PIXEL_SHADER: {
            auto* p = static_cast<umeshu_d3d8_create_shader_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            const DWORD *decl, *func;
            if (!d8::shader(bridge_ctx, *p, false, decl, func)) return UMESHU_D3DERR_INVALIDCALL;
            DWORD h = 0;
            HRESULT hr = dev->lpVtbl->CreatePixelShader(dev, func, &h);
            p->out_shader_handle = h;
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_PIXEL_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->SetPixelShader(dev, p->arg0);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_GET_PIXEL_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            DWORD h = 0;
            HRESULT hr = dev->lpVtbl->GetPixelShader(dev, &h);
            p->value = h;
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_DELETE_PIXEL_SHADER: {
            auto* p = static_cast<umeshu_d3d8_state_u32_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->DeletePixelShader(dev, p->arg0);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_PS_CONST: {
            auto* p = static_cast<umeshu_d3d8_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d || !p->data_ptr) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            const void* data;
            if (!d8::constants(bridge_ctx, *p, data)) return UMESHU_D3DERR_INVALIDCALL;
            return dev->lpVtbl->SetPixelShaderConstant(dev, p->start_register, data, p->constant_count);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_STREAM_SOURCE: {
            auto* p = static_cast<umeshu_d3d8_set_stream_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto vb = p->buffer ? handles.lookup(p->buffer, UMESHU_DXVK_KIND_D3D8_VERTEX_BUFFER) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->SetStreamSource(
                dev, p->stream_or_base_vertex,
                vb ? static_cast<UmeshuIDirect3DVertexBuffer8*>(vb->ptr) : nullptr,
                p->stride);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_SET_INDICES: {
            auto* p = static_cast<umeshu_d3d8_set_stream_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto ib = p->buffer ? handles.lookup(p->buffer, UMESHU_DXVK_KIND_D3D8_INDEX_BUFFER) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            return dev->lpVtbl->SetIndices(
                dev,
                ib ? static_cast<UmeshuIDirect3DIndexBuffer8*>(ib->ptr) : nullptr,
                p->stream_or_base_vertex);
        }

        case UMESHU_DXVK_OP_D3D8_DEV_DRAW_PRIMITIVE: {
            auto* p = static_cast<umeshu_d3d8_draw_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            HRESULT hr = dev->lpVtbl->DrawPrimitive(dev, p->primitive_type, p->start_vertex_or_index, p->primitive_count);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_DRAW_INDEXED_PRIM: {
            auto* p = static_cast<umeshu_d3d8_draw_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            HRESULT hr = dev->lpVtbl->DrawIndexedPrimitive(
                dev, p->primitive_type, p->min_vertex_index, p->num_vertices, p->start_vertex_or_index, p->primitive_count);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_DRAW_PRIMITIVE_UP: {
            auto* p = static_cast<umeshu_d3d8_draw_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            d8::Draw draw;
            if (!draw.decode(bridge_ctx, *p, false)) return UMESHU_D3DERR_INVALIDCALL;
            HRESULT hr = dev->lpVtbl->DrawPrimitiveUP(
                dev, p->primitive_type, p->primitive_count,
                draw.vertices,
                p->vertex_stride);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_DEV_DRAW_INDEXED_PRIM_UP: {
            auto* p = static_cast<umeshu_d3d8_draw_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D8_DEVICE);
            if (!d) return E_INVALIDARG;
            auto* dev = static_cast<UmeshuIDirect3DDevice8*>(d->ptr);
            d8::Draw draw;
            if (!draw.decode(bridge_ctx, *p, true)) return UMESHU_D3DERR_INVALIDCALL;
            HRESULT hr = dev->lpVtbl->DrawIndexedPrimitiveUP(
                dev, p->primitive_type, p->min_vertex_index, p->num_vertices, p->primitive_count,
                draw.indices,
                p->index_format,
                draw.vertices,
                p->vertex_stride);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        /* ---------- IDirect3DSwapChain8 ---------- */
        case UMESHU_DXVK_OP_D3D8_SC_PRESENT: {
            auto* p = static_cast<umeshu_d3d8_present_call_params_t*>(raw_params);
            NativeDirtyRegion region;
            const RGNDATA* dirty = region.pack(p->dirty);
            auto s = handles.lookup(p->target, UMESHU_DXVK_KIND_D3D8_SWAPCHAIN);
            if (!s) return E_INVALIDARG;
            auto* sc = static_cast<UmeshuIDirect3DSwapChain8*>(s->ptr);
            RECT src{ p->src_rect.left, p->src_rect.top, p->src_rect.right, p->src_rect.bottom };
            RECT dst{ p->dst_rect.left, p->dst_rect.top, p->dst_rect.right, p->dst_rect.bottom };
            HRESULT hr = sc->lpVtbl->Present(
                sc,
                p->has_src_rect ? &src : nullptr,
                p->has_dst_rect ? &dst : nullptr,
                reinterpret_cast<HWND>(static_cast<uintptr_t>(p->h_dest_window_override)),
                dirty);
            if (SUCCEEDED(hr)) counters.present.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D8_SC_GET_BACK_BUFFER: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto s = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_SWAPCHAIN);
            if (!s) return E_INVALIDARG;
            auto* sc = static_cast<UmeshuIDirect3DSwapChain8*>(s->ptr);
            UmeshuIDirect3DSurface8* surf = nullptr;
            HRESULT hr = sc->lpVtbl->GetBackBuffer(sc, p->index, p->type, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_object = handles.insert(UMESHU_DXVK_KIND_D3D8_SURFACE, surf, releaseD3D8ComObject);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        /* ---------- IDirect3DSurface8 ---------- */
        case UMESHU_DXVK_OP_D3D8_SURF_GET_DESC: {
            auto* p = static_cast<umeshu_d3d8_surface_desc_params_t*>(raw_params);
            auto s = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_SURFACE);
            if (!s) return E_INVALIDARG;
            auto* surf = static_cast<UmeshuIDirect3DSurface8*>(s->ptr);
            UMESHU_D3DSURFACE_DESC8 desc{};
            HRESULT hr = surf->lpVtbl->GetDesc(surf, &desc);
            if (FAILED(hr)) return hr;
            fromNativeSurfaceDesc(desc, p->desc);
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_SURF_LOCK_RECT: {
            auto* p = static_cast<umeshu_d3d8_lock_rect_params_t*>(raw_params);
            auto owner = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_SURFACE);
            if (!owner || p->level) return E_INVALIDARG;
            auto* object = static_cast<UmeshuIDirect3DSurface8*>(owner->ptr);
            UMESHU_D3DSURFACE_DESC8 desc{};
            HRESULT hr = object->lpVtbl->GetDesc(object, &desc);
            if (FAILED(hr)) return hr;
            d8::Rows rows{};
            uint32_t x, y;
            if (!d8::rectRows(*p, desc.Width, desc.Height, desc.Format, rows, x, y))
                return UMESHU_D3DERR_INVALIDCALL;
            RECT r{p->rect.left, p->rect.top, p->rect.right, p->rect.bottom};
            return d8::locks(*owner).begin(bridge_ctx, 0, *p, rows, counters,
                [&](void*& bits, d8::Rows& region) {
                    UMESHU_D3DLOCKED_RECT8 lr{};
                    auto result = object->lpVtbl->LockRect(object, &lr, p->has_rect ? &r : nullptr, p->flags);
                    bits = lr.pBits;
                    p->pitch = lr.Pitch;
                    region.pitch = lr.Pitch > 0 ? uint32_t(lr.Pitch) : 0;
                    return result;
                }, [](void* ptr, uint32_t) -> int32_t {
                    auto* surface = static_cast<UmeshuIDirect3DSurface8*>(ptr);
                    return surface->lpVtbl->UnlockRect(surface);
                });
        }

        case UMESHU_DXVK_OP_D3D8_SURF_UNLOCK_RECT: {
            auto* p = static_cast<umeshu_d3d8_unlock_rect_params_t*>(raw_params);
            auto owner = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_SURFACE);
            if (!owner || p->level) return E_INVALIDARG;
            return d8::locks(*owner).end(bridge_ctx, 0);
        }

        /* ---------- IDirect3DTexture8 ---------- */
        case UMESHU_DXVK_OP_D3D8_TEX_GET_LEVEL_COUNT: {
            auto* p = static_cast<umeshu_d3d8_u32_query_params_t*>(raw_params);
            auto t = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_TEXTURE);
            if (!t) return E_INVALIDARG;
            auto* tex = static_cast<UmeshuIDirect3DTexture8*>(t->ptr);
            p->out_value = tex->lpVtbl->GetLevelCount(tex);
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_TEX_GET_LEVEL_DESC: {
            auto* p = static_cast<umeshu_d3d8_surface_desc_params_t*>(raw_params);
            auto t = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_TEXTURE);
            if (!t) return E_INVALIDARG;
            auto* tex = static_cast<UmeshuIDirect3DTexture8*>(t->ptr);
            UMESHU_D3DSURFACE_DESC8 desc{};
            HRESULT hr = tex->lpVtbl->GetLevelDesc(tex, p->level, &desc);
            if (FAILED(hr)) return hr;
            fromNativeSurfaceDesc(desc, p->desc);
            return S_OK;
        }

        case UMESHU_DXVK_OP_D3D8_TEX_GET_SURFACE_LEVEL: {
            auto* p = static_cast<umeshu_d3d8_dev_get_object_params_t*>(raw_params);
            auto t = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_TEXTURE);
            if (!t) return E_INVALIDARG;
            auto* tex = static_cast<UmeshuIDirect3DTexture8*>(t->ptr);
            UmeshuIDirect3DSurface8* surf = nullptr;
            HRESULT hr = tex->lpVtbl->GetSurfaceLevel(tex, p->index, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_object = handles.insert(UMESHU_DXVK_KIND_D3D8_SURFACE, surf, releaseD3D8ComObject);
            return p->out_object ? S_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D8_TEX_LOCK_RECT: {
            auto* p = static_cast<umeshu_d3d8_lock_rect_params_t*>(raw_params);
            auto owner = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_TEXTURE);
            if (!owner) return E_INVALIDARG;
            auto* object = static_cast<UmeshuIDirect3DTexture8*>(owner->ptr);
            UMESHU_D3DSURFACE_DESC8 desc{};
            HRESULT hr = object->lpVtbl->GetLevelDesc(object, p->level, &desc);
            if (FAILED(hr)) return hr;
            d8::Rows rows{};
            uint32_t x, y;
            if (!d8::rectRows(*p, desc.Width, desc.Height, desc.Format, rows, x, y))
                return UMESHU_D3DERR_INVALIDCALL;
            RECT r{p->rect.left, p->rect.top, p->rect.right, p->rect.bottom};
            return d8::locks(*owner).begin(bridge_ctx, p->level, *p, rows, counters,
                [&](void*& bits, d8::Rows& region) {
                    UMESHU_D3DLOCKED_RECT8 lr{};
                    auto result = object->lpVtbl->LockRect(object, p->level, &lr, p->has_rect ? &r : nullptr, p->flags);
                    bits = lr.pBits;
                    p->pitch = lr.Pitch;
                    region.pitch = lr.Pitch > 0 ? uint32_t(lr.Pitch) : 0;
                    return result;
                }, [](void* ptr, uint32_t mip) -> int32_t {
                    auto* surface = static_cast<UmeshuIDirect3DTexture8*>(ptr);
                    return surface->lpVtbl->UnlockRect(surface, mip);
                });
        }

        case UMESHU_DXVK_OP_D3D8_TEX_UNLOCK_RECT: {
            auto* p = static_cast<umeshu_d3d8_unlock_rect_params_t*>(raw_params);
            auto owner = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D8_TEXTURE);
            if (!owner) return E_INVALIDARG;
            return d8::locks(*owner).end(bridge_ctx, p->level);
        }

        case UMESHU_DXVK_OP_D3D8_TEX_ADD_DIRTY_RECT: {
            auto* p = static_cast<umeshu_d3d8_tex_add_dirty_rect_params_t*>(raw_params);
            auto t = handles.lookup(p->texture, UMESHU_DXVK_KIND_D3D8_TEXTURE);
            if (!t) return E_INVALIDARG;
            RECT r{ p->rect.left, p->rect.top, p->rect.right, p->rect.bottom };
            auto* tex = static_cast<UmeshuIDirect3DTexture8*>(t->ptr);
            return tex->lpVtbl->AddDirtyRect(tex, p->has_rect ? &r : nullptr);
        }

        /* ---------- IDirect3DVertexBuffer8 & IDirect3DIndexBuffer8 ---------- */
        case UMESHU_DXVK_OP_D3D8_BUF_GET_DESC: {
            auto* p = static_cast<umeshu_d3d8_buffer_desc_params_t*>(raw_params);
            auto b = handles.lookup(p->buffer);
            if (!b) return E_INVALIDARG;
            if (b->kind == UMESHU_DXVK_KIND_D3D8_VERTEX_BUFFER) {
                auto* vb = static_cast<UmeshuIDirect3DVertexBuffer8*>(b->ptr);
                UMESHU_D3DVERTEXBUFFER_DESC8 desc{};
                HRESULT hr = vb->lpVtbl->GetDesc(vb, &desc);
                if (FAILED(hr)) return hr;
                p->desc = { desc.Format, desc.Type, desc.Usage, desc.Pool, desc.Size, desc.FVF };
                return S_OK;
            }
            if (b->kind == UMESHU_DXVK_KIND_D3D8_INDEX_BUFFER) {
                auto* ib = static_cast<UmeshuIDirect3DIndexBuffer8*>(b->ptr);
                UMESHU_D3DINDEXBUFFER_DESC8 desc{};
                HRESULT hr = ib->lpVtbl->GetDesc(ib, &desc);
                if (FAILED(hr)) return hr;
                p->desc = { desc.Format, desc.Type, desc.Usage, desc.Pool, desc.Size, 0u };
                return S_OK;
            }
            return E_INVALIDARG;
        }

        case UMESHU_DXVK_OP_D3D8_BUF_LOCK: {
            auto* p = static_cast<umeshu_d3d8_buf_lock_params_t*>(raw_params);
            auto obj = handles.lookup(p->buffer);
            if (!obj) return E_INVALIDARG;
            if (obj->kind == UMESHU_DXVK_KIND_D3D8_VERTEX_BUFFER)
                return lockBuffer<UmeshuIDirect3DVertexBuffer8, UMESHU_D3DVERTEXBUFFER_DESC8>(obj, *p, bridge_ctx, counters);
            if (obj->kind == UMESHU_DXVK_KIND_D3D8_INDEX_BUFFER)
                return lockBuffer<UmeshuIDirect3DIndexBuffer8, UMESHU_D3DINDEXBUFFER_DESC8>(obj, *p, bridge_ctx, counters);
            return E_INVALIDARG;
        }

        case UMESHU_DXVK_OP_D3D8_BUF_UNLOCK: {
            auto* p = static_cast<umeshu_d3d8_buf_unlock_params_t*>(raw_params);
            auto obj = handles.lookup(p->buffer);
            if (!obj || (obj->kind != UMESHU_DXVK_KIND_D3D8_VERTEX_BUFFER &&
                         obj->kind != UMESHU_DXVK_KIND_D3D8_INDEX_BUFFER)) return E_INVALIDARG;
            return d8::locks(*obj).end(bridge_ctx, 0);
        }

        default:
            return E_NOTIMPL;
    }
}

} // namespace umeshu::dxvk_native
