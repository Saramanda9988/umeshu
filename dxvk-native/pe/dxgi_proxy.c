#include "proxy_common.h"

#include <stdlib.h>
#include <string.h>

typedef struct ProxyDxgiFactory {
    UmeshuProxyBase base;
    HWND assoc_hwnd;
} ProxyDxgiFactory;

typedef struct ProxyDxgiAdapter {
    UmeshuProxyBase base;
} ProxyDxgiAdapter;

typedef struct ProxyDxgiOutput {
    UmeshuProxyBase base;
} ProxyDxgiOutput;

typedef struct ProxyDxgiSwapChain {
    UmeshuProxyBase base;
    UINT last_present_count;
} ProxyDxgiSwapChain;

static const UmeshuIDXGIFactory1Vtbl g_factory_vtbl;
static const UmeshuIDXGIAdapter1Vtbl g_adapter_vtbl;
static const UmeshuIDXGIOutputVtbl   g_output_vtbl;
static const UmeshuIDXGISwapChainVtbl g_swapchain_vtbl;

static const GUID kIidId3d10Resource = {0x9b7e4c01,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};
static const GUID kIidId3d10Texture2D = {0x9b7e4c04,0x342c,0x4106,{0xa1,0x9f,0x4f,0x27,0x04,0xf6,0x89,0xf0}};

static void* wrap_d3d10_texture2d_cross_dll(umeshu_dxvk_handle_t handle, void* dev) {
#if defined(_WIN32) && !defined(UMESHU_DXVK_HOST_TEST)
    typedef void* (__cdecl *pfn_wrap10_t)(umeshu_dxvk_handle_t, void*);
    HMODULE mod = GetModuleHandleA("d3d10core.dll");
    if (!mod) mod = LoadLibraryA("d3d10core.dll");
    if (!mod) return NULL;
    pfn_wrap10_t fn = (pfn_wrap10_t)(void*)GetProcAddress(mod, "umeshu_wrap_d3d10_texture2d");
    return fn ? fn(handle, dev) : NULL;
#else
    umeshu_d3d10_tex2d_wrap_fn_t fn = umeshu_get_d3d10_tex2d_wrapper();
    return fn ? fn(handle, dev) : NULL;
#endif
}

static UmeshuID3D11Texture2D* wrap_texture2d_cross_dll(umeshu_dxvk_handle_t handle, UmeshuID3D11Device* dev) {
#if defined(_WIN32) && !defined(UMESHU_DXVK_HOST_TEST)
    typedef UmeshuID3D11Texture2D* (__cdecl *pfn_wrap_t)(umeshu_dxvk_handle_t, UmeshuID3D11Device*);
    HMODULE mod = GetModuleHandleA("d3d11.dll");
    if (!mod) mod = LoadLibraryA("d3d11.dll");
    if (!mod) return NULL;
    pfn_wrap_t fn = (pfn_wrap_t)(void*)GetProcAddress(mod, "umeshu_wrap_d3d11_texture2d");
    return fn ? fn(handle, dev) : NULL;
#else
    return umeshu_wrap_d3d11_texture2d(handle, dev);
#endif
}

static void fill_swapchain_desc_abi(
    const UMESHU_DXGI_SWAP_CHAIN_DESC* in,
    umeshu_dxgi_swapchain_desc_t* out)
{
    memset(out, 0, sizeof(*out));
    if (!in) return;
    out->buffer_desc.width = in->BufferDesc.Width;
    out->buffer_desc.height = in->BufferDesc.Height;
    out->buffer_desc.refresh_rate.numerator = in->BufferDesc.RefreshRate.Numerator;
    out->buffer_desc.refresh_rate.denominator = in->BufferDesc.RefreshRate.Denominator;
    out->buffer_desc.format = in->BufferDesc.Format;
    out->buffer_desc.scanline_ordering = in->BufferDesc.ScanlineOrdering;
    out->buffer_desc.scaling = in->BufferDesc.Scaling;
    out->sample_desc.count = in->SampleDesc.Count;
    out->sample_desc.quality = in->SampleDesc.Quality;
    out->buffer_usage = in->BufferUsage;
    out->buffer_count = in->BufferCount;
    out->output_window = (uint64_t)(uintptr_t)in->OutputWindow;
    out->windowed = in->Windowed ? 1u : 0u;
    out->swap_effect = in->SwapEffect;
    out->flags = in->Flags;
    umeshu_query_hwnd_size(in->OutputWindow, &out->client_width, &out->client_height);
    if (out->client_width == 0) out->client_width = in->BufferDesc.Width;
    if (out->client_height == 0) out->client_height = in->BufferDesc.Height;
}

