#include "backend_iface.hpp"
#include "umeshu_dxvk_d3d9_abi.h"
#include "umeshu_dxvk_d3d9_defs.h"

#include <dlfcn.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace umeshu::dxvk_native {

namespace {

using PfnDirect3DCreate9   = UmeshuIDirect3D9* (*)(UINT);
using PfnDirect3DCreate9Ex = HRESULT (*)(UINT, UmeshuIDirect3D9Ex**);

struct ActiveD3D9Lock {
    void*    mapped_va   = nullptr;
    uint64_t bounce_ptr  = 0;
    uint64_t byte_size   = 0;
    uint32_t pitch       = 0;
    uint32_t row_bytes   = 0;
    uint32_t rows        = 0;
    uint32_t flags       = 0;
    bool     used_bounce = false;
};

struct D3D9DxvkRuntime {
    std::once_flag       load_once;
    void*                d3d9_so = nullptr;
    PfnDirect3DCreate9   create9 = nullptr;
    PfnDirect3DCreate9Ex create9ex = nullptr;

    std::mutex mutex;
    std::unordered_map<uint64_t, ActiveD3D9Lock> active_locks;

    bool ensureLoaded() {
        std::call_once(load_once, [this]() {
            static const char* kCandidates[] = {
                "libdxvk_d3d9.so",
                "libdxvk_d3d9.so.0",
            };
            d3d9_so = openDxvkNativeLibrary("UMESHU_DXVK_NATIVE_D3D9_SO", kCandidates, 2);
            if (!d3d9_so) {
                return;
            }
            registerUmeshuWsiCallbacks(d3d9_so);
            create9 = reinterpret_cast<PfnDirect3DCreate9>(dlsym(d3d9_so, "Direct3DCreate9"));
            create9ex = reinterpret_cast<PfnDirect3DCreate9Ex>(dlsym(d3d9_so, "Direct3DCreate9Ex"));
        });
        return create9 != nullptr;
    }
};

D3D9DxvkRuntime& d3d9Runtime() {
    static D3D9DxvkRuntime rt;
    return rt;
}

void releaseComD3D9(void* ptr) {
    if (!ptr) return;
    auto* unk = static_cast<UmeshuIUnknown*>(ptr);
    unk->lpVtbl->Release(unk);
}

uint64_t d3d9LockKey(umeshu_dxvk_handle_t obj, uint32_t level) {
    return obj ^ (static_cast<uint64_t>(level) * 0x9E3779B97F4A7C15ULL);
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

bool isBlockCompressedFormat(uint32_t fmt) {
    return fmt == UMESHU_D3DFMT_DXT1 || fmt == UMESHU_D3DFMT_DXT2 ||
           fmt == UMESHU_D3DFMT_DXT3 || fmt == UMESHU_D3DFMT_DXT4 ||
           fmt == UMESHU_D3DFMT_DXT5;
}

uint32_t computeD3D9RowBytes(uint32_t fmt, uint32_t width, uint32_t fallback_pitch) {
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

struct D3D9RectCopyLayout {
    uint32_t pitch;
    uint32_t row_bytes;
    uint32_t rows;
    uint64_t required_bytes;
};

D3D9RectCopyLayout computeLockedRectLayout(
    const UMESHU_D3DSURFACE_DESC& desc, int32_t pitch, const umeshu_d3d9_rect_t* rect)
{
    D3D9RectCopyLayout out{0, 0, 0, 0};
    if (pitch <= 0) return out;
    uint32_t w = desc.Width;
    uint32_t h = desc.Height;
    if (rect) {
        if (rect->right > rect->left) {
            w = static_cast<uint32_t>(rect->right - rect->left);
        }
        if (rect->bottom > rect->top) {
            h = static_cast<uint32_t>(rect->bottom - rect->top);
        }
    }
    const uint32_t u_pitch = static_cast<uint32_t>(pitch);
    const uint32_t rows = isBlockCompressedFormat(desc.Format) ? ((h + 3u) / 4u) : h;
    const uint32_t row_bytes = rect
        ? std::min(computeD3D9RowBytes(desc.Format, w, u_pitch), u_pitch)
        : u_pitch;
    out.pitch = u_pitch;
    out.row_bytes = row_bytes;
    out.rows = rows;
    out.required_bytes = static_cast<uint64_t>(u_pitch) * rows;
    return out;
}

void copyD3D9RectRows(void* dst_base, const void* src_base, uint32_t pitch, uint32_t row_bytes, uint32_t rows) {
    if (!dst_base || !src_base || pitch == 0 || row_bytes == 0 || rows == 0) return;
    const uint32_t copy_w = std::min(row_bytes, pitch);
    if (copy_w == pitch) {
        std::memcpy(dst_base, src_base, static_cast<size_t>(pitch) * rows);
        return;
    }
    auto* dst = static_cast<uint8_t*>(dst_base);
    const auto* src = static_cast<const uint8_t*>(src_base);
    for (uint32_t y = 0; y < rows; y++) {
        std::memcpy(dst + static_cast<size_t>(y) * pitch,
                    src + static_cast<size_t>(y) * pitch,
                    copy_w);
    }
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

int32_t dispatchD3D9Dxvk(uint32_t opcode, void* raw_params, HandleTable& handles, BackendCounters& counters) {
    D3D9DxvkRuntime& rt = d3d9Runtime();
    if (!rt.ensureLoaded()) {
        return E_FAIL;
    }

    switch (opcode) {
        case UMESHU_DXVK_OP_D3D9_CREATE: {
            auto* p = static_cast<umeshu_d3d9_create_params_t*>(raw_params);
            void* obj = nullptr;
            if (p->is_ex && rt.create9ex) {
                UmeshuIDirect3D9Ex* ex = nullptr;
                HRESULT hr = rt.create9ex(p->sdk_version, &ex);
                if (FAILED(hr) || !ex) return FAILED(hr) ? hr : E_FAIL;
                obj = ex;
            } else {
                UmeshuIDirect3D9* d3d = rt.create9(p->sdk_version);
                if (!d3d) return E_FAIL;
                obj = d3d;
            }
            p->out_d3d9 = handles.insert(UMESHU_DXVK_KIND_D3D9_INTERFACE, obj, releaseComD3D9);
            return p->out_d3d9 ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_GET_ADAPTER_COUNT: {
            auto* p = static_cast<umeshu_d3d9_adapter_count_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            p->out_count = d3d->lpVtbl->GetAdapterCount(d3d);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_GET_ADAPTER_IDENTIFIER: {
            auto* p = static_cast<umeshu_d3d9_adapter_identifier_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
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

        case UMESHU_DXVK_OP_D3D9_GET_ADAPTER_MODE_COUNT: {
            auto* p = static_cast<umeshu_d3d9_adapter_mode_count_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            p->out_count = d3d->lpVtbl->GetAdapterModeCount(d3d, p->adapter, p->format);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_ENUM_ADAPTER_MODES: {
            auto* p = static_cast<umeshu_d3d9_enum_adapter_modes_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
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

        case UMESHU_DXVK_OP_D3D9_GET_ADAPTER_DISPLAY_MODE: {
            auto* p = static_cast<umeshu_d3d9_adapter_display_mode_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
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

        case UMESHU_DXVK_OP_D3D9_CHECK_DEVICE_TYPE: {
            auto* p = static_cast<umeshu_d3d9_check_device_type_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            return d3d->lpVtbl->CheckDeviceType(
                d3d, p->adapter, p->dev_type, p->adapter_format, p->back_buffer_format, p->windowed ? TRUE : FALSE);
        }

        case UMESHU_DXVK_OP_D3D9_CHECK_DEVICE_FORMAT: {
            auto* p = static_cast<umeshu_d3d9_check_device_format_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            return d3d->lpVtbl->CheckDeviceFormat(
                d3d, p->adapter, p->dev_type, p->adapter_format, p->usage, p->rtype, p->check_format);
        }

        case UMESHU_DXVK_OP_D3D9_CHECK_DEVICE_MULTISAMPLE: {
            auto* p = static_cast<umeshu_d3d9_check_multisample_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            DWORD q = 0;
            HRESULT hr = d3d->lpVtbl->CheckDeviceMultiSampleType(
                d3d, p->adapter, p->dev_type, p->surface_format, p->windowed ? TRUE : FALSE, p->multi_sample_type, &q);
            p->out_quality_levels = q;
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_CHECK_DEPTH_STENCIL_MATCH: {
            auto* p = static_cast<umeshu_d3d9_check_ds_match_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            return d3d->lpVtbl->CheckDepthStencilMatch(
                d3d, p->adapter, p->dev_type, p->adapter_format, p->rt_format, p->ds_format);
        }

        case UMESHU_DXVK_OP_D3D9_CHECK_DEVICE_FORMAT_CONV: {
            auto* p = static_cast<umeshu_d3d9_check_format_conv_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            return d3d->lpVtbl->CheckDeviceFormatConversion(
                d3d, p->adapter, p->dev_type, p->source_format, p->target_format);
        }

        case UMESHU_DXVK_OP_D3D9_GET_DEVICE_CAPS: {
            auto* p = static_cast<umeshu_d3d9_get_caps_params_t*>(raw_params);
            auto o = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            UMESHU_D3DCAPS9 caps{};
            HRESULT hr = d3d->lpVtbl->GetDeviceCaps(d3d, p->adapter, p->dev_type, &caps);
            if (FAILED(hr)) return hr;
            std::memcpy(&p->out_caps, &caps, sizeof(caps));
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_GET_ADAPTER_MONITOR: {
            auto* p = static_cast<umeshu_d3d9_get_monitor_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
            if (!o) return UMESHU_D3DERR_INVALIDCALL;
            auto* d3d = static_cast<UmeshuIDirect3D9*>(o->ptr);
            HMONITOR mon = d3d->lpVtbl->GetAdapterMonitor(d3d, p->adapter);
            p->out_monitor = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(mon));
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_CREATE_DEVICE: {
            auto* p = static_cast<umeshu_d3d9_create_device_params_t*>(raw_params);
            auto o = handles.lookup(p->d3d9, UMESHU_DXVK_KIND_D3D9_INTERFACE);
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
            p->out_device = handles.insert(UMESHU_DXVK_KIND_D3D9_DEVICE, dev_obj, releaseComD3D9);
            return p->out_device ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        /* ---------- IDirect3DDevice9 / Ex ---------- */

        case UMESHU_DXVK_OP_D3D9_DEV_TEST_COOPERATIVE_LEVEL: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->TestCooperativeLevel(dev);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_AVAIL_TEX_MEM: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            p->out_value = dev->lpVtbl->GetAvailableTextureMem(dev);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_DIRECT3D: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3D9* d3d = nullptr;
            HRESULT hr = dev->lpVtbl->GetDirect3D(dev, &d3d);
            if (FAILED(hr) || !d3d) return hr;
            p->out_handle = handles.insert(UMESHU_DXVK_KIND_D3D9_INTERFACE, d3d, releaseComD3D9);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_DEVICE_CAPS: {
            auto* p = static_cast<umeshu_d3d9_get_caps_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DCAPS9 caps{};
            HRESULT hr = dev->lpVtbl->GetDeviceCaps(dev, &caps);
            if (FAILED(hr)) return hr;
            std::memcpy(&p->out_caps, &caps, sizeof(caps));
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_DISPLAY_MODE: {
            auto* p = static_cast<umeshu_d3d9_dev_display_mode_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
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

        case UMESHU_DXVK_OP_D3D9_DEV_GET_CREATION_PARAMS: {
            auto* p = static_cast<umeshu_d3d9_dev_creation_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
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

        case UMESHU_DXVK_OP_D3D9_DEV_RESET: {
            auto* p = static_cast<umeshu_d3d9_dev_reset_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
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

        case UMESHU_DXVK_OP_D3D9_DEV_PRESENT: {
            auto* p = static_cast<umeshu_d3d9_present_call_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_DEVICE);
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
                    hwnd, nullptr, p->flags);
            } else {
                auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
                hr = dev->lpVtbl->Present(
                    dev, p->has_src_rect ? &sr : nullptr, p->has_dst_rect ? &dr : nullptr,
                    hwnd, nullptr);
            }
            if (SUCCEEDED(hr)) {
                counters.present.fetch_add(1, std::memory_order_relaxed);
            }
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_BACK_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_get_back_buffer_params_t*>(raw_params);
            auto d = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->GetBackBuffer(dev, p->swapchain_index, p->back_buffer_index, p->back_buffer_type, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXVK_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_ADD_SWAPCHAIN: {
            auto* p = static_cast<umeshu_d3d9_create_swapchain_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            hintPresentWindowSize(0, p->present_params);
            UMESHU_D3DPRESENT_PARAMETERS pp{};
            toNativePresentParams(p->present_params, pp);
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSwapChain9* sc = nullptr;
            HRESULT hr = dev->lpVtbl->CreateAdditionalSwapChain(dev, &pp, &sc);
            if (FAILED(hr) || !sc) return hr;
            fromNativePresentParams(pp, p->present_params);
            p->out_swapchain = handles.insert(UMESHU_DXVK_KIND_D3D9_SWAPCHAIN, sc, releaseComD3D9);
            return p->out_swapchain ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_SWAPCHAIN: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSwapChain9* sc = nullptr;
            HRESULT hr = dev->lpVtbl->GetSwapChain(dev, p->index, &sc);
            if (FAILED(hr) || !sc) return hr;
            p->out_handle = handles.insert(UMESHU_DXVK_KIND_D3D9_SWAPCHAIN, sc, releaseComD3D9);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_NUM_SWAPCHAINS: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            p->out_value = dev->lpVtbl->GetNumberOfSwapChains(dev);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_BEGIN_SCENE: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->BeginScene(dev);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_END_SCENE: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->EndScene(dev);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CLEAR: {
            auto* p = static_cast<umeshu_d3d9_clear_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            const UMESHU_D3DRECT* rects = (p->count > 0 && p->rects_ptr)
                ? reinterpret_cast<const UMESHU_D3DRECT*>(static_cast<uintptr_t>(p->rects_ptr))
                : nullptr;
            return dev->lpVtbl->Clear(dev, p->count, rects, p->flags, p->color, p->z, p->stencil);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_TRANSFORM: {
            auto* p = static_cast<umeshu_d3d9_transform_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DMATRIX mat{};
            std::memcpy(&mat, p->matrix.m, sizeof(mat));
            return dev->lpVtbl->SetTransform(dev, p->state, &mat);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_TRANSFORM: {
            auto* p = static_cast<umeshu_d3d9_transform_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DMATRIX mat{};
            HRESULT hr = dev->lpVtbl->GetTransform(dev, p->state, &mat);
            if (SUCCEEDED(hr)) std::memcpy(p->matrix.m, &mat, sizeof(mat));
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_VIEWPORT: {
            auto* p = static_cast<umeshu_d3d9_viewport_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DVIEWPORT9 vp{p->viewport.x, p->viewport.y, p->viewport.width, p->viewport.height, p->viewport.min_z, p->viewport.max_z};
            return dev->lpVtbl->SetViewport(dev, &vp);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_VIEWPORT: {
            auto* p = static_cast<umeshu_d3d9_viewport_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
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

        case UMESHU_DXVK_OP_D3D9_DEV_SET_MATERIAL: {
            auto* p = static_cast<umeshu_d3d9_material_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DMATERIAL9 mat{};
            std::memcpy(&mat, &p->material, sizeof(mat));
            return dev->lpVtbl->SetMaterial(dev, &mat);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_LIGHT: {
            auto* p = static_cast<umeshu_d3d9_light_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UMESHU_D3DLIGHT9 light{};
            std::memcpy(&light, &p->light, sizeof(light));
            return dev->lpVtbl->SetLight(dev, p->index, &light);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_LIGHT_ENABLE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->LightEnable(dev, p->index, p->value ? TRUE : FALSE);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_RENDER_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetRenderState(dev, p->key, p->value);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_RENDER_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            DWORD val = 0;
            HRESULT hr = dev->lpVtbl->GetRenderState(dev, p->key, &val);
            if (SUCCEEDED(hr)) p->value = val;
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d9_state_block_create_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DStateBlock9* sb = nullptr;
            HRESULT hr = dev->lpVtbl->CreateStateBlock(dev, p->sb_type, &sb);
            if (FAILED(hr) || !sb) return hr;
            p->out_state_block = handles.insert(UMESHU_DXVK_KIND_D3D9_STATE_BLOCK, sb, releaseComD3D9);
            return p->out_state_block ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_BEGIN_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->BeginStateBlock(dev);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_END_STATE_BLOCK: {
            auto* p = static_cast<umeshu_d3d9_state_block_create_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DStateBlock9* sb = nullptr;
            HRESULT hr = dev->lpVtbl->EndStateBlock(dev, &sb);
            if (FAILED(hr) || !sb) return hr;
            p->out_state_block = handles.insert(UMESHU_DXVK_KIND_D3D9_STATE_BLOCK, sb, releaseComD3D9);
            return p->out_state_block ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_set_texture_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto t = p->texture ? handles.lookup(p->texture, UMESHU_DXVK_KIND_D3D9_TEXTURE) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetTexture(dev, p->stage, t ? static_cast<UmeshuIDirect3DBaseTexture9*>(t->ptr) : nullptr);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_set_texture_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DBaseTexture9* tex = nullptr;
            HRESULT hr = dev->lpVtbl->GetTexture(dev, p->stage, &tex);
            if (FAILED(hr)) return hr;
            p->texture = tex ? handles.insert(UMESHU_DXVK_KIND_D3D9_TEXTURE, tex, releaseComD3D9) : UMESHU_DXVK_HANDLE_INVALID;
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_TEX_STAGE_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetTextureStageState(dev, p->index, p->key, p->value);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_SAMPLER_STATE: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetSamplerState(dev, p->index, p->key, p->value);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_SCISSOR_RECT: {
            auto* p = static_cast<umeshu_d3d9_scissor_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            RECT r{};
            toNativeRect(p->rect, r);
            return dev->lpVtbl->SetScissorRect(dev, &r);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_create_texture_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DTexture9* tex = nullptr;
            HRESULT hr = dev->lpVtbl->CreateTexture(
                dev, p->width, p->height, p->levels, p->usage, p->format, p->pool, &tex, nullptr);
            if (FAILED(hr) || !tex) return hr;
            p->out_texture = handles.insert(UMESHU_DXVK_KIND_D3D9_TEXTURE, tex, releaseComD3D9);
            return p->out_texture ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_VERTEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_create_buffer_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DVertexBuffer9* vb = nullptr;
            HRESULT hr = dev->lpVtbl->CreateVertexBuffer(
                dev, p->length, p->usage, p->fvf_or_format, p->pool, &vb, nullptr);
            if (FAILED(hr) || !vb) return hr;
            p->out_buffer = handles.insert(UMESHU_DXVK_KIND_D3D9_VERTEX_BUFFER, vb, releaseComD3D9);
            return p->out_buffer ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_INDEX_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_create_buffer_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DIndexBuffer9* ib = nullptr;
            HRESULT hr = dev->lpVtbl->CreateIndexBuffer(
                dev, p->length, p->usage, p->fvf_or_format, p->pool, &ib, nullptr);
            if (FAILED(hr) || !ib) return hr;
            p->out_buffer = handles.insert(UMESHU_DXVK_KIND_D3D9_INDEX_BUFFER, ib, releaseComD3D9);
            return p->out_buffer ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d9_create_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->CreateRenderTarget(
                dev, p->width, p->height, p->format, p->multi_sample_type, p->multi_sample_quality,
                p->pool_or_flag ? TRUE : FALSE, &surf, nullptr);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXVK_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d9_create_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->CreateDepthStencilSurface(
                dev, p->width, p->height, p->format, p->multi_sample_type, p->multi_sample_quality,
                p->pool_or_flag ? TRUE : FALSE, &surf, nullptr);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXVK_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_OFFSCREEN_SURFACE: {
            auto* p = static_cast<umeshu_d3d9_create_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->CreateOffscreenPlainSurface(
                dev, p->width, p->height, p->format, p->pool_or_flag, &surf, nullptr);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXVK_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_UPDATE_SURFACE: {
            auto* p = static_cast<umeshu_d3d9_update_surface_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            auto src = handles.lookup(p->src_surface, UMESHU_DXVK_KIND_D3D9_SURFACE);
            auto dst = handles.lookup(p->dst_surface, UMESHU_DXVK_KIND_D3D9_SURFACE);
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

        case UMESHU_DXVK_OP_D3D9_DEV_UPDATE_TEXTURE: {
            auto* p = static_cast<umeshu_d3d9_two_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            auto src = handles.lookup(p->src, UMESHU_DXVK_KIND_D3D9_TEXTURE);
            auto dst = handles.lookup(p->dst, UMESHU_DXVK_KIND_D3D9_TEXTURE);
            if (!d || !src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->UpdateTexture(
                dev, static_cast<UmeshuIDirect3DBaseTexture9*>(src->ptr),
                static_cast<UmeshuIDirect3DBaseTexture9*>(dst->ptr));
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_RT_DATA: {
            auto* p = static_cast<umeshu_d3d9_two_handle_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            auto src = handles.lookup(p->src, UMESHU_DXVK_KIND_D3D9_SURFACE);
            auto dst = handles.lookup(p->dst, UMESHU_DXVK_KIND_D3D9_SURFACE);
            if (!d || !src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->GetRenderTargetData(
                dev, static_cast<UmeshuIDirect3DSurface9*>(src->ptr),
                static_cast<UmeshuIDirect3DSurface9*>(dst->ptr));
        }

        case UMESHU_DXVK_OP_D3D9_DEV_STRETCH_RECT: {
            auto* p = static_cast<umeshu_d3d9_stretch_rect_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            auto src = handles.lookup(p->src_surface, UMESHU_DXVK_KIND_D3D9_SURFACE);
            auto dst = handles.lookup(p->dst_surface, UMESHU_DXVK_KIND_D3D9_SURFACE);
            if (!d || !src || !dst) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            RECT sr{}, dr{};
            if (p->has_src_rect) toNativeRect(p->src_rect, sr);
            if (p->has_dst_rect) toNativeRect(p->dst_rect, dr);
            return dev->lpVtbl->StretchRect(
                dev, static_cast<UmeshuIDirect3DSurface9*>(src->ptr), p->has_src_rect ? &sr : nullptr,
                static_cast<UmeshuIDirect3DSurface9*>(dst->ptr), p->has_dst_rect ? &dr : nullptr, p->filter);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_COLOR_FILL: {
            auto* p = static_cast<umeshu_d3d9_color_fill_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            auto surf = handles.lookup(p->surface, UMESHU_DXVK_KIND_D3D9_SURFACE);
            if (!d || !surf) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            RECT r{};
            if (p->has_rect) toNativeRect(p->rect, r);
            return dev->lpVtbl->ColorFill(
                dev, static_cast<UmeshuIDirect3DSurface9*>(surf->ptr), p->has_rect ? &r : nullptr, p->color);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d9_set_target_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto s = p->surface ? handles.lookup(p->surface, UMESHU_DXVK_KIND_D3D9_SURFACE) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetRenderTarget(dev, p->index, s ? static_cast<UmeshuIDirect3DSurface9*>(s->ptr) : nullptr);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_RENDER_TARGET: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->GetRenderTarget(dev, p->index, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_handle = handles.insert(UMESHU_DXVK_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d9_set_target_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto s = p->surface ? handles.lookup(p->surface, UMESHU_DXVK_KIND_D3D9_SURFACE) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetDepthStencilSurface(dev, s ? static_cast<UmeshuIDirect3DSurface9*>(s->ptr) : nullptr);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_GET_DEPTH_STENCIL: {
            auto* p = static_cast<umeshu_d3d9_dev_handle_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = dev->lpVtbl->GetDepthStencilSurface(dev, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_handle = handles.insert(UMESHU_DXVK_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_handle ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_VERTEX_DECL: {
            auto* p = static_cast<umeshu_d3d9_create_vertex_decl_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || !p->elements_ptr) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            const auto* elems = reinterpret_cast<const UMESHU_D3DVERTEXELEMENT9*>(static_cast<uintptr_t>(p->elements_ptr));
            UmeshuIDirect3DVertexDeclaration9* decl = nullptr;
            HRESULT hr = dev->lpVtbl->CreateVertexDeclaration(dev, elems, &decl);
            if (FAILED(hr) || !decl) return hr;
            p->out_decl = handles.insert(UMESHU_DXVK_KIND_D3D9_VERTEX_DECL, decl, releaseComD3D9);
            return p->out_decl ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_VERTEX_DECL: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto decl = p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_VERTEX_DECL) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetVertexDeclaration(
                dev, decl ? static_cast<UmeshuIDirect3DVertexDeclaration9*>(decl->ptr) : nullptr);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_FVF: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetFVF(dev, p->in_value);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_VS: {
            auto* p = static_cast<umeshu_d3d9_create_shader_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || !p->bytecode_ptr) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DVertexShader9* vs = nullptr;
            HRESULT hr = dev->lpVtbl->CreateVertexShader(
                dev, reinterpret_cast<const DWORD*>(static_cast<uintptr_t>(p->bytecode_ptr)), &vs);
            if (FAILED(hr) || !vs) return hr;
            p->out_shader = handles.insert(UMESHU_DXVK_KIND_D3D9_VERTEX_SHADER, vs, releaseComD3D9);
            return p->out_shader ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_VS: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto sh = p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_VERTEX_SHADER) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetVertexShader(
                dev, sh ? static_cast<UmeshuIDirect3DVertexShader9*>(sh->ptr) : nullptr);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_VS_CONST_F: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || (!p->data_ptr && p->count > 0)) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetVertexShaderConstantF(
                dev, p->start_register,
                reinterpret_cast<const FLOAT*>(static_cast<uintptr_t>(p->data_ptr)), p->count);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_VS_CONST_I: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || (!p->data_ptr && p->count > 0)) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetVertexShaderConstantI(
                dev, p->start_register,
                reinterpret_cast<const int*>(static_cast<uintptr_t>(p->data_ptr)), p->count);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_VS_CONST_B: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || (!p->data_ptr && p->count > 0)) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetVertexShaderConstantB(
                dev, p->start_register,
                reinterpret_cast<const BOOL*>(static_cast<uintptr_t>(p->data_ptr)), p->count);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_PS: {
            auto* p = static_cast<umeshu_d3d9_create_shader_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || !p->bytecode_ptr) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DPixelShader9* ps = nullptr;
            HRESULT hr = dev->lpVtbl->CreatePixelShader(
                dev, reinterpret_cast<const DWORD*>(static_cast<uintptr_t>(p->bytecode_ptr)), &ps);
            if (FAILED(hr) || !ps) return hr;
            p->out_shader = handles.insert(UMESHU_DXVK_KIND_D3D9_PIXEL_SHADER, ps, releaseComD3D9);
            return p->out_shader ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_PS: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto sh = p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_PIXEL_SHADER) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetPixelShader(
                dev, sh ? static_cast<UmeshuIDirect3DPixelShader9*>(sh->ptr) : nullptr);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_PS_CONST_F: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || (!p->data_ptr && p->count > 0)) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetPixelShaderConstantF(
                dev, p->start_register,
                reinterpret_cast<const FLOAT*>(static_cast<uintptr_t>(p->data_ptr)), p->count);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_PS_CONST_I: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || (!p->data_ptr && p->count > 0)) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetPixelShaderConstantI(
                dev, p->start_register,
                reinterpret_cast<const int*>(static_cast<uintptr_t>(p->data_ptr)), p->count);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_PS_CONST_B: {
            auto* p = static_cast<umeshu_d3d9_set_shader_const_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || (!p->data_ptr && p->count > 0)) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetPixelShaderConstantB(
                dev, p->start_register,
                reinterpret_cast<const BOOL*>(static_cast<uintptr_t>(p->data_ptr)), p->count);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_STREAM_SOURCE: {
            auto* p = static_cast<umeshu_d3d9_set_stream_source_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto vb = p->vb ? handles.lookup(p->vb, UMESHU_DXVK_KIND_D3D9_VERTEX_BUFFER) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetStreamSource(
                dev, p->stream_number,
                vb ? static_cast<UmeshuIDirect3DVertexBuffer9*>(vb->ptr) : nullptr,
                p->offset_in_bytes, p->stride);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_STREAM_SOURCE_FREQ: {
            auto* p = static_cast<umeshu_d3d9_state_kv_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetStreamSourceFreq(dev, p->index, p->value);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_SET_INDICES: {
            auto* p = static_cast<umeshu_d3d9_set_object_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto ib = p->object ? handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_INDEX_BUFFER) : nullptr;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            return dev->lpVtbl->SetIndices(
                dev, ib ? static_cast<UmeshuIDirect3DIndexBuffer9*>(ib->ptr) : nullptr);
        }

        case UMESHU_DXVK_OP_D3D9_DEV_DRAW_PRIMITIVE: {
            auto* p = static_cast<umeshu_d3d9_draw_primitive_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            HRESULT hr = dev->lpVtbl->DrawPrimitive(dev, p->primitive_type, p->start_vertex, p->primitive_count);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_DRAW_INDEXED_PRIM: {
            auto* p = static_cast<umeshu_d3d9_draw_indexed_prim_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            HRESULT hr = dev->lpVtbl->DrawIndexedPrimitive(
                dev, p->primitive_type, p->base_vertex_index, p->min_vertex_index,
                p->num_vertices, p->start_index, p->primitive_count);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_DRAW_PRIMITIVE_UP: {
            auto* p = static_cast<umeshu_d3d9_draw_up_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || !p->vertex_data_ptr) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            HRESULT hr = dev->lpVtbl->DrawPrimitiveUP(
                dev, p->primitive_type, p->primitive_count,
                reinterpret_cast<const void*>(static_cast<uintptr_t>(p->vertex_data_ptr)),
                p->vertex_stride);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_DRAW_INDEXED_PRIM_UP: {
            auto* p = static_cast<umeshu_d3d9_draw_up_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d || !p->vertex_data_ptr || !p->index_data_ptr) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            HRESULT hr = dev->lpVtbl->DrawIndexedPrimitiveUP(
                dev, p->primitive_type, p->min_vertex_index, p->num_vertices, p->primitive_count,
                reinterpret_cast<const void*>(static_cast<uintptr_t>(p->index_data_ptr)),
                p->index_format,
                reinterpret_cast<const void*>(static_cast<uintptr_t>(p->vertex_data_ptr)),
                p->vertex_stride);
            if (SUCCEEDED(hr)) counters.draw.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_DEV_CREATE_QUERY: {
            auto* p = static_cast<umeshu_d3d9_create_query_params_t*>(raw_params);
            auto d = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_DEVICE);
            if (!d) return UMESHU_D3DERR_INVALIDCALL;
            auto* dev = static_cast<UmeshuIDirect3DDevice9*>(d->ptr);
            UmeshuIDirect3DQuery9* q = nullptr;
            HRESULT hr = dev->lpVtbl->CreateQuery(dev, p->query_type, &q);
            if (FAILED(hr) || !q) return hr;
            p->out_query = handles.insert(UMESHU_DXVK_KIND_D3D9_QUERY, q, releaseComD3D9);
            return p->out_query ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        /* ---------- IDirect3DSwapChain9 ---------- */

        case UMESHU_DXVK_OP_D3D9_SC_PRESENT: {
            auto* p = static_cast<umeshu_d3d9_present_call_params_t*>(raw_params);
            auto sc_obj = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_SWAPCHAIN);
            if (!sc_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* sc = static_cast<UmeshuIDirect3DSwapChain9*>(sc_obj->ptr);
            RECT sr{}, dr{};
            if (p->has_src_rect) toNativeRect(p->src_rect, sr);
            if (p->has_dst_rect) toNativeRect(p->dst_rect, dr);
            HRESULT hr = sc->lpVtbl->Present(
                sc, p->has_src_rect ? &sr : nullptr, p->has_dst_rect ? &dr : nullptr,
                reinterpret_cast<HWND>(static_cast<uintptr_t>(p->dest_window_override)),
                nullptr, p->flags);
            if (SUCCEEDED(hr)) counters.present.fetch_add(1, std::memory_order_relaxed);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_SC_GET_BACK_BUFFER: {
            auto* p = static_cast<umeshu_d3d9_get_back_buffer_params_t*>(raw_params);
            auto sc_obj = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_SWAPCHAIN);
            if (!sc_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* sc = static_cast<UmeshuIDirect3DSwapChain9*>(sc_obj->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = sc->lpVtbl->GetBackBuffer(sc, p->back_buffer_index, p->back_buffer_type, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXVK_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_SC_GET_PRESENT_PARAMS: {
            auto* p = static_cast<umeshu_d3d9_sc_present_params_t*>(raw_params);
            auto sc_obj = handles.lookup(p->swapchain, UMESHU_DXVK_KIND_D3D9_SWAPCHAIN);
            if (!sc_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* sc = static_cast<UmeshuIDirect3DSwapChain9*>(sc_obj->ptr);
            UMESHU_D3DPRESENT_PARAMETERS pp{};
            HRESULT hr = sc->lpVtbl->GetPresentParameters(sc, &pp);
            if (SUCCEEDED(hr)) fromNativePresentParams(pp, p->out_present_params);
            return hr;
        }

        /* ---------- IDirect3DSurface9 ---------- */

        case UMESHU_DXVK_OP_D3D9_SURF_GET_DESC: {
            auto* p = static_cast<umeshu_d3d9_surf_desc_params_t*>(raw_params);
            auto s = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_SURFACE);
            if (!s) return UMESHU_D3DERR_INVALIDCALL;
            auto* surf = static_cast<UmeshuIDirect3DSurface9*>(s->ptr);
            UMESHU_D3DSURFACE_DESC desc{};
            HRESULT hr = surf->lpVtbl->GetDesc(surf, &desc);
            if (SUCCEEDED(hr)) fromNativeSurfaceDesc(desc, p->out_desc);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_SURF_LOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_lock_rect_params_t*>(raw_params);
            auto s = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_SURFACE);
            if (!s) return UMESHU_D3DERR_INVALIDCALL;
            auto* surf = static_cast<UmeshuIDirect3DSurface9*>(s->ptr);

            UMESHU_D3DSURFACE_DESC desc{};
            if (FAILED(surf->lpVtbl->GetDesc(surf, &desc))) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            RECT r{};
            if (p->has_rect) toNativeRect(p->rect, r);
            UMESHU_D3DLOCKED_RECT lr{};
            HRESULT hr = surf->lpVtbl->LockRect(surf, &lr, p->has_rect ? &r : nullptr, p->flags);
            if (FAILED(hr)) return hr;

            const D3D9RectCopyLayout layout = computeLockedRectLayout(desc, lr.Pitch, p->has_rect ? &p->rect : nullptr);
            p->pitch = lr.Pitch;
            p->required_bytes = layout.required_bytes;

            const uintptr_t va = reinterpret_cast<uintptr_t>(lr.pBits);
            const bool fits_32bit = (static_cast<uint64_t>(va) < 0x100000000ULL) && (p->force_bounce == 0);
            if (fits_32bit) {
                p->direct_ptr = static_cast<uint64_t>(va);
                p->used_bounce = 0;
                {
                    std::lock_guard<std::mutex> lock(rt.mutex);
                    rt.active_locks[d3d9LockKey(p->object, 0)] =
                        ActiveD3D9Lock{lr.pBits, 0, layout.required_bytes, layout.pitch, layout.row_bytes, layout.rows, p->flags, false};
                }
                counters.map_direct.fetch_add(1, std::memory_order_relaxed);
                return UMESHU_D3D_OK;
            }

            if (p->bounce_ptr == 0 || p->bounce_capacity < layout.required_bytes) {
                surf->lpVtbl->UnlockRect(surf);
                p->direct_ptr = 0;
                p->used_bounce = 1;
                return E_OUTOFMEMORY;
            }

            void* guest_dst = reinterpret_cast<void*>(static_cast<uintptr_t>(p->bounce_ptr));
            if (!(p->flags & UMESHU_D3DLOCK_DISCARD) && layout.rows > 0 && layout.row_bytes > 0 && lr.pBits) {
                copyD3D9RectRows(guest_dst, lr.pBits, layout.pitch, layout.row_bytes, layout.rows);
            }
            p->direct_ptr = 0;
            p->used_bounce = 1;
            {
                std::lock_guard<std::mutex> lock(rt.mutex);
                rt.active_locks[d3d9LockKey(p->object, 0)] =
                    ActiveD3D9Lock{lr.pBits, p->bounce_ptr, layout.required_bytes, layout.pitch, layout.row_bytes, layout.rows, p->flags, true};
            }
            counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_SURF_UNLOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_unlock_rect_params_t*>(raw_params);
            auto s = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_SURFACE);
            if (!s) return UMESHU_D3DERR_INVALIDCALL;
            {
                std::lock_guard<std::mutex> lock(rt.mutex);
                auto it = rt.active_locks.find(d3d9LockKey(p->object, 0));
                if (it != rt.active_locks.end()) {
                    const ActiveD3D9Lock al = it->second;
                    if (al.used_bounce && !(al.flags & UMESHU_D3DLOCK_READONLY) &&
                        al.bounce_ptr && al.mapped_va && al.rows > 0 && al.row_bytes > 0) {
                        const void* src = reinterpret_cast<const void*>(static_cast<uintptr_t>(al.bounce_ptr));
                        copyD3D9RectRows(al.mapped_va, src, al.pitch, al.row_bytes, al.rows);
                    }
                    rt.active_locks.erase(it);
                }
            }
            auto* surf = static_cast<UmeshuIDirect3DSurface9*>(s->ptr);
            return surf->lpVtbl->UnlockRect(surf);
        }

        /* ---------- IDirect3DTexture9 ---------- */

        case UMESHU_DXVK_OP_D3D9_TEX_GET_LEVEL_COUNT: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto t = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            p->out_value = tex->lpVtbl->GetLevelCount(tex);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_TEX_GET_LEVEL_DESC: {
            auto* p = static_cast<umeshu_d3d9_surf_desc_params_t*>(raw_params);
            auto t = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            UMESHU_D3DSURFACE_DESC desc{};
            HRESULT hr = tex->lpVtbl->GetLevelDesc(tex, p->level, &desc);
            if (SUCCEEDED(hr)) fromNativeSurfaceDesc(desc, p->out_desc);
            return hr;
        }

        case UMESHU_DXVK_OP_D3D9_TEX_GET_SURFACE_LEVEL: {
            auto* p = static_cast<umeshu_d3d9_tex_surface_level_params_t*>(raw_params);
            auto t = handles.lookup(p->texture, UMESHU_DXVK_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            UmeshuIDirect3DSurface9* surf = nullptr;
            HRESULT hr = tex->lpVtbl->GetSurfaceLevel(tex, p->level, &surf);
            if (FAILED(hr) || !surf) return hr;
            p->out_surface = handles.insert(UMESHU_DXVK_KIND_D3D9_SURFACE, surf, releaseComD3D9);
            return p->out_surface ? UMESHU_D3D_OK : E_OUTOFMEMORY;
        }

        case UMESHU_DXVK_OP_D3D9_TEX_LOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_lock_rect_params_t*>(raw_params);
            auto t = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);

            UMESHU_D3DSURFACE_DESC desc{};
            if (FAILED(tex->lpVtbl->GetLevelDesc(tex, p->level, &desc))) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            RECT r{};
            if (p->has_rect) toNativeRect(p->rect, r);
            UMESHU_D3DLOCKED_RECT lr{};
            HRESULT hr = tex->lpVtbl->LockRect(tex, p->level, &lr, p->has_rect ? &r : nullptr, p->flags);
            if (FAILED(hr)) return hr;

            const D3D9RectCopyLayout layout = computeLockedRectLayout(desc, lr.Pitch, p->has_rect ? &p->rect : nullptr);
            p->pitch = lr.Pitch;
            p->required_bytes = layout.required_bytes;

            const uintptr_t va = reinterpret_cast<uintptr_t>(lr.pBits);
            const bool fits_32bit = (static_cast<uint64_t>(va) < 0x100000000ULL) && (p->force_bounce == 0);
            if (fits_32bit) {
                p->direct_ptr = static_cast<uint64_t>(va);
                p->used_bounce = 0;
                {
                    std::lock_guard<std::mutex> lock(rt.mutex);
                    rt.active_locks[d3d9LockKey(p->object, p->level)] =
                        ActiveD3D9Lock{lr.pBits, 0, layout.required_bytes, layout.pitch, layout.row_bytes, layout.rows, p->flags, false};
                }
                counters.map_direct.fetch_add(1, std::memory_order_relaxed);
                return UMESHU_D3D_OK;
            }

            if (p->bounce_ptr == 0 || p->bounce_capacity < layout.required_bytes) {
                tex->lpVtbl->UnlockRect(tex, p->level);
                p->direct_ptr = 0;
                p->used_bounce = 1;
                return E_OUTOFMEMORY;
            }

            void* guest_dst = reinterpret_cast<void*>(static_cast<uintptr_t>(p->bounce_ptr));
            if (!(p->flags & UMESHU_D3DLOCK_DISCARD) && layout.rows > 0 && layout.row_bytes > 0 && lr.pBits) {
                copyD3D9RectRows(guest_dst, lr.pBits, layout.pitch, layout.row_bytes, layout.rows);
            }
            p->direct_ptr = 0;
            p->used_bounce = 1;
            {
                std::lock_guard<std::mutex> lock(rt.mutex);
                rt.active_locks[d3d9LockKey(p->object, p->level)] =
                    ActiveD3D9Lock{lr.pBits, p->bounce_ptr, layout.required_bytes, layout.pitch, layout.row_bytes, layout.rows, p->flags, true};
            }
            counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_TEX_UNLOCK_RECT: {
            auto* p = static_cast<umeshu_d3d9_unlock_rect_params_t*>(raw_params);
            auto t = handles.lookup(p->object, UMESHU_DXVK_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            {
                std::lock_guard<std::mutex> lock(rt.mutex);
                auto it = rt.active_locks.find(d3d9LockKey(p->object, p->level));
                if (it != rt.active_locks.end()) {
                    const ActiveD3D9Lock al = it->second;
                    if (al.used_bounce && !(al.flags & UMESHU_D3DLOCK_READONLY) &&
                        al.bounce_ptr && al.mapped_va && al.rows > 0 && al.row_bytes > 0) {
                        const void* src = reinterpret_cast<const void*>(static_cast<uintptr_t>(al.bounce_ptr));
                        copyD3D9RectRows(al.mapped_va, src, al.pitch, al.row_bytes, al.rows);
                    }
                    rt.active_locks.erase(it);
                }
            }
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            return tex->lpVtbl->UnlockRect(tex, p->level);
        }

        case UMESHU_DXVK_OP_D3D9_TEX_ADD_DIRTY_RECT: {
            auto* p = static_cast<umeshu_d3d9_tex_add_dirty_rect_params_t*>(raw_params);
            auto t = handles.lookup(p->texture, UMESHU_DXVK_KIND_D3D9_TEXTURE);
            if (!t) return UMESHU_D3DERR_INVALIDCALL;
            RECT r{};
            if (p->has_rect) toNativeRect(p->rect, r);
            auto* tex = static_cast<UmeshuIDirect3DTexture9*>(t->ptr);
            return tex->lpVtbl->AddDirtyRect(tex, p->has_rect ? &r : nullptr);
        }

        /* ---------- IDirect3DVertexBuffer9 & IDirect3DIndexBuffer9 ---------- */

        case UMESHU_DXVK_OP_D3D9_BUF_LOCK: {
            auto* p = static_cast<umeshu_d3d9_buf_lock_params_t*>(raw_params);
            auto b = handles.lookup(p->buffer);
            if (!b || (b->kind != UMESHU_DXVK_KIND_D3D9_VERTEX_BUFFER && b->kind != UMESHU_DXVK_KIND_D3D9_INDEX_BUFFER)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            uint32_t total_size = 0;
            void* mapped_va = nullptr;
            HRESULT hr = UMESHU_D3DERR_INVALIDCALL;
            if (b->kind == UMESHU_DXVK_KIND_D3D9_VERTEX_BUFFER) {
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
            if (req == 0) {
                req = (p->offset_to_lock < total_size) ? static_cast<uint64_t>(total_size - p->offset_to_lock) : 0ULL;
            }
            p->required_bytes = req;

            const uintptr_t va = reinterpret_cast<uintptr_t>(mapped_va);
            const bool fits_32bit = (static_cast<uint64_t>(va) < 0x100000000ULL) && (p->force_bounce == 0);
            if (fits_32bit) {
                p->direct_ptr = static_cast<uint64_t>(va);
                p->used_bounce = 0;
                {
                    std::lock_guard<std::mutex> lock(rt.mutex);
                    rt.active_locks[d3d9LockKey(p->buffer, 0)] =
                        ActiveD3D9Lock{mapped_va, 0, req, 0, 0, 0, p->flags, false};
                }
                counters.map_direct.fetch_add(1, std::memory_order_relaxed);
                return UMESHU_D3D_OK;
            }

            if (p->bounce_ptr == 0 || p->bounce_capacity < req) {
                if (b->kind == UMESHU_DXVK_KIND_D3D9_VERTEX_BUFFER) {
                    auto* vb = static_cast<UmeshuIDirect3DVertexBuffer9*>(b->ptr);
                    vb->lpVtbl->Unlock(vb);
                } else {
                    auto* ib = static_cast<UmeshuIDirect3DIndexBuffer9*>(b->ptr);
                    ib->lpVtbl->Unlock(ib);
                }
                p->direct_ptr = 0;
                p->used_bounce = 1;
                return E_OUTOFMEMORY;
            }

            void* guest_dst = reinterpret_cast<void*>(static_cast<uintptr_t>(p->bounce_ptr));
            if (!(p->flags & (UMESHU_D3DLOCK_DISCARD | UMESHU_D3DLOCK_NOOVERWRITE)) && req > 0 && mapped_va) {
                std::memcpy(guest_dst, mapped_va, static_cast<size_t>(req));
            }
            p->direct_ptr = 0;
            p->used_bounce = 1;
            {
                std::lock_guard<std::mutex> lock(rt.mutex);
                rt.active_locks[d3d9LockKey(p->buffer, 0)] =
                    ActiveD3D9Lock{mapped_va, p->bounce_ptr, req, 0, 0, 0, p->flags, true};
            }
            counters.map_bounce.fetch_add(1, std::memory_order_relaxed);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_BUF_UNLOCK: {
            auto* p = static_cast<umeshu_d3d9_unlock_rect_params_t*>(raw_params);
            auto b = handles.lookup(p->object);
            if (!b || (b->kind != UMESHU_DXVK_KIND_D3D9_VERTEX_BUFFER && b->kind != UMESHU_DXVK_KIND_D3D9_INDEX_BUFFER)) {
                return UMESHU_D3DERR_INVALIDCALL;
            }
            {
                std::lock_guard<std::mutex> lock(rt.mutex);
                auto it = rt.active_locks.find(d3d9LockKey(p->object, 0));
                if (it != rt.active_locks.end()) {
                    const ActiveD3D9Lock al = it->second;
                    if (al.used_bounce && !(al.flags & UMESHU_D3DLOCK_READONLY) &&
                        al.bounce_ptr && al.mapped_va && al.byte_size > 0) {
                        const void* src = reinterpret_cast<const void*>(static_cast<uintptr_t>(al.bounce_ptr));
                        std::memcpy(al.mapped_va, src, static_cast<size_t>(al.byte_size));
                    }
                    rt.active_locks.erase(it);
                }
            }
            if (b->kind == UMESHU_DXVK_KIND_D3D9_VERTEX_BUFFER) {
                auto* vb = static_cast<UmeshuIDirect3DVertexBuffer9*>(b->ptr);
                return vb->lpVtbl->Unlock(vb);
            }
            auto* ib = static_cast<UmeshuIDirect3DIndexBuffer9*>(b->ptr);
            return ib->lpVtbl->Unlock(ib);
        }

        case UMESHU_DXVK_OP_D3D9_BUF_GET_DESC: {
            auto* p = static_cast<umeshu_d3d9_buf_desc_params_t*>(raw_params);
            auto b = handles.lookup(p->buffer);
            if (!b) return UMESHU_D3DERR_INVALIDCALL;
            std::memset(&p->out_desc, 0, sizeof(p->out_desc));
            if (b->kind == UMESHU_DXVK_KIND_D3D9_VERTEX_BUFFER) {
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
            if (b->kind == UMESHU_DXVK_KIND_D3D9_INDEX_BUFFER) {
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

        case UMESHU_DXVK_OP_D3D9_SB_CAPTURE: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto sb_obj = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_STATE_BLOCK);
            if (!sb_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* sb = static_cast<UmeshuIDirect3DStateBlock9*>(sb_obj->ptr);
            return sb->lpVtbl->Capture(sb);
        }

        case UMESHU_DXVK_OP_D3D9_SB_APPLY: {
            auto* p = static_cast<umeshu_d3d9_dev_simple_params_t*>(raw_params);
            auto sb_obj = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_STATE_BLOCK);
            if (!sb_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* sb = static_cast<UmeshuIDirect3DStateBlock9*>(sb_obj->ptr);
            return sb->lpVtbl->Apply(sb);
        }

        /* ---------- IDirect3DQuery9 ---------- */

        case UMESHU_DXVK_OP_D3D9_QUERY_GET_TYPE: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto q_obj = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_QUERY);
            if (!q_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* q = static_cast<UmeshuIDirect3DQuery9*>(q_obj->ptr);
            p->out_value = q->lpVtbl->GetType(q);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_QUERY_GET_DATA_SIZE: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto q_obj = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_QUERY);
            if (!q_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* q = static_cast<UmeshuIDirect3DQuery9*>(q_obj->ptr);
            p->out_value = q->lpVtbl->GetDataSize(q);
            return UMESHU_D3D_OK;
        }

        case UMESHU_DXVK_OP_D3D9_QUERY_ISSUE: {
            auto* p = static_cast<umeshu_d3d9_dev_u32_out_params_t*>(raw_params);
            auto q_obj = handles.lookup(p->device, UMESHU_DXVK_KIND_D3D9_QUERY);
            if (!q_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* q = static_cast<UmeshuIDirect3DQuery9*>(q_obj->ptr);
            return q->lpVtbl->Issue(q, p->in_value);
        }

        case UMESHU_DXVK_OP_D3D9_QUERY_GET_DATA: {
            auto* p = static_cast<umeshu_d3d9_query_get_data_params_t*>(raw_params);
            auto q_obj = handles.lookup(p->query, UMESHU_DXVK_KIND_D3D9_QUERY);
            if (!q_obj) return UMESHU_D3DERR_INVALIDCALL;
            auto* q = static_cast<UmeshuIDirect3DQuery9*>(q_obj->ptr);
            void* dst = p->data_ptr ? reinterpret_cast<void*>(static_cast<uintptr_t>(p->data_ptr)) : nullptr;
            return q->lpVtbl->GetData(q, dst, p->data_size, p->flags);
        }

        default:
            return E_NOTIMPL;
    }
}

} // namespace umeshu::dxvk_native
