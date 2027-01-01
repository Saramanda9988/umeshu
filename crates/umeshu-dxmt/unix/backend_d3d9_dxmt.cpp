#include "d3d9_common.hpp"
#include "backend_iface.hpp"
#include "surface_dc.hpp"
#include "present.hpp"
#include "umeshu_dxmt_d3d9_abi.h"
#include "umeshu_dxmt_d3d9_defs.h"

#include "d3d_fixed_function.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace umeshu::dxmt_native {

namespace {

using PfnDirect3DCreate9   = UmeshuIDirect3D9* (*)(UINT);
using PfnDirect3DCreate9Ex = HRESULT (*)(UINT, UmeshuIDirect3D9Ex**);

struct D3D9DxmtRuntime {
    std::mutex mutex;
    std::unordered_map<D3D9LockKey, ActiveD3D9Lock, D3D9LockKeyHash> active_locks;
};

D3D9DxmtRuntime& d3d9Runtime() {
    static D3D9DxmtRuntime rt;
    return rt;
}

void releaseComD3D9(void* ptr) {
    if (!ptr) return;
    auto* unk = static_cast<UmeshuIUnknown*>(ptr);
    unk->lpVtbl->Release(unk);
}

D3D9LockKey d3d9LockKey(umeshu_dxmt_handle_t obj, uint32_t level) {
    return D3D9LockKey{obj, level};
}

void toNativePresentParams(const umeshu_d3d9_present_params_t& in, UMESHU_D3DPRESENT_PARAMETERS& out) {
    std::memset(&out, 0, sizeof(out));
    out.BackBufferWidth = in.back_buffer_width;
    out.BackBufferHeight = in.back_buffer_height;
    out.BackBufferFormat = in.back_buffer_format;
    out.BackBufferCount = in.back_buffer_count;
    out.MultiSampleType = in.multi_sample_type;
    out.MultiSampleQuality = in.multi_sample_quality;
    out.SwapEffect = in.swap_effect;
    out.hDeviceWindow = reinterpret_cast<HWND>(static_cast<uintptr_t>(in.device_window));
    out.Windowed = in.windowed ? TRUE : FALSE;
    out.EnableAutoDepthStencil = in.enable_auto_depth_stencil ? TRUE : FALSE;
    out.AutoDepthStencilFormat = in.auto_depth_stencil_format;
    out.Flags = in.flags;
    out.FullScreen_RefreshRateInHz = in.fullscreen_refresh_rate_hz;
    out.PresentationInterval = in.presentation_interval;
}

void fromNativePresentParams(const UMESHU_D3DPRESENT_PARAMETERS& in, umeshu_d3d9_present_params_t& out) {
    const uint32_t cw = out.client_width;
    const uint32_t ch = out.client_height;
    std::memset(&out, 0, sizeof(out));
    out.back_buffer_width = in.BackBufferWidth;
    out.back_buffer_height = in.BackBufferHeight;
    out.back_buffer_format = in.BackBufferFormat;
    out.back_buffer_count = in.BackBufferCount;
    out.multi_sample_type = in.MultiSampleType;
    out.multi_sample_quality = in.MultiSampleQuality;
    out.swap_effect = in.SwapEffect;
    out.windowed = in.Windowed ? 1u : 0u;
    out.device_window = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(in.hDeviceWindow));
    out.enable_auto_depth_stencil = in.EnableAutoDepthStencil ? 1u : 0u;
    out.auto_depth_stencil_format = in.AutoDepthStencilFormat;
    out.flags = in.Flags;
    out.fullscreen_refresh_rate_hz = in.FullScreen_RefreshRateInHz;
    out.presentation_interval = in.PresentationInterval;
    out.client_width = cw;
    out.client_height = ch;
}

void toNativeDisplayModeEx(const umeshu_d3d9_display_mode_ex_t& in, UMESHU_D3DDISPLAYMODEEX& out) {
    out.Size = sizeof(UMESHU_D3DDISPLAYMODEEX);
    out.Width = in.width;
    out.Height = in.height;
    out.RefreshRate = in.refresh_rate;
    out.Format = in.format;
    out.ScanLineOrdering = in.scan_line_ordering;
}

void toNativeRect(const umeshu_d3d9_rect_t& in, RECT& out) {
    out.left = in.left;
    out.top = in.top;
    out.right = in.right;
    out.bottom = in.bottom;
}

void fromNativeSurfaceDesc(const UMESHU_D3DSURFACE_DESC& in, umeshu_d3d9_surface_desc_t& out) {
    out.format = in.Format;
    out.type = in.Type;
    out.usage = in.Usage;
    out.pool = in.Pool;
    out.multi_sample_type = in.MultiSampleType;
    out.multi_sample_quality = in.MultiSampleQuality;
    out.width = in.Width;
    out.height = in.Height;
}

void hintPresentWindowSize(uint64_t focus_window, const umeshu_d3d9_present_params_t& pp) {
    const uint64_t hwnd = pp.device_window ? pp.device_window : focus_window;
    const uint32_t w = pp.client_width ? pp.client_width : pp.back_buffer_width;
    const uint32_t h = pp.client_height ? pp.client_height : pp.back_buffer_height;
    if (hwnd && w && h) {
        registerWindowSizeHint(hwnd, w, h);
    }
}

} // namespace