static void fill_swapchain_desc_win(
    const umeshu_dxgi_swapchain_desc_t* in,
    UMESHU_DXGI_SWAP_CHAIN_DESC* out)
{
    memset(out, 0, sizeof(*out));
    out->BufferDesc.Width = in->buffer_desc.width;
    out->BufferDesc.Height = in->buffer_desc.height;
    out->BufferDesc.RefreshRate.Numerator = in->buffer_desc.refresh_rate.numerator;
    out->BufferDesc.RefreshRate.Denominator = in->buffer_desc.refresh_rate.denominator;
    out->BufferDesc.Format = in->buffer_desc.format;
    out->BufferDesc.ScanlineOrdering = in->buffer_desc.scanline_ordering;
    out->BufferDesc.Scaling = in->buffer_desc.scaling;
    out->SampleDesc.Count = in->sample_desc.count;
    out->SampleDesc.Quality = in->sample_desc.quality;
    out->BufferUsage = in->buffer_usage;
    out->BufferCount = in->buffer_count;
    out->OutputWindow = (HWND)(uintptr_t)in->output_window;
    out->Windowed = in->windowed ? TRUE : FALSE;
    out->SwapEffect = in->swap_effect;
    out->Flags = in->flags;
}

/* ---------- IDXGIOutput ---------- */

static HRESULT UMESHU_STDCALL output_qi(UmeshuIDXGIOutput* self, UmeshuRefIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (umeshu_guid_eq(riid, &UMESHU_IID_IUnknown) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIObject) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIOutput)) {
        *ppv = self;
        self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG UMESHU_STDCALL output_addref(UmeshuIDXGIOutput* self) {
    return (ULONG)umeshu_proxy_inc_ref(&((ProxyDxgiOutput*)self)->base.refcount);
}
static ULONG UMESHU_STDCALL output_release(UmeshuIDXGIOutput* self) {
    return umeshu_proxy_release_base(&((ProxyDxgiOutput*)self)->base);
}
static HRESULT UMESHU_STDCALL output_set_priv(UmeshuIDXGIOutput* s, UmeshuRefIID n, UINT sz, const void* d) { (void)s;(void)n;(void)sz;(void)d; return S_OK; }
static HRESULT UMESHU_STDCALL output_set_privi(UmeshuIDXGIOutput* s, UmeshuRefIID n, const void* u) { (void)s;(void)n;(void)u; return S_OK; }
static HRESULT UMESHU_STDCALL output_get_priv(UmeshuIDXGIOutput* s, UmeshuRefIID n, UINT* sz, void* d) { (void)s;(void)n;(void)sz;(void)d; return DXGI_ERROR_NOT_FOUND; }
static HRESULT UMESHU_STDCALL output_get_parent(UmeshuIDXGIOutput* s, UmeshuRefIID r, void** p) { (void)s;(void)r; if (p) *p = NULL; return E_NOTIMPL; }

static HRESULT UMESHU_STDCALL output_get_desc(UmeshuIDXGIOutput* self, UMESHU_DXGI_OUTPUT_DESC* pDesc) {
    if (!pDesc) return E_POINTER;
    umeshu_dxgi_output_get_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.output = ((ProxyDxgiOutput*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_OUTPUT_GET_DESC, &p, (uint32_t)sizeof(p));
    if (FAILED(hr)) return hr;
    memset(pDesc, 0, sizeof(*pDesc));
    memcpy(pDesc->DeviceName, p.desc.device_name, sizeof(pDesc->DeviceName));
    pDesc->DesktopCoordinates.left = p.desc.desktop_left;
    pDesc->DesktopCoordinates.top = p.desc.desktop_top;
    pDesc->DesktopCoordinates.right = p.desc.desktop_right;
    pDesc->DesktopCoordinates.bottom = p.desc.desktop_bottom;
    pDesc->AttachedToDesktop = p.desc.attached_to_desktop ? TRUE : FALSE;
    pDesc->Rotation = p.desc.rotation;
    pDesc->Monitor = (HMONITOR)(uintptr_t)p.desc.monitor_handle;
    return S_OK;
}
static HRESULT UMESHU_STDCALL output_get_modes(UmeshuIDXGIOutput* s, UINT f, UINT fl, UINT* n, UMESHU_DXGI_MODE_DESC* d) { (void)s;(void)f;(void)fl;(void)d; if (n) *n = 0; return S_OK; }
static HRESULT UMESHU_STDCALL output_find_mode(UmeshuIDXGIOutput* s, const UMESHU_DXGI_MODE_DESC* m, UMESHU_DXGI_MODE_DESC* c, void* dev) { (void)s;(void)dev; if (m && c) *c = *m; return S_OK; }
static HRESULT UMESHU_STDCALL output_wait_vblank(UmeshuIDXGIOutput* s) { (void)s; return S_OK; }
static HRESULT UMESHU_STDCALL output_take_own(UmeshuIDXGIOutput* s, void* d, BOOL e) { (void)s;(void)d;(void)e; return S_OK; }
static void    UMESHU_STDCALL output_rel_own(UmeshuIDXGIOutput* s) { (void)s; }
static HRESULT UMESHU_STDCALL output_stub1(UmeshuIDXGIOutput* s, void* a) { (void)s;(void)a; return E_NOTIMPL; }
static HRESULT UMESHU_STDCALL output_stub1c(UmeshuIDXGIOutput* s, const void* a) { (void)s;(void)a; return E_NOTIMPL; }

static const UmeshuIDXGIOutputVtbl g_output_vtbl = {
    output_qi, output_addref, output_release,
    output_set_priv, output_set_privi, output_get_priv, output_get_parent,
    output_get_desc, output_get_modes, output_find_mode, output_wait_vblank,
    output_take_own, output_rel_own, output_stub1, output_stub1c, output_stub1,
    output_stub1, output_stub1, output_stub1,
};

static UmeshuIDXGIOutput* wrap_dxgi_output(umeshu_dxvk_handle_t handle) {
    ProxyDxgiOutput* obj = (ProxyDxgiOutput*)calloc(1, sizeof(ProxyDxgiOutput));
    if (!obj) return NULL;
    obj->base.lpVtbl = &g_output_vtbl;
    obj->base.magic = UMESHU_PROXY_MAGIC;
    obj->base.kind = UMESHU_DXVK_KIND_DXGI_OUTPUT;
    obj->base.refcount = 1;
    obj->base.handle = handle;
    return (UmeshuIDXGIOutput*)obj;
}

/* ---------- IDXGISwapChain ---------- */

static HRESULT UMESHU_STDCALL sc_qi(UmeshuIDXGISwapChain* self, UmeshuRefIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (umeshu_guid_eq(riid, &UMESHU_IID_IUnknown) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIObject) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIDeviceSubObject) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGISwapChain)) {
        *ppv = self;
        self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG UMESHU_STDCALL sc_addref(UmeshuIDXGISwapChain* self) {
    return (ULONG)umeshu_proxy_inc_ref(&((ProxyDxgiSwapChain*)self)->base.refcount);
}
static ULONG UMESHU_STDCALL sc_release(UmeshuIDXGISwapChain* self) {
    return umeshu_proxy_release_base(&((ProxyDxgiSwapChain*)self)->base);
}
static HRESULT UMESHU_STDCALL sc_set_priv(UmeshuIDXGISwapChain* s, UmeshuRefIID n, UINT sz, const void* d) { (void)s;(void)n;(void)sz;(void)d; return S_OK; }
static HRESULT UMESHU_STDCALL sc_set_privi(UmeshuIDXGISwapChain* s, UmeshuRefIID n, const void* u) { (void)s;(void)n;(void)u; return S_OK; }
static HRESULT UMESHU_STDCALL sc_get_priv(UmeshuIDXGISwapChain* s, UmeshuRefIID n, UINT* sz, void* d) { (void)s;(void)n;(void)sz;(void)d; return DXGI_ERROR_NOT_FOUND; }
static HRESULT UMESHU_STDCALL sc_get_parent(UmeshuIDXGISwapChain* s, UmeshuRefIID r, void** p) { (void)s;(void)r; if (p) *p = NULL; return E_NOTIMPL; }

static HRESULT UMESHU_STDCALL sc_get_device(UmeshuIDXGISwapChain* self, UmeshuRefIID riid, void** ppDevice) {
    if (!ppDevice) return E_POINTER;
    *ppDevice = NULL;
    UmeshuID3D11Device* dev = (UmeshuID3D11Device*)((ProxyDxgiSwapChain*)self)->base.owner_device;
    if (!dev) return E_NOINTERFACE;
    return dev->lpVtbl->QueryInterface(dev, riid, ppDevice);
}

static HRESULT UMESHU_STDCALL sc_present(UmeshuIDXGISwapChain* self, UINT syncInterval, UINT flags) {
    ProxyDxgiSwapChain* sc = (ProxyDxgiSwapChain*)self;
    umeshu_dxgi_swapchain_present_params_t p;
    memset(&p, 0, sizeof(p));
    p.swapchain = sc->base.handle;
    p.sync_interval = syncInterval;
    p.flags = flags;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_SWAPCHAIN_PRESENT, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) sc->last_present_count++;
    return hr;
}