int32_t dispatchD3D9Dxmt(
    const DxmtFactories& factories,
    uint32_t opcode,
    void* raw_params,
    HandleTable& handles,
    BackendCounters& counters,
    const umeshu::guest::BridgeContext& ctx) {
    D3D9DxmtRuntime& rt = d3d9Runtime();

    switch (opcode) {
        case UMESHU_DXMT_OP_D3D9_CREATE: {
            auto* p = static_cast<umeshu_d3d9_create_params_t*>(raw_params);
            void* obj = nullptr;
            if (p->is_ex) {
                UmeshuIDirect3D9Ex* ex = nullptr;
                HRESULT hr = reinterpret_cast<PfnDirect3DCreate9Ex>(factories.create9ex)(p->sdk_version, &ex);
                if (FAILED(hr) || !ex) return FAILED(hr) ? hr : E_FAIL;
                obj = ex;
            } else {
                UmeshuIDirect3D9* d3d = reinterpret_cast<PfnDirect3DCreate9>(factories.create9)(p->sdk_version);
                if (!d3d) return E_FAIL;
                obj = d3d;
            }
            p->out_d3d9 = handles.insert(UMESHU_DXMT_KIND_D3D9_INTERFACE, obj, releaseComD3D9);
            return p->out_d3d9 ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_COUNT: {
            auto* p = static_cast<umeshu_d3d9_adapter_count_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            p->out_count = d3d->lpVtbl->GetAdapterCount(d3d);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_IDENTIFIER: {
            auto* p = static_cast<umeshu_d3d9_adapter_identifier_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            UMESHU_D3DADAPTER_IDENTIFIER9 id{};
            HRESULT hr = d3d->lpVtbl->GetAdapterIdentifier(d3d, p->adapter, p->flags, &id);
            if (FAILED(hr)) return hr;
            std::memset(&p->identifier, 0, sizeof(p->identifier));
            std::memcpy(p->identifier.driver, id.Driver, sizeof(p->identifier.driver));
            std::memcpy(p->identifier.description, id.Description, sizeof(p->identifier.description));
            std::memcpy(p->identifier.device_name, id.DeviceName, sizeof(p->identifier.device_name));
            p->identifier.driver_version_low = id.DriverVersion.u.LowPart;
            p->identifier.driver_version_high = id.DriverVersion.u.HighPart;
            p->identifier.vendor_id = id.VendorId;
            p->identifier.device_id = id.DeviceId;
            p->identifier.sub_sys_id = id.SubSysId;
            p->identifier.revision = id.Revision;
            p->identifier.guid_data1 = id.DeviceIdentifier.Data1;
            p->identifier.guid_data2 = id.DeviceIdentifier.Data2;
            p->identifier.guid_data3 = id.DeviceIdentifier.Data3;
            std::memcpy(p->identifier.guid_data4, id.DeviceIdentifier.Data4, 8);
            p->identifier.whql_level = id.WHQLLevel;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MODE_COUNT: {
            auto* p = static_cast<umeshu_d3d9_adapter_mode_count_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            p->out_count = d3d->lpVtbl->GetAdapterModeCount(d3d, p->adapter, p->format);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_ENUM_ADAPTER_MODES: {
            auto* p = static_cast<umeshu_d3d9_enum_adapter_modes_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            UMESHU_D3DDISPLAYMODE mode{};
            HRESULT hr = d3d->lpVtbl->EnumAdapterModes(d3d, p->adapter, p->format, p->mode_index, &mode);
            if (FAILED(hr)) return hr;
            p->out_mode.width = mode.Width;
            p->out_mode.height = mode.Height;
            p->out_mode.refresh_rate = mode.RefreshRate;
            p->out_mode.format = mode.Format;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_DISPLAY_MODE: {
            auto* p = static_cast<umeshu_d3d9_adapter_display_mode_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            UMESHU_D3DDISPLAYMODE mode{};
            HRESULT hr = d3d->lpVtbl->GetAdapterDisplayMode(d3d, p->adapter, &mode);
            if (FAILED(hr)) return hr;
            p->out_mode.width = mode.Width;
            p->out_mode.height = mode.Height;
            p->out_mode.refresh_rate = mode.RefreshRate;
            p->out_mode.format = mode.Format;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_TYPE: {
            auto* p = static_cast<umeshu_d3d9_check_device_type_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            return d3d->lpVtbl->CheckDeviceType(
                d3d, p->adapter, p->dev_type, p->adapter_format, p->back_buffer_format, p->windowed ? TRUE : FALSE);
        }

        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT: {
            auto* p = static_cast<umeshu_d3d9_check_device_format_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            return d3d->lpVtbl->CheckDeviceFormat(
                d3d, p->adapter, p->dev_type, p->adapter_format, p->usage, p->rtype, p->check_format);
        }

        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_MULTISAMPLE: {
            auto* p = static_cast<umeshu_d3d9_check_multisample_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            DWORD q = 0;
            HRESULT hr = d3d->lpVtbl->CheckDeviceMultiSampleType(
                d3d, p->adapter, p->dev_type, p->surface_format, p->windowed ? TRUE : FALSE, p->multi_sample_type, &q);
            p->out_quality_levels = q;
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_CHECK_DEPTH_STENCIL_MATCH: {
            auto* p = static_cast<umeshu_d3d9_check_ds_match_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            return d3d->lpVtbl->CheckDepthStencilMatch(
                d3d, p->adapter, p->dev_type, p->adapter_format, p->rt_format, p->ds_format);
        }

        case UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT_CONV: {
            auto* p = static_cast<umeshu_d3d9_check_format_conv_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            return d3d->lpVtbl->CheckDeviceFormatConversion(
                d3d, p->adapter, p->dev_type, p->source_format, p->target_format);
        }

        case UMESHU_DXMT_OP_D3D9_GET_DEVICE_CAPS: {
            auto* p = static_cast<umeshu_d3d9_get_caps_params_t*>(raw_params);
            auto o = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            UMESHU_D3DCAPS9 caps{};
            HRESULT hr = d3d->lpVtbl->GetDeviceCaps(d3d, p->adapter, p->dev_type, &caps);
            if (FAILED(hr)) return hr;
            std::memcpy(&p->out_caps, &caps, sizeof(caps));
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MONITOR: {
            auto* p = static_cast<umeshu_d3d9_get_monitor_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            HMONITOR mon = d3d->lpVtbl->GetAdapterMonitor(d3d, p->adapter);
            p->out_monitor = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(mon));
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_CREATE_DEVICE: {
            auto* p = static_cast<umeshu_d3d9_create_device_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXMT_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            hintPresentWindowSize(p->focus_window, p->present_params);
            UMESHU_D3DPRESENT_PARAMETERS pp{};
            toNativePresentParams(p->present_params, pp);
            void* dev_obj = nullptr;
            HRESULT hr = UMESHU_D3DERR_INVALIDCALL;
            if (p->is_ex) {
                auto* d3d9ex = static_cast<UmeshuIDirect3D9Ex*>(o->ptr);
                UMESHU_D3DDISPLAYMODEEX dm{};
                if (p->has_fullscreen_mode) toNativeDisplayModeEx(p->fullscreen_mode, dm);
                UmeshuIDirect3DDevice9Ex* dev_ex = nullptr;
                hr = d3d9ex->lpVtbl->CreateDeviceEx(
                    d3d9ex, p->adapter, p->dev_type,
                    reinterpret_cast<HWND>(static_cast<uintptr_t>(p->focus_window)),
                    p->behavior_flags, &pp, p->has_fullscreen_mode ? &dm : nullptr, &dev_ex);
                dev_obj = dev_ex;
            } else {
                auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
                UmeshuIDirect3DDevice9* dev = nullptr;
                hr = d3d->lpVtbl->CreateDevice(
                    d3d, p->adapter, p->dev_type,
                    reinterpret_cast<HWND>(static_cast<uintptr_t>(p->focus_window)),
                    p->behavior_flags, &pp, &dev);
                dev_obj = dev;
            }
            if (FAILED(hr) || !dev_obj) return FAILED(hr) ? hr : E_FAIL;
            fromNativePresentParams(pp, p->present_params);
            p->out_device = handles.insert(UMESHU_DXMT_KIND_D3D9_DEVICE, dev_obj, releaseComD3D9);
            return p->out_device ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        /* ---------- IDirect3DDevice9 / Ex ---------- */

        case UMESHU_DXMT_OP_D3D9_DEV_TEST_COOPERATIVE_LEVEL: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->TestCooperativeLevel(dev);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_AVAIL_TEX_MEM: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            p->out_value = dev->lpVtbl->GetAvailableTextureMem(dev);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_DIRECT3D: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3D9* d3d = nullptr;
            HRESULT hr = dev->lpVtbl->GetDirect3D(dev, &d3d);
            if (FAILED(hr) || !d3d) return hr;
            p->out_handle = handles.insert(UMESHU_DXMT_KIND_D3D9_INTERFACE, d3d, releaseComD3D9);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_DEVICE_CAPS: {
            auto* p = static_cast<umeshu_d3d9_get_caps_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DCAPS9 caps{};
            HRESULT hr = dev->lpVtbl->GetDeviceCaps(dev, &caps);
            if (FAILED(hr)) return hr;
            std::memcpy(&p->out_caps, &caps, sizeof(caps));
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CLIP_STATE: {
            auto* p = static_cast<umeshu_d3d_clip_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            return nativeClipState<UMESHU_D3DCLIPSTATUS9>(static_cast<UmeshuIDirect3DDevice9*>(d->ptr), *p);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE: {
            auto* p = static_cast<umeshu_d3d_color_params_t*>(raw_params);
            if ((p->op == UMESHU_GET_GAMMA || p->op == UMESHU_SET_GAMMA) && p->index)
                return UMESHU_D3DERR_INVALIDCALL;
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            return nativeColorState<UmeshuIDirect3DDevice9, UMESHU_D3DGAMMARAMP>(static_cast<UmeshuIDirect3DDevice9*>(d->ptr), *p);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_RASTER_STATUS:
        case UMESHU_DXMT_OP_D3D9_SC_GET_RASTER_STATUS:
        case UMESHU_DXMT_OP_D3D9_DEV_WAIT_VBLANK: {
            auto* p = static_cast<umeshu_d3d9_raster_params_t*>(raw_params);
            UMESHU_D3DDISPLAYMODE mode{};
            HRESULT hr;
            if (opcode == UMESHU_DXMT_OP_D3D9_SC_GET_RASTER_STATUS) {
                auto s = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN);
                if (!s) return UMESHU_D3DERR_INVALIDCALL;
                auto* sc = static_cast<UmeshuIDirect3DSwapChain9*>(s->ptr);
                hr = sc->lpVtbl->GetDisplayMode(sc, &mode);
            } else {
                auto d = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_DEVICE);
                if (!d) return UMESHU_D3DERR_INVALIDCALL;
                auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
                hr = dev->lpVtbl->GetDisplayMode(dev, p->swapchain_index, &mode);
            }
            if (FAILED(hr)) return hr;
            return rasterStatus(*p, mode.Height, mode.RefreshRate, opcode == UMESHU_DXMT_OP_D3D9_DEV_WAIT_VBLANK);
        }

        case UMESHU_DXMT_OP_D3D9_SC_GET_FRONT_BUFFER:
        case UMESHU_DXMT_OP_D3D9_DEV_GET_FRONT_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_front_buffer_params_t*>(raw_params);
            auto dst = handles.lookup(p->destination, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!dst) return UMESHU_D3DERR_INVALIDCALL;
            auto* surf = static_cast<UmeshuIDirect3DSurface9*>(dst->ptr);
            if (opcode == UMESHU_DXMT_OP_D3D9_SC_GET_FRONT_BUFFER) {
                auto s = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN);
                if (!s) return UMESHU_D3DERR_INVALIDCALL;
                auto* sc = static_cast<UmeshuIDirect3DSwapChain9*>(s->ptr);
                return sc->lpVtbl->GetFrontBufferData(sc, surf);
            }
            auto d = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->GetFrontBufferData(dev, p->swapchain_index, surf);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_DISPLAY_MODE: {
            auto* p = static_cast<umeshu_d3d9_dev_display_mode_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DDISPLAYMODE mode{};
            HRESULT hr = dev->lpVtbl->GetDisplayMode(dev, p->swapchain_index, &mode);
            if (FAILED(hr)) return hr;
            p->out_mode.width = mode.Width;
            p->out_mode.height = mode.Height;
            p->out_mode.refresh_rate = mode.RefreshRate;
            p->out_mode.format = mode.Format;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_CREATION_PARAMS: {
            auto* p = static_cast<umeshu_d3d9_dev_creation_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DDEVICE_CREATION_PARAMETERS cp{};
            HRESULT hr = dev->lpVtbl->GetCreationParameters(dev, &cp);
            if (FAILED(hr)) return hr;
            p->adapter_ordinal = cp.AdapterOrdinal;
            p->device_type = cp.DeviceType;
            p->focus_window = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cp.hFocusWindow));
            p->behavior_flags = cp.BehaviorFlags;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_RESET: {
            auto* p = static_cast<umeshu_d3d9_dev_reset_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            hintPresentWindowSize(0, p->present_params);
            UMESHU_D3DPRESENT_PARAMETERS pp{};
            toNativePresentParams(p->present_params, pp);
            HRESULT hr = UMESHU_D3DERR_INVALIDCALL;
            if (p->is_ex) {
                auto* dev_ex = static_cast<UmeshuIDirect3DDevice9Ex*>(d->ptr);
                UMESHU_D3DDISPLAYMODEEX dm{};
                if (p->has_fullscreen_mode) toNativeDisplayModeEx(p->fullscreen_mode, dm);
                hr = dev_ex->lpVtbl->ResetEx(dev_ex, &pp, p->has_fullscreen_mode ? &dm : nullptr);
            } else {
                auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
                hr = dev->lpVtbl->Reset(dev, &pp);
            }
            if (SUCCEEDED(hr)) {
                fromNativePresentParams(pp, p->present_params);
            }
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_PRESENT: {
            auto* p = static_cast<umeshu_d3d9_present_call_params_t*>(raw_params);
            NativeDirtyRegion region;
            const RGNDATA* dirty = region.pack(p->dirty);
            auto d = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            RECT sr{}, dr{};
            if (p->has_src_rect) toNativeRect(p->src_rect, sr);
            if (p->has_dst_rect) toNativeRect(p->dst_rect, dr);
            HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(p->dest_window_override));
            HRESULT hr = UMESHU_D3DERR_INVALIDCALL;
            if (p->is_ex) {
                auto* dev_ex = static_cast<UmeshuIDirect3DDevice9Ex*>(d->ptr);
                hr = dev_ex->lpVtbl->PresentEx(
                    dev_ex, p->has_src_rect ? &sr : nullptr, p->has_dst_rect ? &dr : nullptr,
                    hwnd, dirty, p->flags);
            } else {
                auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
                hr = dev->lpVtbl->Present(
                    dev, p->has_src_rect ? &sr : nullptr, p->has_dst_rect ? &dr : nullptr,
                    hwnd, dirty);
            }
            if (SUCCEEDED(hr)) {
                counters.present.fetch_add(1, std::memory_order_relaxed);
            }
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_BACK_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_get_back_buffer_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->GetBackBuffer(dev, p->swapchain_index, p->back_buffer_index, p->back_buffer_type, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXMT_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_ADD_SWAPCHAIN: {
            auto* p = static_cast<umeshu_d3d9_create_swapchain_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            hintPresentWindowSize(0, p->present_params);
            UMESHU_D3DPRESENT_PARAMETERS pp{};
            toNativePresentParams(p->present_params, pp);
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSwapChain9* sc = nullptr;
            HRESULT hr = dev->lpVtbl->CreateAdditionalSwapChain(dev, &pp, &sc);
            if (FAILED(hr) || !sc) return hr;
            fromNativePresentParams(pp, p->present_params);
            p->out_swapchain = handles.insert(UMESHU_DXMT_KIND_D3D9_SWAPCHAIN, sc, releaseComD3D9);
            return p->out_swapchain ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_SWAPCHAIN: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSwapChain9* sc = nullptr;
            HRESULT hr = dev->lpVtbl->GetSwapChain(dev, p->index, &sc);
            if (FAILED(hr) || !sc) return hr;
            p->out_handle = handles.insert(UMESHU_DXMT_KIND_D3D9_SWAPCHAIN, sc, releaseComD3D9);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_NUM_SWAPCHAINS: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            p->out_value = dev->lpVtbl->GetNumberOfSwapChains(dev);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_BEGIN_SCENE: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->BeginScene(dev);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_END_SCENE: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->EndScene(dev);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CLEAR: {
            auto* p = static_cast<umeshu_d3d9_clear_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            const UMESHU_D3DRECT* rects = nullptr;
            if (p->count > 0) {
                if (!p->rects_ptr) return UMESHU_D3DERR_INVALIDCALL;
                const umeshu_d3d9_rect_t* decoded = nullptr;
                if (!umeshu::guest::decodeGuestArrayConst(ctx, p->rects_ptr, p->count, &decoded)) {
                    return UMESHU_D3DERR_INVALIDCALL;
                }
                static_assert(sizeof(UMESHU_D3DRECT) == sizeof(umeshu_d3d9_rect_t));
                rects = reinterpret_cast<const UMESHU_D3DRECT*>(decoded);
            }
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->Clear(dev, p->count, rects, p->flags, p->color, p->z, p->stencil);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_TRANSFORM: {
            auto* p = static_cast<umeshu_d3d9_transform_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DMATRIX mat{};
            std::memcpy(&mat, p->matrix.m, sizeof(mat));
            return dev->lpVtbl->SetTransform(dev, p->state, &mat);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_TRANSFORM: {
            auto* p = static_cast<umeshu_d3d9_transform_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DMATRIX mat{};
            HRESULT hr = dev->lpVtbl->GetTransform(dev, p->state, &mat);
            if (SUCCEEDED(hr)) std::memcpy(p->matrix.m, &mat, sizeof(mat));
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VIEWPORT: {
            auto* p = static_cast<umeshu_d3d9_viewport_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DVIEWPORT9 vp{p->viewport.x, p->viewport.y, p->viewport.width, p->viewport.height, p->viewport.min_z, p->viewport.max_z};
            return dev->lpVtbl->SetViewport(dev, &vp);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_VIEWPORT: {
            auto* p = static_cast<umeshu_d3d9_viewport_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DVIEWPORT9 vp{};
            HRESULT hr = dev->lpVtbl->GetViewport(dev, &vp);
            if (SUCCEEDED(hr)) {
                p->viewport.x = vp.X;
                p->viewport.y = vp.Y;
                p->viewport.width = vp.Width;
                p->viewport.height = vp.Height;
                p->viewport.min_z = vp.MinZ;
                p->viewport.max_z = vp.MaxZ;
            }
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_MATERIAL:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_MATERIAL: {
            auto* p = static_cast<umeshu_d3d9_material_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DMATERIAL9 mat{};
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_MATERIAL) {
                HRESULT hr = dev->lpVtbl->GetMaterial(dev, &mat);
                if (SUCCEEDED(hr)) std::memcpy(&p->material, &mat, sizeof(mat));
                return hr;
            }
            std::memcpy(&mat, &p->material, sizeof(mat));
            return dev->lpVtbl->SetMaterial(dev, &mat);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_LIGHT: {
            auto* p = static_cast<umeshu_d3d9_light_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DLIGHT9 light{};
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT) {
                HRESULT hr = dev->lpVtbl->GetLight(dev, p->index, &light);
                if (SUCCEEDED(hr)) std::memcpy(&p->light, &light, sizeof(light));
                return hr;
            }
            std::memcpy(&light, &p->light, sizeof(light));
            return dev->lpVtbl->SetLight(dev, p->index, &light);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT_ENABLE:
        case UMESHU_DXMT_OP_D3D9_DEV_LIGHT_ENABLE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT_ENABLE) {
                BOOL enabled = FALSE;
                HRESULT hr = dev->lpVtbl->GetLightEnable(dev, p->index, &enabled);
                p->value = enabled;
                return hr;
            }
            return dev->lpVtbl->LightEnable(dev, p->index, p->value ? TRUE : FALSE);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetRenderState(dev, p->key, p->value);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            DWORD val = 0;
            HRESULT hr = dev->lpVtbl->GetRenderState(dev, p->key, &val);
            if (SUCCEEDED(hr)) p->value = val;
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d9_state_block_create_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DStateBlock9* sb = nullptr;
            HRESULT hr = dev->lpVtbl->CreateStateBlock(dev, p->sb_type, &sb);
            if (FAILED(hr) || !sb) return hr;
            p->out_state_block = handles.insert(UMESHU_DXMT_KIND_D3D9_STATE_BLOCK, sb, releaseComD3D9);
            return p->out_state_block ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_BEGIN_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->BeginStateBlock(dev);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_END_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d9_state_block_create_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DStateBlock9* sb = nullptr;
            HRESULT hr = dev->lpVtbl->EndStateBlock(dev, &sb);
            if (FAILED(hr) || !sb) return hr;
            p->out_state_block = handles.insert(UMESHU_DXMT_KIND_D3D9_STATE_BLOCK, sb, releaseComD3D9);
            return p->out_state_block ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_set_texture_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto t = p->texture ? handles.lookup(p->texture, UMESHU_DXMT_KIND_D3D9_TEXTURE) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetTexture(dev, p->stage, t ? static_cast<UmeshuIDirect3DBaseTexture9*>(t->ptr) : nullptr);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_set_texture_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DBaseTexture9* tex = nullptr;
            HRESULT hr = dev->lpVtbl->GetTexture(dev, p->stage, &tex);
            if (FAILED(hr)) return hr;
            p->texture = tex ? handles.insert(UMESHU_DXMT_KIND_D3D9_TEXTURE, tex, releaseComD3D9) : UMESHU_DXMT_HANDLE_INVALID;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_TEX_STAGE_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_TEX_STAGE_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_TEX_STAGE_STATE)
                return dev->lpVtbl->GetTextureStageState(dev, p->index, p->key, &p->value);
            return dev->lpVtbl->SetTextureStageState(dev, p->index, p->key, p->value);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_SAMPLER_STATE:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_SAMPLER_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            if (!p->key || p->key > 13) return UMESHU_D3DERR_INVALIDCALL;
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_SAMPLER_STATE)
                return dev->lpVtbl->GetSamplerState(dev, p->index, p->key, &p->value);
            return dev->lpVtbl->SetSamplerState(dev, p->index, p->key, p->value);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_SCISSOR_RECT:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_SCISSOR_RECT: {
            auto* p = static_cast<umeshu_d3d9_scissor_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            RECT r{};
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_SCISSOR_RECT) {
                HRESULT hr = dev->lpVtbl->GetScissorRect(dev, &r);
                if (SUCCEEDED(hr)) std::memcpy(&p->rect, &r, sizeof(r));
                return hr;
            }
            toNativeRect(p->rect, r);
            return dev->lpVtbl->SetScissorRect(dev, &r);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_create_texture_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DTexture9* tex = nullptr;
            HRESULT hr = dev->lpVtbl->CreateTexture(
                dev, p->width, p->height, p->levels, p->usage, p->format, p->pool, &tex, nullptr);
            if (FAILED(hr) || !tex) return hr;
            p->out_texture = handles.insert(UMESHU_DXMT_KIND_D3D9_TEXTURE, tex, releaseComD3D9);
            return p->out_texture ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_create_buffer_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DVertexBuffer9* vb = nullptr;
            HRESULT hr = dev->lpVtbl->CreateVertexBuffer(
                dev, p->length, p->usage, p->fvf_or_format, p->pool, &vb, nullptr);
            if (FAILED(hr) || !vb) return hr;
            p->out_buffer = handles.insert(UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER, vb, releaseComD3D9);
            return p->out_buffer ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_INDEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_create_buffer_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DIndexBuffer9* ib = nullptr;
            HRESULT hr = dev->lpVtbl->CreateIndexBuffer(
                dev, p->length, p->usage, p->fvf_or_format, p->pool, &ib, nullptr);
            if (FAILED(hr) || !ib) return hr;
            p->out_buffer = handles.insert(UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER, ib, releaseComD3D9);
            return p->out_buffer ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d9_create_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->CreateRenderTarget(
                dev, p->width, p->height, p->format, p->multi_sample_type, p->multi_sample_quality,
                p->pool_or_flag ? TRUE : FALSE, &surf, nullptr);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXMT_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d9_create_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->CreateDepthStencilSurface(
                dev, p->width, p->height, p->format, p->multi_sample_type, p->multi_sample_quality,
                p->pool_or_flag ? TRUE : FALSE, &surf, nullptr);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXMT_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_OFFSCREEN_SURFACE: {
            auto* p = static_cast<umeshu_d3d9_create_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->CreateOffscreenPlainSurface(
                dev, p->width, p->height, p->format, p->pool_or_flag, &surf, nullptr);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXMT_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_UPDATE_SURFACE: {
            auto* p = static_cast<umeshu_d3d9_update_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            auto src = handles.lookup(p->src_surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
            auto dst = handles.lookup(p->dst_surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!d || !src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            RECT sr{};
            POINT dp{p->dst_point.x, p->dst_point.y};
            if (p->has_src_rect) toNativeRect(p->src_rect, sr);
            return dev->lpVtbl->UpdateSurface(
                dev, static_cast<UmeshuIDirect3DSurface9*>(src->ptr),
                p->has_src_rect ? &sr : nullptr,
                static_cast<UmeshuIDirect3DSurface9*>(dst->ptr),
                p->has_dst_point ? &dp : nullptr);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_UPDATE_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_two_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            auto src = handles.lookup(p->src, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            auto dst = handles.lookup(p->dst, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!d || !src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->UpdateTexture(
                dev, static_cast<UmeshuIDirect3DBaseTexture9*>(src->ptr),
                static_cast<UmeshuIDirect3DBaseTexture9*>(dst->ptr));
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_RT_DATA: {
            auto* p = static_cast<umeshu_d3d9_two_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            auto src = handles.lookup(p->src, UMESHU_DXMT_KIND_D3D9_SURFACE);
            auto dst = handles.lookup(p->dst, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!d || !src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->GetRenderTargetData(
                dev, static_cast<UmeshuIDirect3DSurface9*>(src->ptr),
                static_cast<UmeshuIDirect3DSurface9*>(dst->ptr));
        }

        case UMESHU_DXMT_OP_D3D9_DEV_STRETCH_RECT: {
            auto* p = static_cast<umeshu_d3d9_stretch_rect_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            auto src = handles.lookup(p->src_surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
            auto dst = handles.lookup(p->dst_surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!d || !src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            RECT sr{}, dr{};
            if (p->has_src_rect) toNativeRect(p->src_rect, sr);
            if (p->has_dst_rect) toNativeRect(p->dst_rect, dr);
            return dev->lpVtbl->StretchRect(
                dev, static_cast<UmeshuIDirect3DSurface9*>(src->ptr), p->has_src_rect ? &sr : nullptr,
                static_cast<UmeshuIDirect3DSurface9*>(dst->ptr), p->has_dst_rect ? &dr : nullptr, p->filter);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_COLOR_FILL: {
            auto* p = static_cast<umeshu_d3d9_color_fill_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            auto surf = handles.lookup(p->surface, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!d || !surf) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            RECT r{};
            if (p->has_rect) toNativeRect(p->rect, r);
            return dev->lpVtbl->ColorFill(
                dev, static_cast<UmeshuIDirect3DSurface9*>(surf->ptr), p->has_rect ? &r : nullptr, p->color);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d9_set_target_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto s = p->surface ? handles.lookup(p->surface, UMESHU_DXMT_KIND_D3D9_SURFACE) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetRenderTarget(dev, p->index, s ? static_cast<UmeshuIDirect3DSurface9*>(s->ptr) : nullptr);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->GetRenderTarget(dev, p->index, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_handle = handles.insert(UMESHU_DXMT_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d9_set_target_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto s = p->surface ? handles.lookup(p->surface, UMESHU_DXMT_KIND_D3D9_SURFACE) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetDepthStencilSurface(dev, s ? static_cast<UmeshuIDirect3DSurface9*>(s->ptr) : nullptr);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->GetDepthStencilSurface(dev, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_handle = handles.insert(UMESHU_DXMT_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_DECL: {
            auto* p = static_cast<umeshu_d3d9_create_vertex_decl_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d || !p->elements_ptr || p->num_elements == 0) return UMESHU_D3DERR_INVALIDCALL;
            const umeshu_d3d9_vertex_element_t* decoded = nullptr;
            if (!umeshu::guest::decodeGuestArrayConst(ctx, p->elements_ptr, p->num_elements, &decoded) ||
                !umeshu::guest::validateD3D9VertexElements(decoded, p->num_elements)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            static_assert(sizeof(UMESHU_D3DVERTEXELEMENT9) == sizeof(umeshu_d3d9_vertex_element_t));
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            const auto* elems = reinterpret_cast<const UMESHU_D3DVERTEXELEMENT9*>(decoded);
            UmeshuIDirect3DVertexDeclaration9* decl = nullptr;
            HRESULT hr = dev->lpVtbl->CreateVertexDeclaration(dev, elems, &decl);
            if (FAILED(hr) || !decl) return hr;
            p->out_decl = handles.insert(UMESHU_DXMT_KIND_D3D9_VERTEX_DECL, decl, releaseComD3D9);
            return p->out_decl ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VERTEX_DECL: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto decl = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_VERTEX_DECL) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetVertexDeclaration(
                dev, decl ? static_cast<UmeshuIDirect3DVertexDeclaration9*>(decl->ptr) : nullptr);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_FVF: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            DWORD value = 0;
            HRESULT hr = dev->lpVtbl->GetFVF(dev, &value);
            if (SUCCEEDED(hr)) p->out_value = value;
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_FVF: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetFVF(dev, p->in_value);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_VS: {
            auto* p = static_cast<umeshu_d3d9_create_shader_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d || !p->bytecode_ptr || p->bytecode_dwords == 0) return UMESHU_D3DERR_INVALIDCALL;
            const uint32_t* words = nullptr;
            if (!umeshu::guest::decodeGuestArrayConst(ctx, p->bytecode_ptr, p->bytecode_dwords, &words) ||
                !umeshu::guest::validateD3D9ShaderBytecode(words, p->bytecode_dwords)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DVertexShader9* vs = nullptr;
            HRESULT hr = dev->lpVtbl->CreateVertexShader(dev, reinterpret_cast<const DWORD*>(words), &vs);
            if (FAILED(hr) || !vs) return hr;
            p->out_shader = handles.insert(UMESHU_DXMT_KIND_D3D9_VERTEX_SHADER, vs, releaseComD3D9);
            return p->out_shader ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto sh = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_VERTEX_SHADER) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetVertexShader(
                dev, sh ? static_cast<UmeshuIDirect3DVertexShader9*>(sh->ptr) : nullptr);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_F: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            if (p->count == 0) return UMESHU_D3D_OK;
            uint64_t bytes = 0;
            const void* data_host = nullptr;
            if (!umeshu::guest::checkedMulU64(p->count, 16u, &bytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->data_ptr, bytes, &data_host)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetVertexShaderConstantF(
                dev, p->start_register, static_cast<const FLOAT*>(data_host), p->count);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_I: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            if (p->count == 0) return UMESHU_D3D_OK;
            uint64_t bytes = 0;
            const void* data_host = nullptr;
            if (!umeshu::guest::checkedMulU64(p->count, 16u, &bytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->data_ptr, bytes, &data_host)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetVertexShaderConstantI(
                dev, p->start_register, static_cast<const int*>(data_host), p->count);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_B: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            if (p->count == 0) return UMESHU_D3D_OK;
            uint64_t bytes = 0;
            const void* data_host = nullptr;
            if (!umeshu::guest::checkedMulU64(p->count, 4u, &bytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->data_ptr, bytes, &data_host)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetVertexShaderConstantB(
                dev, p->start_register, static_cast<const BOOL*>(data_host), p->count);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_PS: {
            auto* p = static_cast<umeshu_d3d9_create_shader_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d || !p->bytecode_ptr || p->bytecode_dwords == 0) return UMESHU_D3DERR_INVALIDCALL;
            const uint32_t* words = nullptr;
            if (!umeshu::guest::decodeGuestArrayConst(ctx, p->bytecode_ptr, p->bytecode_dwords, &words) ||
                !umeshu::guest::validateD3D9ShaderBytecode(words, p->bytecode_dwords)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DPixelShader9* ps = nullptr;
            HRESULT hr = dev->lpVtbl->CreatePixelShader(dev, reinterpret_cast<const DWORD*>(words), &ps);
            if (FAILED(hr) || !ps) return hr;
            p->out_shader = handles.insert(UMESHU_DXMT_KIND_D3D9_PIXEL_SHADER, ps, releaseComD3D9);
            return p->out_shader ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto sh = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_PIXEL_SHADER) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetPixelShader(
                dev, sh ? static_cast<UmeshuIDirect3DPixelShader9*>(sh->ptr) : nullptr);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_F: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            if (p->count == 0) return UMESHU_D3D_OK;
            uint64_t bytes = 0;
            const void* data_host = nullptr;
            if (!umeshu::guest::checkedMulU64(p->count, 16u, &bytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->data_ptr, bytes, &data_host)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetPixelShaderConstantF(
                dev, p->start_register, static_cast<const FLOAT*>(data_host), p->count);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_I: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            if (p->count == 0) return UMESHU_D3D_OK;
            uint64_t bytes = 0;
            const void* data_host = nullptr;
            if (!umeshu::guest::checkedMulU64(p->count, 16u, &bytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->data_ptr, bytes, &data_host)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetPixelShaderConstantI(
                dev, p->start_register, static_cast<const int*>(data_host), p->count);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_B: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            if (p->count == 0) return UMESHU_D3D_OK;
            uint64_t bytes = 0;
            const void* data_host = nullptr;
            if (!umeshu::guest::checkedMulU64(p->count, 4u, &bytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->data_ptr, bytes, &data_host)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetPixelShaderConstantB(
                dev, p->start_register, static_cast<const BOOL*>(data_host), p->count);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE: {
            auto* p = static_cast<umeshu_d3d9_set_stream_source_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto vb = p->vb ? handles.lookup(p->vb, UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER) : nullptr;
            if (p->vb && !vb) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetStreamSource(
                dev, p->stream_number,
                vb ? static_cast<UmeshuIDirect3DVertexBuffer9*>(vb->ptr) : nullptr,
                p->offset_in_bytes, p->stride);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_GET_STREAM_SOURCE_FREQ:
        case UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE_FREQ: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            if (opcode == UMESHU_DXMT_OP_D3D9_DEV_GET_STREAM_SOURCE_FREQ)
                return dev->lpVtbl->GetStreamSourceFreq(dev, p->index, &p->value);
            return dev->lpVtbl->SetStreamSourceFreq(dev, p->index, p->value);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_SET_INDICES: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto ib = p->object ? handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER) : nullptr;
            if (p->object && !ib) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetIndices(
                dev, ib ? static_cast<UmeshuIDirect3DIndexBuffer9*>(ib->ptr) : nullptr);
        }

        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE: {
            auto* p = static_cast<umeshu_d3d9_draw_primitive_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            HRESULT hr = dev->lpVtbl->DrawPrimitive(dev, p->primitive_type, p->start_vertex, p->primitive_count);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM: {
            auto* p = static_cast<umeshu_d3d9_draw_indexed_prim_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            HRESULT hr = dev->lpVtbl->DrawIndexedPrimitive(
                dev, p->primitive_type, p->base_vertex_index, p->min_vertex_index,
                p->num_vertices, p->start_index, p->primitive_count);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE_UP: {
            auto* p = static_cast<umeshu_d3d9_draw_up_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d || !p->vertex_data_ptr || p->vertex_stride == 0) return UMESHU_D3DERR_INVALIDCALL;
            uint64_t vcount = 0;
            uint64_t vbytes = 0;
            const void* vhost = nullptr;
            if (!umeshu::guest::computeD3D9PrimitiveElementCount(p->primitive_type, p->primitive_count, &vcount) ||
                !umeshu::guest::checkedMulU64(vcount, p->vertex_stride, &vbytes) ||
                !umeshu::guest::decodeGuestSpanConst(ctx, p->vertex_data_ptr, vbytes, &vhost)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            HRESULT hr = dev->lpVtbl->DrawPrimitiveUP(
                dev, p->primitive_type, p->primitive_count, vhost, p->vertex_stride);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM_UP: {
            auto* p = static_cast<umeshu_d3d9_draw_up_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d || !p->vertex_data_ptr || !p->index_data_ptr ||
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
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            HRESULT hr = dev->lpVtbl->DrawIndexedPrimitiveUP(
                dev, p->primitive_type, p->min_vertex_index, p->num_vertices, p->primitive_count,
                ihost, p->index_format, vhost, p->vertex_stride);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_DEV_CREATE_QUERY: {
            auto* p = static_cast<umeshu_d3d9_create_query_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DQuery9* q = nullptr;
            HRESULT hr = dev->lpVtbl->CreateQuery(dev, p->query_type, &q);
            if (FAILED(hr) || !q) return hr;
            p->out_query = handles.insert(UMESHU_DXMT_KIND_D3D9_QUERY, q, releaseComD3D9);
            return p->out_query ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        /* ---------- IDirect3DSwapChain9 ---------- */

        case UMESHU_DXMT_OP_D3D9_SC_PRESENT: {
            auto* p = static_cast<umeshu_d3d9_present_call_params_t*>(raw_params);
            NativeDirtyRegion region;
            const RGNDATA* dirty = region.pack(p->dirty);
            auto sc_obj = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN);
            if (!sc_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* sc = static_cast<UmeshuIDirect3DSwapChain9*>(sc_obj->ptr);
            RECT sr{}, dr{};
            if (p->has_src_rect) toNativeRect(p->src_rect, sr);
            if (p->has_dst_rect) toNativeRect(p->dst_rect, dr);
            HRESULT hr = sc->lpVtbl->Present(
                sc, p->has_src_rect ? &sr : nullptr, p->has_dst_rect ? &dr : nullptr,
                reinterpret_cast<HWND>(static_cast<uintptr_t>(p->dest_window_override)),
                dirty, p->flags);
            if (SUCCEEDED(hr)) counters.present.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_SC_GET_BACK_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_get_back_buffer_params_t*>(raw_params);
            auto sc_obj = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN);
            if (!sc_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* sc = static_cast<UmeshuIDirect3DSwapChain9*>(sc_obj->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = sc->lpVtbl->GetBackBuffer(sc, p->back_buffer_index, p->back_buffer_type, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXMT_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_SC_GET_PRESENT_PARAMS: {
            auto* p = static_cast<umeshu_d3d9_sc_present_params_t*>(raw_params);
            auto sc_obj = handles.lookup(p->swapchain, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN);
            if (!sc_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* sc = static_cast<UmeshuIDirect3DSwapChain9*>(sc_obj->ptr);
            UMESHU_D3DPRESENT_PARAMETERS pp{};
            HRESULT hr = sc->lpVtbl->GetPresentParameters(sc, &pp);
            if (SUCCEEDED(hr)) fromNativePresentParams(pp, p->out_present_params);
            return hr;
        }

        /* ---------- IDirect3DSurface9 ---------- */

        case UMESHU_DXMT_OP_D3D9_SURF_GET_DESC: {
            auto* p = static_cast<umeshu_d3d9_surf_desc_params_t*>(raw_params);
            auto s = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!s) return UMESHU_D3DERR_INVALIDCALL;
            auto* surf = static_cast<UmeshuIDirect3DSurface9*>(s->ptr);
            UMESHU_D3DSURFACE_DESC desc{};
            HRESULT hr = surf->lpVtbl->GetDesc(surf, &desc);
            if (SUCCEEDED(hr)) fromNativeSurfaceDesc(desc, p->out_desc);
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_SURF_GET_DC:
        case UMESHU_DXMT_OP_D3D9_SURF_RELEASE_DC: {
            auto* p = static_cast<umeshu_d3d9_surf_dc_params_t*>(raw_params);
            const bool acquire = opcode == UMESHU_DXMT_OP_D3D9_SURF_GET_DC;
            auto s = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!s) return UMESHU_D3DERR_INVALIDCALL;
            auto* surf = static_cast<UmeshuIDirect3DSurface9*>(s->ptr);
            if (!p->dib.bits) {
                if (!acquire) return surf->lpVtbl->ReleaseDC(surf, reinterpret_cast<HDC>(uintptr_t(p->dc)));
                HDC dc = nullptr;
                HRESULT hr = surf->lpVtbl->GetDC(surf, &dc);
                if (FAILED(hr)) return hr;
                if (!dc || reinterpret_cast<uintptr_t>(dc) > UINT32_MAX) {
                    surf->lpVtbl->ReleaseDC(surf, dc);
                    return UMESHU_D3DERR_INVALIDCALL;
                }
                p->dc = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(dc));
                return hr;
            }
            UMESHU_D3DSURFACE_DESC desc{};
            uint8_t* dib_host = nullptr;
            if (FAILED(surf->lpVtbl->GetDesc(surf, &desc)) ||
                (desc.Format != UMESHU_D3DFMT_A8R8G8B8 && desc.Format != UMESHU_D3DFMT_X8R8G8B8) ||
                !resolveDibBits(ctx, p->dib, desc.Width, desc.Height, acquire, &dib_host)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            UMESHU_D3DLOCKED_RECT lr{};
            HRESULT hr = surf->lpVtbl->LockRect(surf, &lr, nullptr, acquire ? UMESHU_D3DLOCK_READONLY : 0);
            if (FAILED(hr)) return hr;
            if (!lr.pBits || lr.Pitch < INT(desc.Width * 4)) {
                surf->lpVtbl->UnlockRect(surf);
                return UMESHU_D3DERR_INVALIDCALL;
            }
            copyDibHost(dib_host, p->dib.width, lr.pBits, lr.Pitch, acquire, {0, 0, desc.Width, desc.Height});
            p->dc = umeshu_dxmt_handle_slot(p->object);
            return surf->lpVtbl->UnlockRect(surf);
        }

        case UMESHU_DXMT_OP_D3D9_SURF_LOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_lock_rect_params_t*>(raw_params);
            auto s = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_SURFACE);
            if (!s) return UMESHU_D3DERR_INVALIDCALL;
            auto* surf = static_cast<UmeshuIDirect3DSurface9*>(s->ptr);

            UMESHU_D3DSURFACE_DESC desc{};
            if (FAILED(surf->lpVtbl->GetDesc(surf, &desc))) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            RECT r{};
            if (p->has_rect) toNativeRect(p->rect, r);
            UMESHU_D3DLOCKED_RECT lr{};
            HRESULT hr = surf->lpVtbl->LockRect(surf, &lr, p->has_rect && !isPlanar420(desc.Format) ? &r : nullptr, p->flags);
            if (FAILED(hr)) return hr;

            const auto layout = computeLockedRectLayout(desc.Format, desc.Width, desc.Height, lr.Pitch,
                                                        p->has_rect ? &p->rect : nullptr);
            ActiveD3D9Lock active{};
            hr = prepareD3D9Lock(*p, lr.pBits, lr.Pitch, layout, s, ctx, active, counters);
            if (FAILED(hr)) {
                surf->lpVtbl->UnlockRect(surf);
                return hr;
            }
            std::lock_guard<std::mutex> lock(rt.mutex);
            rt.active_locks[d3d9LockKey(p->object, 0)] = std::move(active);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_SURF_UNLOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_unlock_rect_params_t*>(raw_params);
            auto s = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_SURFACE);
            ActiveD3D9Lock active{};
            bool found = false;
            {
                std::lock_guard<std::mutex> lock(rt.mutex);
                auto it = rt.active_locks.find(d3d9LockKey(p->object, 0));
                if (it != rt.active_locks.end()) {
                    active = std::move(it->second);
                    found = true;
                    rt.active_locks.erase(it);
                }
            }
            if (!s) {
                if (found && active.owner_ref && active.owner_ref->kind == UMESHU_DXMT_KIND_D3D9_SURFACE) {
                    auto* surf = static_cast<UmeshuIDirect3DSurface9*>(active.owner_ref->ptr);
                    surf->lpVtbl->UnlockRect(surf);
                }
                return UMESHU_D3DERR_INVALIDCALL;
            }
            const bool stale = found && !active.matchesInstance(ctx);
            if (found && !stale) active.copyBack();
            auto* surf = static_cast<UmeshuIDirect3DSurface9*>(s->ptr);
            const HRESULT hr = surf->lpVtbl->UnlockRect(surf);
            return stale ? UMESHU_D3DERR_INVALIDCALL : hr;
        }

        /* ---------- IDirect3DTexture9 ---------- */

        case UMESHU_DXMT_OP_D3D9_TEX_SET_AUTOGEN_FILTER: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto t = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            return tex->lpVtbl->SetAutoGenFilterType(tex, p->in_value);
        }

        case UMESHU_DXMT_OP_D3D9_TEX_GENERATE_MIPS: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto t = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            tex->lpVtbl->GenerateMipSubLevels(tex);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_COUNT: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto t = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            p->out_value = tex->lpVtbl->GetLevelCount(tex);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_DESC: {
            auto* p = static_cast<umeshu_d3d9_surf_desc_params_t*>(raw_params);
            auto t = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            UMESHU_D3DSURFACE_DESC desc{};
            HRESULT hr = tex->lpVtbl->GetLevelDesc(tex, p->level, &desc);
            if (SUCCEEDED(hr)) fromNativeSurfaceDesc(desc, p->out_desc);
            return hr;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_GET_SURFACE_LEVEL: {
            auto* p = static_cast<umeshu_d3d9_tex_surface_level_params_t*>(raw_params);
            auto t = handles.lookup(p->texture, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = tex->lpVtbl->GetSurfaceLevel(tex, p->level, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXMT_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_LOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_lock_rect_params_t*>(raw_params);
            auto t = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);

            UMESHU_D3DSURFACE_DESC desc{};
            if (FAILED(tex->lpVtbl->GetLevelDesc(tex, p->level, &desc))) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            RECT r{};
            if (p->has_rect) toNativeRect(p->rect, r);
            UMESHU_D3DLOCKED_RECT lr{};
            HRESULT hr = tex->lpVtbl->LockRect(tex, p->level, &lr, p->has_rect && !isPlanar420(desc.Format) ? &r : nullptr, p->flags);
            if (FAILED(hr)) return hr;

            const auto layout = computeLockedRectLayout(desc.Format, desc.Width, desc.Height, lr.Pitch,
                                                        p->has_rect ? &p->rect : nullptr);
            ActiveD3D9Lock active{};
            hr = prepareD3D9Lock(*p, lr.pBits, lr.Pitch, layout, t, ctx, active, counters);
            if (FAILED(hr)) {
                tex->lpVtbl->UnlockRect(tex, p->level);
                return hr;
            }
            std::lock_guard<std::mutex> lock(rt.mutex);
            rt.active_locks[d3d9LockKey(p->object, p->level)] = std::move(active);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_UNLOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_unlock_rect_params_t*>(raw_params);
            auto t = handles.lookup(p->object, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            ActiveD3D9Lock active{};
            bool found = false;
            {
                std::lock_guard<std::mutex> lock(rt.mutex);
                auto it = rt.active_locks.find(d3d9LockKey(p->object, p->level));
                if (it != rt.active_locks.end()) {
                    active = std::move(it->second);
                    found = true;
                    rt.active_locks.erase(it);
                }
            }
            if (!t) {
                if (found && active.owner_ref && active.owner_ref->kind == UMESHU_DXMT_KIND_D3D9_TEXTURE) {
                    auto* tex = static_cast<UmeshuIDirect3DTexture9*>(active.owner_ref->ptr);
                    tex->lpVtbl->UnlockRect(tex, p->level);
                }
                return UMESHU_D3DERR_INVALIDCALL;
            }
            const bool stale = found && !active.matchesInstance(ctx);
            if (found && !stale) active.copyBack();
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            const HRESULT hr = tex->lpVtbl->UnlockRect(tex, p->level);
            return stale ? UMESHU_D3DERR_INVALIDCALL : hr;
        }

        case UMESHU_DXMT_OP_D3D9_TEX_ADD_DIRTY_RECT: {
            auto* p = static_cast<umeshu_d3d9_tex_add_dirty_rect_params_t*>(raw_params);
            auto t = handles.lookup(p->texture, UMESHU_DXMT_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            RECT r{};
            if (p->has_rect) toNativeRect(p->rect, r);
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            return tex->lpVtbl->AddDirtyRect(tex, p->has_rect ? &r : nullptr);
        }

        /* ---------- IDirect3DVertexBuffer9 & IDirect3DIndexBuffer9 ---------- */

        case UMESHU_DXMT_OP_D3D9_BUF_LOCK: {
            auto* p = static_cast<umeshu_d3d9_buf_lock_params_t*>(raw_params);
            auto b = handles.lookup(p->buffer);
            if (!b || (b->kind != UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER && b->kind != UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            uint32_t total_size = 0;
            void* mapped_va = nullptr;
            HRESULT hr = UMESHU_D3DERR_INVALIDCALL;
            if (b->kind == UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER) {
                auto* vb = static_cast<UmeshuIDirect3DVertexBuffer9*>(b->ptr);
                UMESHU_D3DVERTEXBUFFER_DESC bd{};
                if (FAILED(vb->lpVtbl->GetDesc(vb, &bd))) return UMESHU_D3DERR_INVALIDCALL;
                total_size = bd.Size;
                hr = vb->lpVtbl->Lock(vb, p->offset_to_lock, p->size_to_lock, &mapped_va, p->flags);
            } else {
                auto* ib = static_cast<UmeshuIDirect3DIndexBuffer9*>(b->ptr);
                UMESHU_D3DINDEXBUFFER_DESC bd{};
                if (FAILED(ib->lpVtbl->GetDesc(ib, &bd))) return UMESHU_D3DERR_INVALIDCALL;
                total_size = bd.Size;
                hr = ib->lpVtbl->Lock(ib, p->offset_to_lock, p->size_to_lock, &mapped_va, p->flags);
            }
            if (FAILED(hr)) return hr;

            uint64_t req = p->size_to_lock;
            if (p->offset_to_lock > total_size || req > total_size - p->offset_to_lock) {
                if (b->kind == UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER) {
                    auto* vb = static_cast<UmeshuIDirect3DVertexBuffer9*>(b->ptr);
                    vb->lpVtbl->Unlock(vb);
                } else {
                    auto* ib = static_cast<UmeshuIDirect3DIndexBuffer9*>(b->ptr);
                    ib->lpVtbl->Unlock(ib);
                }
                return UMESHU_D3DERR_INVALIDCALL;
            }
            if (req == 0) {
                req = static_cast<uint64_t>(total_size - p->offset_to_lock);
            }

            ActiveD3D9Lock active{};
            hr = prepareD3D9BufLock(*p, mapped_va, req, b, ctx, active, counters);
            if (FAILED(hr)) {
                if (b->kind == UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER) {
                    auto* vb = static_cast<UmeshuIDirect3DVertexBuffer9*>(b->ptr);
                    vb->lpVtbl->Unlock(vb);
                } else {
                    auto* ib = static_cast<UmeshuIDirect3DIndexBuffer9*>(b->ptr);
                    ib->lpVtbl->Unlock(ib);
                }
                return hr;
            }
            {
                std::lock_guard<std::mutex> lock(rt.mutex);
                rt.active_locks[d3d9LockKey(p->buffer, 0)] = std::move(active);
            }
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_BUF_UNLOCK: {
            auto* p = static_cast<umeshu_d3d9_unlock_rect_params_t*>(raw_params);
            auto b = handles.lookup(p->object);
            ActiveD3D9Lock active{};
            bool found = false;
            {
                std::lock_guard<std::mutex> lock(rt.mutex);
                auto it = rt.active_locks.find(d3d9LockKey(p->object, 0));
                if (it != rt.active_locks.end()) {
                    active = std::move(it->second);
                    found = true;
                    rt.active_locks.erase(it);
                }
            }
            if (!b || (b->kind != UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER && b->kind != UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER)) {
                if (found && active.owner_ref) {
                    if (active.owner_ref->kind == UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER) {
                        auto* vb = static_cast<UmeshuIDirect3DVertexBuffer9*>(active.owner_ref->ptr);
                        vb->lpVtbl->Unlock(vb);
                    } else if (active.owner_ref->kind == UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER) {
                        auto* ib = static_cast<UmeshuIDirect3DIndexBuffer9*>(active.owner_ref->ptr);
                        ib->lpVtbl->Unlock(ib);
                    }
                }
                return UMESHU_D3DERR_INVALIDCALL;
            }
            const bool stale = found && !active.matchesInstance(ctx);
            if (found && !stale) active.copyBack();
            HRESULT hr = UMESHU_D3DERR_INVALIDCALL;
            if (b->kind == UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER) {
                auto* vb = static_cast<UmeshuIDirect3DVertexBuffer9*>(b->ptr);
                hr = vb->lpVtbl->Unlock(vb);
            } else {
                auto* ib = static_cast<UmeshuIDirect3DIndexBuffer9*>(b->ptr);
                hr = ib->lpVtbl->Unlock(ib);
            }
            return stale ? UMESHU_D3DERR_INVALIDCALL : hr;
        }

        case UMESHU_DXMT_OP_D3D9_BUF_GET_DESC: {
            auto* p = static_cast<umeshu_d3d9_buf_desc_params_t*>(raw_params);
            auto b = handles.lookup(p->buffer);
            if (!b) return UMESHU_D3DERR_INVALIDCALL;
            std::memset(&p->out_desc, 0, sizeof(p->out_desc));
            if (b->kind == UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER) {
                auto* vb = static_cast<UmeshuIDirect3DVertexBuffer9*>(b->ptr);
                UMESHU_D3DVERTEXBUFFER_DESC bd{};
                HRESULT hr = vb->lpVtbl->GetDesc(vb, &bd);
                if (SUCCEEDED(hr)) {
                    p->out_desc.format = bd.Format;
                    p->out_desc.type = bd.Type;
                    p->out_desc.usage = bd.Usage;
                    p->out_desc.pool = bd.Pool;
                    p->out_desc.size = bd.Size;
                    p->out_desc.fvf = bd.FVF;
                }
                return hr;
            }
            if (b->kind == UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER) {
                auto* ib = static_cast<UmeshuIDirect3DIndexBuffer9*>(b->ptr);
                UMESHU_D3DINDEXBUFFER_DESC bd{};
                HRESULT hr = ib->lpVtbl->GetDesc(ib, &bd);
                if (SUCCEEDED(hr)) {
                    p->out_desc.format = bd.Format;
                    p->out_desc.type = bd.Type;
                    p->out_desc.usage = bd.Usage;
                    p->out_desc.pool = bd.Pool;
                    p->out_desc.size = bd.Size;
                }
                return hr;
            }
            return UMESHU_D3DERR_INVALIDCALL;
        }

        /* ---------- IDirect3DStateBlock9 ---------- */

        case UMESHU_DXMT_OP_D3D9_SB_CAPTURE: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto sb_obj = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_STATE_BLOCK);
            if (!sb_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* sb = static_cast<UmeshuIDirect3DStateBlock9*>(sb_obj->ptr);
            return sb->lpVtbl->Capture(sb);
        }

        case UMESHU_DXMT_OP_D3D9_SB_APPLY: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto sb_obj = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_STATE_BLOCK);
            if (!sb_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* sb = static_cast<UmeshuIDirect3DStateBlock9*>(sb_obj->ptr);
            return sb->lpVtbl->Apply(sb);
        }

        /* ---------- IDirect3DQuery9 ---------- */

        case UMESHU_DXMT_OP_D3D9_QUERY_GET_TYPE: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto q_obj = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_QUERY);
            if (!q_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* q = static_cast<UmeshuIDirect3DQuery9*>(q_obj->ptr);
            p->out_value = q->lpVtbl->GetType(q);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA_SIZE: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto q_obj = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_QUERY);
            if (!q_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* q = static_cast<UmeshuIDirect3DQuery9*>(q_obj->ptr);
            p->out_value = q->lpVtbl->GetDataSize(q);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXMT_OP_D3D9_QUERY_ISSUE: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto q_obj = handles.lookup(p->device, UMESHU_DXMT_KIND_D3D9_QUERY);
            if (!q_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* q = static_cast<UmeshuIDirect3DQuery9*>(q_obj->ptr);
            return q->lpVtbl->Issue(q, p->in_value);
        }

        case UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA: {
            auto* p = static_cast<umeshu_d3d9_query_get_data_params_t*>(raw_params);
            auto q_obj = handles.lookup(p->query, UMESHU_DXMT_KIND_D3D9_QUERY);
            if (!q_obj) return UMESHU_D3DERR_INVALIDCALL;
            void* dst = nullptr;
            if (p->data_size > 0) {
                if (!p->data_ptr ||
                    !umeshu::guest::decodeGuestSpan(ctx, p->data_ptr, p->data_size, true, &dst)) {
                    return UMESHU_D3DERR_INVALIDCALL;
                }
            }
            auto* q = static_cast<UmeshuIDirect3DQuery9*>(q_obj->ptr);
            return q->lpVtbl->GetData(q, dst, p->data_size, p->flags);
        }

        default:
            return E_NOTIMPL;
    }
}

} // namespace umeshu::dxmt_native