static HRESULT UMESHU_STDCALL sc_get_buffer(UmeshuIDXGISwapChain* self, UINT buffer, UmeshuRefIID riid, void** ppSurface) {
    if (!ppSurface) return E_POINTER;
    *ppSurface = NULL;
    ProxyDxgiSwapChain* sc = (ProxyDxgiSwapChain*)self;

    if (riid && (memcmp(riid, &kIidId3d10Texture2D, sizeof(GUID)) == 0 ||
                 memcmp(riid, &kIidId3d10Resource, sizeof(GUID)) == 0)) {
        umeshu_dxgi_swapchain_get_buffer_params_t p;
        memset(&p, 0, sizeof(p));
        p.swapchain = sc->base.handle;
        p.buffer_index = buffer;
        HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_SWAPCHAIN_GET_BUFFER, &p, (uint32_t)sizeof(p));
        if (FAILED(hr) || p.out_texture2d == UMESHU_DXVK_HANDLE_INVALID) return hr;
        void* tex10 = wrap_d3d10_texture2d_cross_dll(p.out_texture2d, sc->base.owner_device);
        if (!tex10) {
            umeshu_dxvk_ref_params_t rel;
            memset(&rel, 0, sizeof(rel));
            rel.handle = p.out_texture2d;
            umeshu_proxy_call(UMESHU_DXVK_OP_RELEASE, &rel, (uint32_t)sizeof(rel));
            return E_OUTOFMEMORY;
        }
        *ppSurface = tex10;
        return S_OK;
    }

    umeshu_dxgi_swapchain_get_buffer_params_t p;
    memset(&p, 0, sizeof(p));
    p.swapchain = sc->base.handle;
    p.buffer_index = buffer;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_SWAPCHAIN_GET_BUFFER, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || p.out_texture2d == UMESHU_DXVK_HANDLE_INVALID) return hr;

    UmeshuID3D11Texture2D* tex = wrap_texture2d_cross_dll(p.out_texture2d, (UmeshuID3D11Device*)sc->base.owner_device);
    if (!tex) {
        umeshu_dxvk_ref_params_t rel;
        memset(&rel, 0, sizeof(rel));
        rel.handle = p.out_texture2d;
        umeshu_proxy_call(UMESHU_DXVK_OP_RELEASE, &rel, (uint32_t)sizeof(rel));
        return E_OUTOFMEMORY;
    }
    hr = tex->lpVtbl->QueryInterface(tex, riid, ppSurface);
    tex->lpVtbl->Release(tex);
    return hr;
}

static HRESULT UMESHU_STDCALL sc_set_fullscreen(UmeshuIDXGISwapChain* self, BOOL fullscreen, UmeshuIDXGIOutput* pTarget) {
    umeshu_dxgi_swapchain_fullscreen_params_t p;
    memset(&p, 0, sizeof(p));
    p.swapchain = ((ProxyDxgiSwapChain*)self)->base.handle;
    p.target_output = umeshu_proxy_get_handle(pTarget, UMESHU_DXVK_KIND_DXGI_OUTPUT);
    p.fullscreen = fullscreen ? 1u : 0u;
    return umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_SWAPCHAIN_SET_FULLSCREEN, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL sc_get_fullscreen(UmeshuIDXGISwapChain* self, BOOL* pFullscreen, UmeshuIDXGIOutput** ppTarget) {
    umeshu_dxgi_swapchain_fullscreen_params_t p;
    memset(&p, 0, sizeof(p));
    p.swapchain = ((ProxyDxgiSwapChain*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_SWAPCHAIN_GET_FULLSCREEN, &p, (uint32_t)sizeof(p));
    if (FAILED(hr)) return hr;
    if (pFullscreen) *pFullscreen = p.fullscreen ? TRUE : FALSE;
    if (ppTarget) {
        *ppTarget = p.target_output ? wrap_dxgi_output(p.target_output) : NULL;
    } else if (p.target_output) {
        umeshu_dxvk_ref_params_t rel;
        memset(&rel, 0, sizeof(rel));
        rel.handle = p.target_output;
        umeshu_proxy_call(UMESHU_DXVK_OP_RELEASE, &rel, (uint32_t)sizeof(rel));
    }
    return S_OK;
}

static HRESULT UMESHU_STDCALL sc_get_desc(UmeshuIDXGISwapChain* self, UMESHU_DXGI_SWAP_CHAIN_DESC* pDesc) {
    if (!pDesc) return E_POINTER;
    umeshu_dxgi_swapchain_get_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.swapchain = ((ProxyDxgiSwapChain*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_SWAPCHAIN_GET_DESC, &p, (uint32_t)sizeof(p));
    if (FAILED(hr)) return hr;
    fill_swapchain_desc_win(&p.desc, pDesc);
    return S_OK;
}

static HRESULT UMESHU_STDCALL sc_resize_buffers(
    UmeshuIDXGISwapChain* self, UINT bufferCount, UINT width, UINT height, UINT newFormat, UINT flags)
{
    umeshu_dxgi_swapchain_resize_params_t p;
    memset(&p, 0, sizeof(p));
    p.swapchain = ((ProxyDxgiSwapChain*)self)->base.handle;
    p.buffer_count = bufferCount;
    p.width = width;
    p.height = height;
    p.new_format = newFormat;
    p.swapchain_flags = flags;
    return umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_SWAPCHAIN_RESIZE_BUFFERS, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL sc_resize_target(UmeshuIDXGISwapChain* s, const UMESHU_DXGI_MODE_DESC* m) { (void)s;(void)m; return S_OK; }
static HRESULT UMESHU_STDCALL sc_get_output(UmeshuIDXGISwapChain* s, UmeshuIDXGIOutput** o) { (void)s; if (o) *o = NULL; return E_NOTIMPL; }
static HRESULT UMESHU_STDCALL sc_get_stats(UmeshuIDXGISwapChain* s, void* st) { (void)s;(void)st; return E_NOTIMPL; }
static HRESULT UMESHU_STDCALL sc_get_last_present(UmeshuIDXGISwapChain* self, UINT* pCount) {
    if (!pCount) return E_POINTER;
    *pCount = ((ProxyDxgiSwapChain*)self)->last_present_count;
    return S_OK;
}

static const UmeshuIDXGISwapChainVtbl g_swapchain_vtbl = {
    sc_qi, sc_addref, sc_release,
    sc_set_priv, sc_set_privi, sc_get_priv, sc_get_parent,
    sc_get_device, sc_present, sc_get_buffer, sc_set_fullscreen, sc_get_fullscreen,
    sc_get_desc, sc_resize_buffers, sc_resize_target, sc_get_output, sc_get_stats, sc_get_last_present,
};

UMESHU_DLL_EXPORT UmeshuIDXGISwapChain* umeshu_wrap_dxgi_swapchain(
    umeshu_dxvk_handle_t handle, UmeshuID3D11Device* device)
{
    ProxyDxgiSwapChain* sc = (ProxyDxgiSwapChain*)calloc(1, sizeof(ProxyDxgiSwapChain));
    if (!sc) return NULL;
    sc->base.lpVtbl = &g_swapchain_vtbl;
    sc->base.magic = UMESHU_PROXY_MAGIC;
    sc->base.kind = UMESHU_DXVK_KIND_DXGI_SWAPCHAIN;
    sc->base.refcount = 1;
    sc->base.handle = handle;
    sc->base.owner_device = device;
    return (UmeshuIDXGISwapChain*)sc;
}

/* ---------- IDXGIAdapter / IDXGIAdapter1 ---------- */

static HRESULT UMESHU_STDCALL adapter_qi(UmeshuIDXGIAdapter1* self, UmeshuRefIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (umeshu_guid_eq(riid, &UMESHU_IID_IUnknown) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIObject) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIAdapter) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIAdapter1)) {
        *ppv = self;
        self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG UMESHU_STDCALL adapter_addref(UmeshuIDXGIAdapter1* self) {
    return (ULONG)umeshu_proxy_inc_ref(&((ProxyDxgiAdapter*)self)->base.refcount);
}
static ULONG UMESHU_STDCALL adapter_release(UmeshuIDXGIAdapter1* self) {
    return umeshu_proxy_release_base(&((ProxyDxgiAdapter*)self)->base);
}
static HRESULT UMESHU_STDCALL adapter_set_priv(UmeshuIDXGIAdapter1* s, UmeshuRefIID n, UINT sz, const void* d) { (void)s;(void)n;(void)sz;(void)d; return S_OK; }
static HRESULT UMESHU_STDCALL adapter_set_privi(UmeshuIDXGIAdapter1* s, UmeshuRefIID n, const void* u) { (void)s;(void)n;(void)u; return S_OK; }
static HRESULT UMESHU_STDCALL adapter_get_priv(UmeshuIDXGIAdapter1* s, UmeshuRefIID n, UINT* sz, void* d) { (void)s;(void)n;(void)sz;(void)d; return DXGI_ERROR_NOT_FOUND; }
static HRESULT UMESHU_STDCALL adapter_get_parent(UmeshuIDXGIAdapter1* s, UmeshuRefIID r, void** p) { (void)s;(void)r; if (p) *p = NULL; return E_NOTIMPL; }

static HRESULT UMESHU_STDCALL adapter_enum_outputs(UmeshuIDXGIAdapter1* self, UINT idx, UmeshuIDXGIOutput** ppOutput) {
    if (!ppOutput) return E_POINTER;
    *ppOutput = NULL;
    umeshu_dxgi_enum_outputs_params_t p;
    memset(&p, 0, sizeof(p));
    p.adapter = ((ProxyDxgiAdapter*)self)->base.handle;
    p.output_index = idx;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_ADAPTER_ENUM_OUTPUTS, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_output) return hr;
    *ppOutput = wrap_dxgi_output(p.out_output);
    return *ppOutput ? S_OK : E_OUTOFMEMORY;
}

static HRESULT UMESHU_STDCALL adapter_get_desc1(UmeshuIDXGIAdapter1* self, UMESHU_DXGI_ADAPTER_DESC1* pDesc) {
    if (!pDesc) return E_POINTER;
    umeshu_dxgi_adapter_get_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.adapter = ((ProxyDxgiAdapter*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_ADAPTER_GET_DESC, &p, (uint32_t)sizeof(p));
    if (FAILED(hr)) return hr;
    memset(pDesc, 0, sizeof(*pDesc));
    memcpy(pDesc->Description, p.desc.description, sizeof(pDesc->Description));
    pDesc->VendorId = p.desc.vendor_id;
    pDesc->DeviceId = p.desc.device_id;
    pDesc->SubSysId = p.desc.sub_sys_id;
    pDesc->Revision = p.desc.revision;
    pDesc->DedicatedVideoMemory = (SIZE_T)p.desc.dedicated_video_memory;
    pDesc->DedicatedSystemMemory = (SIZE_T)p.desc.dedicated_system_memory;
    pDesc->SharedSystemMemory = (SIZE_T)p.desc.shared_system_memory;
    pDesc->AdapterLuid.LowPart = p.desc.adapter_luid_low;
    pDesc->AdapterLuid.HighPart = p.desc.adapter_luid_high;
    pDesc->Flags = p.desc.flags;
    return S_OK;
}

static HRESULT UMESHU_STDCALL adapter_get_desc(UmeshuIDXGIAdapter1* self, UMESHU_DXGI_ADAPTER_DESC* pDesc) {
    if (!pDesc) return E_POINTER;
    UMESHU_DXGI_ADAPTER_DESC1 d1;
    HRESULT hr = adapter_get_desc1(self, &d1);
    if (FAILED(hr)) return hr;
    memcpy(pDesc, &d1, sizeof(*pDesc));
    return S_OK;
}

static HRESULT UMESHU_STDCALL adapter_check_iface(UmeshuIDXGIAdapter1* s, UmeshuRefIID n, int64_t* ver) {
    (void)s;
    (void)n;
    if (ver) *ver = 1;
    return S_OK;
}

static const UmeshuIDXGIAdapter1Vtbl g_adapter_vtbl = {
    adapter_qi, adapter_addref, adapter_release,
    adapter_set_priv, adapter_set_privi, adapter_get_priv, adapter_get_parent,
    adapter_enum_outputs, adapter_get_desc, adapter_check_iface, adapter_get_desc1,
};

/* ---------- IDXGIFactory / IDXGIFactory1 ---------- */

static HRESULT UMESHU_STDCALL factory_qi(UmeshuIDXGIFactory1* self, UmeshuRefIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (umeshu_guid_eq(riid, &UMESHU_IID_IUnknown) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIObject) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIFactory) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIFactory1)) {
        *ppv = self;
        self->lpVtbl->AddRef(self);
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG UMESHU_STDCALL factory_addref(UmeshuIDXGIFactory1* self) {
    return (ULONG)umeshu_proxy_inc_ref(&((ProxyDxgiFactory*)self)->base.refcount);
}
static ULONG UMESHU_STDCALL factory_release(UmeshuIDXGIFactory1* self) {
    return umeshu_proxy_release_base(&((ProxyDxgiFactory*)self)->base);
}
static HRESULT UMESHU_STDCALL factory_set_priv(UmeshuIDXGIFactory1* s, UmeshuRefIID n, UINT sz, const void* d) { (void)s;(void)n;(void)sz;(void)d; return S_OK; }
static HRESULT UMESHU_STDCALL factory_set_privi(UmeshuIDXGIFactory1* s, UmeshuRefIID n, const void* u) { (void)s;(void)n;(void)u; return S_OK; }
static HRESULT UMESHU_STDCALL factory_get_priv(UmeshuIDXGIFactory1* s, UmeshuRefIID n, UINT* sz, void* d) { (void)s;(void)n;(void)sz;(void)d; return DXGI_ERROR_NOT_FOUND; }
static HRESULT UMESHU_STDCALL factory_get_parent(UmeshuIDXGIFactory1* s, UmeshuRefIID r, void** p) { (void)s;(void)r; if (p) *p = NULL; return E_NOTIMPL; }

static HRESULT UMESHU_STDCALL factory_enum_adapters1(UmeshuIDXGIFactory1* self, UINT idx, UmeshuIDXGIAdapter1** ppAdapter) {
    if (!ppAdapter) return E_POINTER;
    *ppAdapter = NULL;
    umeshu_dxgi_enum_adapters_params_t p;
    memset(&p, 0, sizeof(p));
    p.factory = ((ProxyDxgiFactory*)self)->base.handle;
    p.adapter_index = idx;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_FACTORY_ENUM_ADAPTERS, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_adapter) return hr;
    ProxyDxgiAdapter* adapter = (ProxyDxgiAdapter*)calloc(1, sizeof(ProxyDxgiAdapter));
    if (!adapter) {
        umeshu_dxvk_ref_params_t rel;
        memset(&rel, 0, sizeof(rel));
        rel.handle = p.out_adapter;
        umeshu_proxy_call(UMESHU_DXVK_OP_RELEASE, &rel, (uint32_t)sizeof(rel));
        return E_OUTOFMEMORY;
    }
    adapter->base.lpVtbl = &g_adapter_vtbl;
    adapter->base.magic = UMESHU_PROXY_MAGIC;
    adapter->base.kind = UMESHU_DXVK_KIND_DXGI_ADAPTER;
    adapter->base.refcount = 1;
    adapter->base.handle = p.out_adapter;
    *ppAdapter = (UmeshuIDXGIAdapter1*)adapter;
    return S_OK;
}

static HRESULT UMESHU_STDCALL factory_make_window_assoc(UmeshuIDXGIFactory1* self, HWND hwnd, UINT flags) {
    ProxyDxgiFactory* f = (ProxyDxgiFactory*)self;
    f->assoc_hwnd = hwnd;
    umeshu_dxgi_make_window_assoc_params_t p;
    memset(&p, 0, sizeof(p));
    p.factory = f->base.handle;
    p.hwnd = (uint64_t)(uintptr_t)hwnd;
    p.flags = flags;
    return umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_FACTORY_MAKE_WINDOW_ASSOC, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL factory_get_window_assoc(UmeshuIDXGIFactory1* self, HWND* pHwnd) {
    if (!pHwnd) return E_POINTER;
    *pHwnd = ((ProxyDxgiFactory*)self)->assoc_hwnd;
    return S_OK;
}

static HRESULT UMESHU_STDCALL factory_create_swapchain(
    UmeshuIDXGIFactory1* self, void* pDevice, UMESHU_DXGI_SWAP_CHAIN_DESC* pDesc, UmeshuIDXGISwapChain** ppSwapChain)
{
    if (!ppSwapChain || !pDesc || !pDevice) return E_INVALIDARG;
    *ppSwapChain = NULL;
    umeshu_dxvk_handle_t dev_h = umeshu_proxy_get_handle(pDevice, UMESHU_DXVK_KIND_D3D11_DEVICE);
    if (!dev_h) dev_h = umeshu_proxy_get_handle(pDevice, UMESHU_DXVK_KIND_D3D10_DEVICE);
    if (!dev_h) return E_INVALIDARG;

    umeshu_dxgi_create_swapchain_params_t p;
    memset(&p, 0, sizeof(p));
    p.factory = ((ProxyDxgiFactory*)self)->base.handle;
    p.device = dev_h;
    fill_swapchain_desc_abi(pDesc, &p.desc);
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_FACTORY_CREATE_SWAPCHAIN, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_swapchain) return hr;

    *ppSwapChain = umeshu_wrap_dxgi_swapchain(p.out_swapchain, (UmeshuID3D11Device*)pDevice);
    if (!*ppSwapChain) {
        umeshu_dxvk_ref_params_t rel;
        memset(&rel, 0, sizeof(rel));
        rel.handle = p.out_swapchain;
        umeshu_proxy_call(UMESHU_DXVK_OP_RELEASE, &rel, (uint32_t)sizeof(rel));
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

static HRESULT UMESHU_STDCALL factory_create_sw_adapter(UmeshuIDXGIFactory1* s, HMODULE m, UmeshuIDXGIAdapter1** a) {
    (void)s; (void)m; if (a) *a = NULL; return E_NOTIMPL;
}
static BOOL UMESHU_STDCALL factory_is_current(UmeshuIDXGIFactory1* s) { (void)s; return TRUE; }

static const UmeshuIDXGIFactory1Vtbl g_factory_vtbl = {
    factory_qi, factory_addref, factory_release,
    factory_set_priv, factory_set_privi, factory_get_priv, factory_get_parent,
    factory_enum_adapters1, factory_make_window_assoc, factory_get_window_assoc,
    factory_create_swapchain, factory_create_sw_adapter,
    factory_enum_adapters1, factory_is_current,
};

static HRESULT create_dxgi_factory_common(UINT flags, UINT version, UmeshuRefIID riid, void** ppFactory) {
    if (!ppFactory) return E_POINTER;
    *ppFactory = NULL;

    umeshu_dxgi_create_factory_params_t p;
    memset(&p, 0, sizeof(p));
    p.flags = flags;
    p.factory_version = version;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_CREATE_FACTORY, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_factory) return hr;

    ProxyDxgiFactory* f = (ProxyDxgiFactory*)calloc(1, sizeof(ProxyDxgiFactory));
    if (!f) {
        umeshu_dxvk_ref_params_t rel;
        memset(&rel, 0, sizeof(rel));
        rel.handle = p.out_factory;
        umeshu_proxy_call(UMESHU_DXVK_OP_RELEASE, &rel, (uint32_t)sizeof(rel));
        return E_OUTOFMEMORY;
    }
    f->base.lpVtbl = &g_factory_vtbl;
    f->base.magic = UMESHU_PROXY_MAGIC;
    f->base.kind = UMESHU_DXVK_KIND_DXGI_FACTORY;
    f->base.refcount = 1;
    f->base.handle = p.out_factory;

    hr = ((UmeshuIDXGIFactory1*)f)->lpVtbl->QueryInterface((UmeshuIDXGIFactory1*)f, riid, ppFactory);
    ((UmeshuIDXGIFactory1*)f)->lpVtbl->Release((UmeshuIDXGIFactory1*)f);
    return hr;
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL CreateDXGIFactory(UmeshuRefIID riid, void** ppFactory) {
    return create_dxgi_factory_common(0, 0, riid, ppFactory);
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL CreateDXGIFactory1(UmeshuRefIID riid, void** ppFactory) {
    return create_dxgi_factory_common(0, 1, riid, ppFactory);
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL CreateDXGIFactory2(UINT flags, UmeshuRefIID riid, void** ppFactory) {
    return create_dxgi_factory_common(flags, 2, riid, ppFactory);
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL DXGIDeclareAdapterRemovalSupport(void) {
    return S_OK;
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL DXGIGetDebugInterface1(UINT flags, UmeshuRefIID riid, void** ppDebug) {
    (void)flags; (void)riid;
    if (ppDebug) *ppDebug = NULL;
    return E_NOINTERFACE;
}

#if defined(_WIN32) && !defined(UMESHU_DXVK_HOST_TEST)
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
#endif
