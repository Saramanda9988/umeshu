#include "umeshu_dxmt_d3d9_abi.h"
#include "umeshu_dxmt_d3d9_defs.h"
#include "d3d_device_cache.h"

#include <stdlib.h>
#include <string.h>

#define UMESHU_D3D9_MAX_DECL_ELEMS 32u

typedef struct ProxyD3d9Object {
    UmeshuProxyBase base;
    struct ProxyD3d9Object* parent_texture;
    union {
        D3DDeviceCache* cache;
        D3DChainKey chain;
        D3DBackBuffer back_buffer;
    };
    uint32_t is_ex;
    DWORD    priority;
    DWORD    lod;
    UINT     autogen_filter;
    UINT     query_type;
    UINT     decl_count;
    UMESHU_D3DVERTEXELEMENT9 decl_elems[UMESHU_D3D9_MAX_DECL_ELEMS];
    BOOL     swvp;
    FLOAT    npatch_mode;
    UINT     max_frame_latency;
    INT      gpu_thread_priority;
    HWND focus_window;
    struct ProxyD3d9Object* implicit_swapchain; /* weak, guarded by cache->lock */
    UMESHU_D3DPRESENT_PARAMETERS cached_pp;
    uint32_t* shader_tokens;
    UINT      shader_dwords;
} ProxyD3d9Object;

static void activate_fullscreen(const UMESHU_D3DPRESENT_PARAMETERS* pp, HWND focus) {
#if defined(_WIN32) && !defined(UMESHU_DXMT_HOST_TEST)
    if (pp->Windowed) return;
    HWND device = pp->hDeviceWindow ? pp->hDeviceWindow : focus;
    if (device) ShowWindow(device, SW_SHOWNORMAL);
    if (focus || device) SetForegroundWindow(focus ? focus : device);
#else
    (void)pp;
    (void)focus;
#endif
}

static const UmeshuIDirect3D9ExVtbl               g_d3d9_vtbl;
static const UmeshuIDirect3DDevice9ExVtbl         g_device_vtbl;
static const UmeshuIDirect3DSwapChain9ExVtbl      g_swapchain_vtbl;
static const UmeshuIDirect3DSurface9Vtbl          g_surface_vtbl;
static const UmeshuIDirect3DTexture9Vtbl          g_texture_vtbl;
static const UmeshuIDirect3DVertexBuffer9Vtbl     g_vb_vtbl;
static const UmeshuIDirect3DIndexBuffer9Vtbl      g_ib_vtbl;
static const UmeshuIDirect3DVertexDeclaration9Vtbl g_vdecl_vtbl;
static const UmeshuIDirect3DVertexShader9Vtbl     g_vs_vtbl;
static const UmeshuIDirect3DPixelShader9Vtbl      g_ps_vtbl;
static const UmeshuIDirect3DStateBlock9Vtbl       g_sb_vtbl;
static const UmeshuIDirect3DQuery9Vtbl            g_query_vtbl;

static ProxyD3d9Object* alloc_d3d9_obj(
    const void* vtbl, uint32_t kind, umeshu_dxmt_handle_t handle, void* owner_dev, uint32_t is_ex)
{
    ProxyD3d9Object* obj = (ProxyD3d9Object*)calloc(1, sizeof(ProxyD3d9Object));
    if (!obj) return NULL;
    if (kind == UMESHU_DXMT_KIND_D3D9_DEVICE) {
        obj->cache = calloc(1, sizeof(*obj->cache));
        if (!obj->cache || !cache_init(obj->cache)) {
            free(obj->cache);
            free(obj);
            return NULL;
        }
    }
    obj->base.lpVtbl = vtbl;
    obj->base.magic = UMESHU_PROXY_MAGIC;
    obj->base.kind = kind;
    obj->base.refcount = 1;
    obj->base.handle = handle;
    obj->base.owner_device = owner_dev;
    if (kind == UMESHU_DXMT_KIND_D3D9_SURFACE || kind == UMESHU_DXMT_KIND_D3D9_TEXTURE)
        umeshu_proxy_inc_ref(&((ProxyD3d9Object*)owner_dev)->base.refcount);
    obj->is_ex = is_ex;
    obj->autogen_filter = UMESHU_D3DTEXF_LINEAR;
    obj->max_frame_latency = 3;
    return obj;
}

static void release_raw_handle(umeshu_dxmt_handle_t h) {
    if (h == UMESHU_DXMT_HANDLE_INVALID) return;
    umeshu_dxmt_ref_params_t p;
    memset(&p, 0, sizeof(p));
    p.handle = h;
    umeshu_proxy_call(UMESHU_DXMT_OP_RELEASE, &p, (uint32_t)sizeof(p));
}

static void pack_present_params(
    const UMESHU_D3DPRESENT_PARAMETERS* in,
    HWND fallback_hwnd,
    umeshu_d3d9_present_params_t* out)
{
    memset(out, 0, sizeof(*out));
    if (!in) return;
    out->back_buffer_width = in->BackBufferWidth;
    out->back_buffer_height = in->BackBufferHeight;
    out->back_buffer_format = in->BackBufferFormat;
    out->back_buffer_count = in->BackBufferCount;
    out->multi_sample_type = in->MultiSampleType;
    out->multi_sample_quality = in->MultiSampleQuality;
    out->swap_effect = in->SwapEffect;
    out->windowed = in->Windowed ? 1u : 0u;
    out->device_window = (uint64_t)(uintptr_t)in->hDeviceWindow;
    out->enable_auto_depth_stencil = in->EnableAutoDepthStencil ? 1u : 0u;
    out->auto_depth_stencil_format = in->AutoDepthStencilFormat;
    out->flags = in->Flags;
    out->fullscreen_refresh_rate_hz = in->FullScreen_RefreshRateInHz;
    out->presentation_interval = in->PresentationInterval;

    HWND wnd = in->hDeviceWindow ? in->hDeviceWindow : fallback_hwnd;
    uint32_t cw = 0, ch = 0;
    umeshu_query_hwnd_size(wnd, &cw, &ch);
    out->client_width = cw ? cw : in->BackBufferWidth;
    out->client_height = ch ? ch : in->BackBufferHeight;
}

static void unpack_present_params(
    const umeshu_d3d9_present_params_t* in,
    UMESHU_D3DPRESENT_PARAMETERS* out)
{
    if (!in || !out) return;
    memset(out, 0, sizeof(*out));
    out->BackBufferWidth = in->back_buffer_width;
    out->BackBufferHeight = in->back_buffer_height;
    out->BackBufferFormat = in->back_buffer_format;
    out->BackBufferCount = in->back_buffer_count;
    out->MultiSampleType = in->multi_sample_type;
    out->MultiSampleQuality = in->multi_sample_quality;
    out->SwapEffect = in->swap_effect;
    out->hDeviceWindow = (HWND)(uintptr_t)in->device_window;
    out->Windowed = in->windowed ? TRUE : FALSE;
    out->EnableAutoDepthStencil = in->enable_auto_depth_stencil ? TRUE : FALSE;
    out->AutoDepthStencilFormat = in->auto_depth_stencil_format;
    out->Flags = in->flags;
    out->FullScreen_RefreshRateInHz = in->fullscreen_refresh_rate_hz;
    out->PresentationInterval = in->presentation_interval;
}

static void unpack_surface_desc(const umeshu_d3d9_surface_desc_t* in, UMESHU_D3DSURFACE_DESC* out) {
    out->Format = in->format;
    out->Type = in->type;
    out->Usage = in->usage;
    out->Pool = in->pool;
    out->MultiSampleType = in->multi_sample_type;
    out->MultiSampleQuality = in->multi_sample_quality;
    out->Width = in->width;
    out->Height = in->height;
}

static uint32_t measure_shader_dwords(const DWORD* fn) {
    if (!fn) return 0;
    uint32_t idx = 1u;
    const uint32_t max_dwords = 65536u;
    while (idx < max_dwords) {
        DWORD tok = fn[idx++];
        if (tok == 0x0000FFFFu) {
            break;
        }
        if ((tok & 0xFFFFu) == 0xFFFEu) {
            uint32_t skip = (tok >> 16) & 0x7FFFu;
            if (idx + skip >= max_dwords) {
                idx = max_dwords;
                break;
            }
            idx += skip;
        }
    }
    return idx;
}

/* ---------- Common IUnknown + Resource helpers ---------- */

static ULONG UMESHU_STDCALL d3d9_common_addref(void* self) {
    return (ULONG)umeshu_proxy_inc_ref(&((ProxyD3d9Object*)self)->base.refcount);
}

static ULONG UMESHU_STDCALL d3d9_common_release(void* self) {
    ProxyD3d9Object* obj = self;
    if (!obj) return 0;
    if (obj->base.kind == UMESHU_DXMT_KIND_D3D9_DEVICE) {
        D3DDeviceCache* cache = obj->cache;
        ULONG refs = umeshu_proxy_release_base(&obj->base);
        if (!refs) {
            /* Every live backbuffer holds its device, never the reverse. */
            cache_destroy(cache);
            free(cache);
        }
        return refs;
    }
    if (obj->base.kind == UMESHU_DXMT_KIND_D3D9_STATE_BLOCK) {
        void* device = obj->base.owner_device;
        ULONG refs = umeshu_proxy_release_base(&obj->base);
        if (!refs) d3d9_common_release(device);
        return refs;
    }
    if (obj->base.kind == UMESHU_DXMT_KIND_D3D9_TEXTURE ||
        (obj->base.kind == UMESHU_DXMT_KIND_D3D9_SURFACE && !obj->back_buffer.proxy)) {
        void* device = obj->base.owner_device;
        void* texture = obj->parent_texture;
        ULONG refs = umeshu_proxy_release_base(&obj->base);
        if (!refs) {
            if (texture) d3d9_common_release(texture);
            d3d9_common_release(device);
        }
        return refs;
    }
    int buffer = obj->base.kind == UMESHU_DXMT_KIND_D3D9_SURFACE && obj->back_buffer.proxy;
    if (buffer || obj->base.kind == UMESHU_DXMT_KIND_D3D9_SWAPCHAIN) {
        ProxyD3d9Object* device = obj->base.owner_device;
        D3DDeviceCache* cache = device->cache;
        cache_lock(cache);
        ULONG refs = (ULONG)umeshu_proxy_dec_ref(&obj->base.refcount);
        if (!refs) {
            if (device->implicit_swapchain == obj) device->implicit_swapchain = NULL;
            if (buffer) detach_buffers_locked(cache, &obj->back_buffer, 0);
            else if (obj->chain.additional) detach_buffers_locked(cache, NULL, obj->chain.additional);
        }
        cache_unlock(cache);
        if (!refs) {
            if (buffer) umeshu_bounce_release_for_resource(obj->base.handle);
            release_raw_handle(obj->base.handle);
            free(obj);
            d3d9_common_release(device);
        }
        return refs;
    }
    if (obj->shader_tokens) {
        int32_t rc = umeshu_proxy_dec_ref(&obj->base.refcount);
        if (rc <= 0) {
            free(obj->shader_tokens);
            obj->shader_tokens = NULL;
            if (obj->base.handle != UMESHU_DXMT_HANDLE_INVALID) {
                release_raw_handle(obj->base.handle);
                obj->base.handle = UMESHU_DXMT_HANDLE_INVALID;
            }
            obj->base.magic = 0;
            free(obj);
            return 0;
        }
        return (ULONG)rc;
    }
    return umeshu_proxy_release_base(&obj->base);
}

static HRESULT UMESHU_STDCALL d3d9_common_qi(void* self, UmeshuRefIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    ProxyD3d9Object* o = (ProxyD3d9Object*)self;
    int match = umeshu_guid_eq(riid, &UMESHU_IID_IUnknown);
    switch (o->base.kind) {
        case UMESHU_DXMT_KIND_D3D9_INTERFACE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3D9) ||
                    (o->is_ex && umeshu_guid_eq(riid, &UMESHU_IID_IDirect3D9Ex));
            break;
        case UMESHU_DXMT_KIND_D3D9_DEVICE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DDevice9) ||
                    (o->is_ex && umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DDevice9Ex));
            break;
        case UMESHU_DXMT_KIND_D3D9_SWAPCHAIN:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DSwapChain9) ||
                    (o->is_ex && umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DSwapChain9Ex));
            break;
        case UMESHU_DXMT_KIND_D3D9_SURFACE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DResource9) ||
                    umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DSurface9);
            break;
        case UMESHU_DXMT_KIND_D3D9_TEXTURE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DResource9) ||
                    umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DBaseTexture9) ||
                    umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DTexture9);
            break;
        case UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DResource9) ||
                    umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DVertexBuffer9);
            break;
        case UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DResource9) ||
                    umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DIndexBuffer9);
            break;
        case UMESHU_DXMT_KIND_D3D9_VERTEX_DECL:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DVertexDeclaration9);
            break;
        case UMESHU_DXMT_KIND_D3D9_VERTEX_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DVertexShader9);
            break;
        case UMESHU_DXMT_KIND_D3D9_PIXEL_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DPixelShader9);
            break;
        case UMESHU_DXMT_KIND_D3D9_STATE_BLOCK:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DStateBlock9);
            break;
        case UMESHU_DXMT_KIND_D3D9_QUERY:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DQuery9);
            break;
        default:
            break;
    }
    if (!match) return E_NOINTERFACE;
    *ppv = self;
    d3d9_common_addref(self);
    return S_OK;
}

static HRESULT UMESHU_STDCALL child_get_device(void* self, UmeshuIDirect3DDevice9** ppDevice) {
    if (!ppDevice) return UMESHU_D3DERR_INVALIDCALL;
    UmeshuIDirect3DDevice9* dev = (UmeshuIDirect3DDevice9*)((ProxyD3d9Object*)self)->base.owner_device;
    *ppDevice = dev;
    if (dev) dev->lpVtbl->AddRef(dev);
    return dev ? UMESHU_D3D_OK : UMESHU_D3DERR_INVALIDCALL;
}

static HRESULT UMESHU_STDCALL res_set_priv(void* s, UmeshuRefIID g, const void* d, DWORD sz, DWORD f) {
    (void)s; (void)g; (void)d; (void)sz; (void)f; return UMESHU_D3D_OK;
}
static HRESULT UMESHU_STDCALL res_get_priv(void* s, UmeshuRefIID g, void* d, DWORD* sz) {
    (void)s; (void)g; (void)d; (void)sz; return UMESHU_D3DERR_NOTFOUND;
}
static HRESULT UMESHU_STDCALL res_free_priv(void* s, UmeshuRefIID g) {
    (void)s; (void)g; return UMESHU_D3D_OK;
}
static DWORD UMESHU_STDCALL res_set_prio(void* s, DWORD prio) {
    ProxyD3d9Object* o = (ProxyD3d9Object*)s;
    DWORD prev = o->priority;
    o->priority = prio;
    return prev;
}
static DWORD UMESHU_STDCALL res_get_prio(void* s) { return ((ProxyD3d9Object*)s)->priority; }
static void  UMESHU_STDCALL res_preload(void* s) { (void)s; }
static UINT  UMESHU_STDCALL res_get_type(void* s) {
    switch (((ProxyD3d9Object*)s)->base.kind) {
        case UMESHU_DXMT_KIND_D3D9_SURFACE:       return UMESHU_D3DRTYPE_SURFACE;
        case UMESHU_DXMT_KIND_D3D9_TEXTURE:       return UMESHU_D3DRTYPE_TEXTURE;
        case UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER: return UMESHU_D3DRTYPE_VERTEXBUFFER;
        case UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER:  return UMESHU_D3DRTYPE_INDEXBUFFER;
        default:                                  return UMESHU_D3DRTYPE_SURFACE;
    }
}

/* ---------- Shared LockRect (Surface & Texture) with bounce buffer retry ---------- */

static HRESULT lock_rect_common(
    umeshu_dxmt_handle_t handle,
    uint32_t opcode,
    UINT level,
    UMESHU_D3DLOCKED_RECT* pLockedRect,
    const RECT* pRect,
    DWORD Flags)
{
    if (!pLockedRect) return UMESHU_D3DERR_INVALIDCALL;
    pLockedRect->Pitch = 0;
    pLockedRect->pBits = NULL;

    const int force_bounce = umeshu_bounce_force_enabled();
    size_t bounce_cap = 0;
    void* bounce = NULL;
    if (force_bounce) {
        bounce = umeshu_bounce_acquire(handle, level, 4096u, &bounce_cap);
    }

    umeshu_d3d9_lock_rect_params_t p;
    for (int attempt = 0; attempt < 2; attempt++) {
        memset(&p, 0, sizeof(p));
        p.object = handle;
        p.level = level;
        if (pRect) {
            p.has_rect = 1u;
            p.rect.left = pRect->left;
            p.rect.top = pRect->top;
            p.rect.right = pRect->right;
            p.rect.bottom = pRect->bottom;
        }
        p.flags = Flags;
        p.force_bounce = (uint32_t)force_bounce;
        p.bounce_ptr = (uint64_t)(uintptr_t)bounce;
        p.bounce_capacity = (uint64_t)bounce_cap;

        HRESULT hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
        if (hr == E_OUTOFMEMORY && attempt == 0 && p.required_bytes > 0) {
            if (bounce) {
                umeshu_bounce_unlock(handle, level);
                bounce = NULL;
                bounce_cap = 0;
            }
            if (p.required_bytes > SIZE_MAX) return E_OUTOFMEMORY;
            bounce = umeshu_bounce_acquire(handle, level, (size_t)p.required_bytes, &bounce_cap);
            if (!bounce) return E_OUTOFMEMORY;
            continue;
        }
        if (FAILED(hr)) {
            if (bounce) umeshu_bounce_unlock(handle, level);
            return hr;
        }
        if (!p.used_bounce && bounce) {
            umeshu_bounce_unlock(handle, level);
        }
        pLockedRect->Pitch = p.pitch;
        pLockedRect->pBits = p.used_bounce ? bounce : (void*)(uintptr_t)p.direct_ptr;
        return UMESHU_D3D_OK;
    }
    if (bounce) umeshu_bounce_unlock(handle, level);
    return E_OUTOFMEMORY;
}

/* ---------- IDirect3DSurface9 ---------- */

static HRESULT UMESHU_STDCALL surf_get_container(UmeshuIDirect3DSurface9* s, UmeshuRefIID riid, void** pp) {
    if (!pp || !riid) return UMESHU_D3DERR_INVALIDCALL;
    ProxyD3d9Object* surface = (ProxyD3d9Object*)s;
    void* parent = surface->parent_texture ? surface->parent_texture : surface->base.owner_device;
    return d3d9_common_qi(parent, riid, pp);
}

static HRESULT UMESHU_STDCALL surf_get_desc(UmeshuIDirect3DSurface9* self, UMESHU_D3DSURFACE_DESC* pDesc) {
    if (!pDesc) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_surf_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_SURF_GET_DESC, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) unpack_surface_desc(&p.out_desc, pDesc);
    return hr;
}

static HRESULT UMESHU_STDCALL surf_lock_rect(
    UmeshuIDirect3DSurface9* self, UMESHU_D3DLOCKED_RECT* lr, const RECT* rect, DWORD flags)
{
    if (((ProxyD3d9Object*)self)->base.dc.hdc) return UMESHU_D3DERR_INVALIDCALL;
    return lock_rect_common(((ProxyD3d9Object*)self)->base.handle, UMESHU_DXMT_OP_D3D9_SURF_LOCK_RECT, 0, lr, rect, flags);
}

static HRESULT UMESHU_STDCALL surf_unlock_rect(UmeshuIDirect3DSurface9* self) {
    umeshu_d3d9_unlock_rect_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_SURF_UNLOCK_RECT, &p, (uint32_t)sizeof(p));
    umeshu_bounce_unlock(p.object, 0);
    return hr;
}

static HRESULT UMESHU_STDCALL surf_get_dc(UmeshuIDirect3DSurface9* s, HDC* phdc) {
    if (!phdc) return UMESHU_D3DERR_INVALIDCALL;
    UmeshuProxyBase* base = &((ProxyD3d9Object*)s)->base;
    if (base->dc.hdc) return UMESHU_D3DERR_INVALIDCALL;
    UMESHU_D3DSURFACE_DESC desc;
    HRESULT hr = surf_get_desc(s, &desc);
    if (FAILED(hr)) return hr;
    hr = umeshu_dc_create(&base->dc, desc.Width, desc.Height);
    if (FAILED(hr)) return hr;
    umeshu_d3d9_surf_get_dc_params_t p = {0};
    p.object = base->handle;
    p.dib = base->dc.dib;
    hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_SURF_GET_DC, &p, sizeof(p));
    if (FAILED(hr)) umeshu_dc_destroy(&base->dc);
    else {
        base->dc.token = p.dc;
        *phdc = base->dc.hdc;
    }
    return hr;
}
static HRESULT UMESHU_STDCALL surf_release_dc(UmeshuIDirect3DSurface9* s, HDC hdc) {
    UmeshuProxyBase* base = &((ProxyD3d9Object*)s)->base;
    if (!hdc || base->dc.hdc != hdc) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_dc_flush();
    umeshu_d3d9_surf_release_dc_params_t p = {0};
    p.object = base->handle;
    p.dc = base->dc.token;
    p.dib = base->dc.dib;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_SURF_RELEASE_DC, &p, sizeof(p));
    if (SUCCEEDED(hr)) umeshu_dc_destroy(&base->dc);
    return hr;
}

static const UmeshuIDirect3DSurface9Vtbl g_surface_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*))d3d9_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*, UmeshuIDirect3DDevice9**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*, UmeshuRefIID, const void*, DWORD, DWORD))res_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*, UmeshuRefIID, void*, DWORD*))res_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*, UmeshuRefIID))res_free_priv,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*, DWORD))res_set_prio,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*))res_get_prio,
    (void    (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*))res_preload,
    (UINT    (UMESHU_STDCALL *)(UmeshuIDirect3DSurface9*))res_get_type,
    surf_get_container,
    surf_get_desc,
    surf_lock_rect,
    surf_unlock_rect,
    surf_get_dc,
    surf_release_dc,
};

/* ---------- IDirect3DTexture9 ---------- */

static DWORD UMESHU_STDCALL tex_set_lod(UmeshuIDirect3DTexture9* s, DWORD lod) {
    ProxyD3d9Object* o = (ProxyD3d9Object*)s;
    DWORD prev = o->lod;
    o->lod = lod;
    return prev;
}
static DWORD UMESHU_STDCALL tex_get_lod(UmeshuIDirect3DTexture9* s) { return ((ProxyD3d9Object*)s)->lod; }
static DWORD UMESHU_STDCALL tex_get_level_count(UmeshuIDirect3DTexture9* self) {
    umeshu_d3d9_dev_u32_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_COUNT, &p, (uint32_t)sizeof(p)))) return 0;
    return p.out_value;
}
static HRESULT UMESHU_STDCALL tex_set_autogen_filter(UmeshuIDirect3DTexture9* s, UINT f) {
    umeshu_d3d9_dev_u32_out_params_t p = {0};
    p.device = ((ProxyD3d9Object*)s)->base.handle;
    p.in_value = f;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_TEX_SET_AUTOGEN_FILTER, &p, sizeof(p));
    if (SUCCEEDED(hr)) ((ProxyD3d9Object*)s)->autogen_filter = f;
    return hr;
}
static UINT UMESHU_STDCALL tex_get_autogen_filter(UmeshuIDirect3DTexture9* s) {
    return ((ProxyD3d9Object*)s)->autogen_filter;
}
static void UMESHU_STDCALL tex_gen_mips(UmeshuIDirect3DTexture9* s) {
    umeshu_d3d9_dev_simple_params_t p = {0};
    p.device = ((ProxyD3d9Object*)s)->base.handle;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_TEX_GENERATE_MIPS, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL tex_get_level_desc(UmeshuIDirect3DTexture9* self, UINT level, UMESHU_D3DSURFACE_DESC* pDesc) {
    if (!pDesc) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_surf_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    p.level = level;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_TEX_GET_LEVEL_DESC, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) unpack_surface_desc(&p.out_desc, pDesc);
    return hr;
}

static HRESULT UMESHU_STDCALL tex_get_surface_level(
    UmeshuIDirect3DTexture9* self, UINT level, UmeshuIDirect3DSurface9** ppSurfaceLevel)
{
    if (!ppSurfaceLevel) return UMESHU_D3DERR_INVALIDCALL;
    *ppSurfaceLevel = NULL;
    umeshu_d3d9_tex_surface_level_params_t p;
    memset(&p, 0, sizeof(p));
    p.texture = ((ProxyD3d9Object*)self)->base.handle;
    p.level = level;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_TEX_GET_SURFACE_LEVEL, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_surface) return hr;
    ProxyD3d9Object* s = alloc_d3d9_obj(&g_surface_vtbl, UMESHU_DXMT_KIND_D3D9_SURFACE,
                                        p.out_surface, ((ProxyD3d9Object*)self)->base.owner_device, 0);
    if (!s) { release_raw_handle(p.out_surface); return E_OUTOFMEMORY; }
    d3d9_common_addref(self);
    s->parent_texture = (ProxyD3d9Object*)self;
    *ppSurfaceLevel = (UmeshuIDirect3DSurface9*)s;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL tex_lock_rect(
    UmeshuIDirect3DTexture9* self, UINT level, UMESHU_D3DLOCKED_RECT* lr, const RECT* rect, DWORD flags)
{
    return lock_rect_common(((ProxyD3d9Object*)self)->base.handle, UMESHU_DXMT_OP_D3D9_TEX_LOCK_RECT, level, lr, rect, flags);
}

static HRESULT UMESHU_STDCALL tex_unlock_rect(UmeshuIDirect3DTexture9* self, UINT level) {
    umeshu_d3d9_unlock_rect_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    p.level = level;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_TEX_UNLOCK_RECT, &p, (uint32_t)sizeof(p));
    umeshu_bounce_unlock(p.object, level);
    return hr;
}

static HRESULT UMESHU_STDCALL tex_add_dirty_rect(UmeshuIDirect3DTexture9* self, const RECT* pDirtyRect) {
    umeshu_d3d9_tex_add_dirty_rect_params_t p;
    memset(&p, 0, sizeof(p));
    p.texture = ((ProxyD3d9Object*)self)->base.handle;
    if (pDirtyRect) {
        p.has_rect = 1u;
        p.rect.left = (int32_t)pDirtyRect->left;
        p.rect.top = (int32_t)pDirtyRect->top;
        p.rect.right = (int32_t)pDirtyRect->right;
        p.rect.bottom = (int32_t)pDirtyRect->bottom;
    }
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_TEX_ADD_DIRTY_RECT, &p, (uint32_t)sizeof(p));
}

static const UmeshuIDirect3DTexture9Vtbl g_texture_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*))d3d9_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*, UmeshuIDirect3DDevice9**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*, UmeshuRefIID, const void*, DWORD, DWORD))res_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*, UmeshuRefIID, void*, DWORD*))res_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*, UmeshuRefIID))res_free_priv,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*, DWORD))res_set_prio,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*))res_get_prio,
    (void    (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*))res_preload,
    (UINT    (UMESHU_STDCALL *)(UmeshuIDirect3DTexture9*))res_get_type,
    tex_set_lod,
    tex_get_lod,
    tex_get_level_count,
    tex_set_autogen_filter,
    tex_get_autogen_filter,
    tex_gen_mips,
    tex_get_level_desc,
    tex_get_surface_level,
    tex_lock_rect,
    tex_unlock_rect,
    tex_add_dirty_rect,
};

/* ---------- IDirect3DVertexBuffer9 & IDirect3DIndexBuffer9 ---------- */

static HRESULT UMESHU_STDCALL buf_lock_common(
    void* self, UINT offsetToLock, UINT sizeToLock, void** ppbData, DWORD flags)
{
    if (!ppbData) return UMESHU_D3DERR_INVALIDCALL;
    *ppbData = NULL;
    const umeshu_dxmt_handle_t handle = ((ProxyD3d9Object*)self)->base.handle;
    const int force_bounce = umeshu_bounce_force_enabled();
    size_t bounce_cap = 0;
    void* bounce = NULL;
    if (force_bounce) {
        size_t hint = sizeToLock ? (size_t)sizeToLock : 4096u;
        bounce = umeshu_bounce_acquire(handle, 0, hint, &bounce_cap);
    }

    umeshu_d3d9_buf_lock_params_t p;
    for (int attempt = 0; attempt < 2; attempt++) {
        memset(&p, 0, sizeof(p));
        p.buffer = handle;
        p.offset_to_lock = offsetToLock;
        p.size_to_lock = sizeToLock;
        p.flags = flags;
        p.force_bounce = (uint32_t)force_bounce;
        p.bounce_ptr = (uint64_t)(uintptr_t)bounce;
        p.bounce_capacity = (uint64_t)bounce_cap;

        HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_BUF_LOCK, &p, (uint32_t)sizeof(p));
        if (hr == E_OUTOFMEMORY && attempt == 0 && p.required_bytes > 0) {
            if (bounce) {
                umeshu_bounce_unlock(handle, 0);
                bounce = NULL;
                bounce_cap = 0;
            }
            bounce = umeshu_bounce_acquire(handle, 0, (size_t)p.required_bytes, &bounce_cap);
            if (!bounce) return E_OUTOFMEMORY;
            continue;
        }
        if (FAILED(hr)) {
            if (bounce) umeshu_bounce_unlock(handle, 0);
            return hr;
        }
        if (!p.used_bounce && bounce) {
            umeshu_bounce_unlock(handle, 0);
        }
        *ppbData = p.used_bounce ? bounce : (void*)(uintptr_t)p.direct_ptr;
        return UMESHU_D3D_OK;
    }
    if (bounce) umeshu_bounce_unlock(handle, 0);
    return E_OUTOFMEMORY;
}

static HRESULT UMESHU_STDCALL buf_unlock_common(void* self) {
    umeshu_d3d9_unlock_rect_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_BUF_UNLOCK, &p, (uint32_t)sizeof(p));
    umeshu_bounce_unlock(p.object, 0);
    return hr;
}

static HRESULT UMESHU_STDCALL vb_get_desc(UmeshuIDirect3DVertexBuffer9* self, UMESHU_D3DVERTEXBUFFER_DESC* pDesc) {
    if (!pDesc) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_buf_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.buffer = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_BUF_GET_DESC, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pDesc->Format = p.out_desc.format;
        pDesc->Type = p.out_desc.type;
        pDesc->Usage = p.out_desc.usage;
        pDesc->Pool = p.out_desc.pool;
        pDesc->Size = p.out_desc.size;
        pDesc->FVF = p.out_desc.fvf;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL ib_get_desc(UmeshuIDirect3DIndexBuffer9* self, UMESHU_D3DINDEXBUFFER_DESC* pDesc) {
    if (!pDesc) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_buf_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.buffer = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_BUF_GET_DESC, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pDesc->Format = p.out_desc.format;
        pDesc->Type = p.out_desc.type;
        pDesc->Usage = p.out_desc.usage;
        pDesc->Pool = p.out_desc.pool;
        pDesc->Size = p.out_desc.size;
    }
    return hr;
}

static const UmeshuIDirect3DVertexBuffer9Vtbl g_vb_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*))d3d9_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*, UmeshuIDirect3DDevice9**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*, UmeshuRefIID, const void*, DWORD, DWORD))res_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*, UmeshuRefIID, void*, DWORD*))res_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*, UmeshuRefIID))res_free_priv,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*, DWORD))res_set_prio,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*))res_get_prio,
    (void    (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*))res_preload,
    (UINT    (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*))res_get_type,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*, UINT, UINT, void**, DWORD))buf_lock_common,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer9*))buf_unlock_common,
    vb_get_desc,
};

static const UmeshuIDirect3DIndexBuffer9Vtbl g_ib_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*))d3d9_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*, UmeshuIDirect3DDevice9**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*, UmeshuRefIID, const void*, DWORD, DWORD))res_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*, UmeshuRefIID, void*, DWORD*))res_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*, UmeshuRefIID))res_free_priv,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*, DWORD))res_set_prio,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*))res_get_prio,
    (void    (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*))res_preload,
    (UINT    (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*))res_get_type,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*, UINT, UINT, void**, DWORD))buf_lock_common,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer9*))buf_unlock_common,
    ib_get_desc,
};

/* ---------- VertexDeclaration, Shaders, StateBlock, Query, SwapChain ---------- */

static HRESULT UMESHU_STDCALL vdecl_get_decl(
    UmeshuIDirect3DVertexDeclaration9* self, UMESHU_D3DVERTEXELEMENT9* pElem, UINT* pNum)
{
    if (!pNum) return UMESHU_D3DERR_INVALIDCALL;
    ProxyD3d9Object* o = (ProxyD3d9Object*)self;
    *pNum = o->decl_count;
    if (pElem && o->decl_count > 0) {
        memcpy(pElem, o->decl_elems, o->decl_count * sizeof(UMESHU_D3DVERTEXELEMENT9));
    }
    return UMESHU_D3D_OK;
}

static const UmeshuIDirect3DVertexDeclaration9Vtbl g_vdecl_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexDeclaration9*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexDeclaration9*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexDeclaration9*))d3d9_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexDeclaration9*, UmeshuIDirect3DDevice9**))child_get_device,
    vdecl_get_decl,
};

static HRESULT UMESHU_STDCALL shader_get_function(void* self, void* pData, UINT* pSize) {
    if (!pSize) return UMESHU_D3DERR_INVALIDCALL;
    ProxyD3d9Object* o = (ProxyD3d9Object*)self;
    const UINT bytes = o->shader_dwords * 4u;
    if (!pData) {
        *pSize = bytes;
        return UMESHU_D3D_OK;
    }
    UINT copy = *pSize < bytes ? *pSize : bytes;
    if (copy > 0 && o->shader_tokens) memcpy(pData, o->shader_tokens, copy);
    *pSize = copy;
    return UMESHU_D3D_OK;
}

static const UmeshuIDirect3DVertexShader9Vtbl g_vs_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexShader9*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexShader9*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexShader9*))d3d9_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexShader9*, UmeshuIDirect3DDevice9**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexShader9*, void*, UINT*))shader_get_function,
};

static const UmeshuIDirect3DPixelShader9Vtbl g_ps_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DPixelShader9*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DPixelShader9*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DPixelShader9*))d3d9_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DPixelShader9*, UmeshuIDirect3DDevice9**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DPixelShader9*, void*, UINT*))shader_get_function,
};

static HRESULT UMESHU_STDCALL sb_capture(UmeshuIDirect3DStateBlock9* self) {
    umeshu_d3d9_dev_simple_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_SB_CAPTURE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL sb_apply(UmeshuIDirect3DStateBlock9* self) {
    ProxyD3d9Object* block = (ProxyD3d9Object*)self;
    ProxyD3d9Object* device = block->base.owner_device;
    umeshu_d3d9_dev_simple_params_t p = {0};
    p.device = block->base.handle;
    return state_call(device->cache, D3D_APPLY_BLOCK, NULL, 0,
                      UMESHU_DXMT_OP_D3D9_SB_APPLY, &p, sizeof(p));
}

static const UmeshuIDirect3DStateBlock9Vtbl g_sb_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DStateBlock9*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DStateBlock9*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DStateBlock9*))d3d9_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DStateBlock9*, UmeshuIDirect3DDevice9**))child_get_device,
    sb_capture,
    sb_apply,
};

static UINT UMESHU_STDCALL query_get_type(UmeshuIDirect3DQuery9* self) {
    umeshu_d3d9_dev_u32_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_QUERY_GET_TYPE, &p, (uint32_t)sizeof(p)))) {
        return ((ProxyD3d9Object*)self)->query_type;
    }
    return p.out_value;
}

static DWORD UMESHU_STDCALL query_get_data_size(UmeshuIDirect3DQuery9* self) {
    umeshu_d3d9_dev_u32_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA_SIZE, &p, (uint32_t)sizeof(p)))) return 0;
    return p.out_value;
}

static HRESULT UMESHU_STDCALL query_issue(UmeshuIDirect3DQuery9* self, DWORD flags) {
    umeshu_d3d9_dev_u32_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.in_value = flags;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_QUERY_ISSUE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL query_get_data(UmeshuIDirect3DQuery9* self, void* pData, DWORD dwSize, DWORD flags) {
    umeshu_d3d9_query_get_data_params_t p;
    memset(&p, 0, sizeof(p));
    p.query = ((ProxyD3d9Object*)self)->base.handle;
    p.data_ptr = (uint64_t)(uintptr_t)pData;
    p.data_size = dwSize;
    p.flags = flags;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_QUERY_GET_DATA, &p, (uint32_t)sizeof(p));
}

static const UmeshuIDirect3DQuery9Vtbl g_query_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DQuery9*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DQuery9*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DQuery9*))d3d9_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DQuery9*, UmeshuIDirect3DDevice9**))child_get_device,
    query_get_type,
    query_get_data_size,
    query_issue,
    query_get_data,
};

/* ---------- IDirect3DSwapChain9 / Ex ---------- */

static HRESULT UMESHU_STDCALL sc_present(
    UmeshuIDirect3DSwapChain9Ex* self,
    const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty, DWORD flags)
{
    umeshu_d3d9_present_call_params_t p = {0};
    umeshu_pack_dirty_region(&p.dirty, dirty);
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    if (src) { p.has_src_rect = 1; p.src_rect.left = src->left; p.src_rect.top = src->top; p.src_rect.right = src->right; p.src_rect.bottom = src->bottom; }
    if (dst) { p.has_dst_rect = 1; p.dst_rect.left = dst->left; p.dst_rect.top = dst->top; p.dst_rect.right = dst->right; p.dst_rect.bottom = dst->bottom; }
    p.dest_window_override = (uint64_t)(uintptr_t)wnd;
    p.flags = flags;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_SC_PRESENT, &p, (uint32_t)sizeof(p));
}

static HRESULT get_front_buffer(void* self, UINT index, UmeshuIDirect3DSurface9* dst, uint32_t opcode) {
    umeshu_d3d9_front_buffer_params_t p = {0};
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    p.destination = umeshu_proxy_get_handle(dst, UMESHU_DXMT_KIND_D3D9_SURFACE);
    if (!p.destination) return UMESHU_D3DERR_INVALIDCALL;
    p.swapchain_index = index;
    return umeshu_proxy_call(opcode, &p, sizeof(p));
}

static HRESULT raster_status(void* self, UINT index, UMESHU_D3DRASTER_STATUS* rs, uint32_t opcode) {
    if (!rs && opcode != UMESHU_DXMT_OP_D3D9_DEV_WAIT_VBLANK) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_raster_params_t p = {0};
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    p.swapchain_index = index;
    HRESULT hr = umeshu_proxy_call(opcode, &p, sizeof(p));
    if (SUCCEEDED(hr) && rs) {
        rs->InVBlank = p.in_vblank;
        rs->ScanLine = p.scan_line;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL sc_get_front_buffer(UmeshuIDirect3DSwapChain9Ex* s, UmeshuIDirect3DSurface9* dst) {
    return get_front_buffer(s, 0, dst, UMESHU_DXMT_OP_D3D9_SC_GET_FRONT_BUFFER);
}

static HRESULT get_back_buffer(ProxyD3d9Object* source, D3DChainKey chain, UINT idx, UINT type,
                               UmeshuIDirect3DSurface9** out) {
    if (!out) return UMESHU_D3DERR_INVALIDCALL;
    int swapchain = source->base.kind == UMESHU_DXMT_KIND_D3D9_SWAPCHAIN;
    ProxyD3d9Object* device = swapchain ? source->base.owner_device : source;
    uint64_t epoch;
    *out = (UmeshuIDirect3DSurface9*)lookup_buffer(device->cache, chain, idx, type, &epoch);
    if (*out) return S_OK;

    umeshu_d3d9_get_back_buffer_params_t p = {0};
    p.object = source->base.handle;
    p.swapchain_index = chain.head;
    p.back_buffer_index = idx;
    p.back_buffer_type = type;
    uint32_t opcode = swapchain ? UMESHU_DXMT_OP_D3D9_SC_GET_BACK_BUFFER
                                : UMESHU_DXMT_OP_D3D9_DEV_GET_BACK_BUFFER;
    HRESULT hr = umeshu_proxy_call(opcode, &p, sizeof(p));
    if (FAILED(hr) || !p.out_surface) return hr;
    ProxyD3d9Object* surf = alloc_d3d9_obj(&g_surface_vtbl, UMESHU_DXMT_KIND_D3D9_SURFACE,
                                         p.out_surface, device, 0);
    if (!surf) { release_raw_handle(p.out_surface); return E_OUTOFMEMORY; }
    UmeshuProxyBase* hit = publish_buffer(device->cache, &surf->back_buffer, &surf->base,
                                          chain, idx, type, epoch);
    if (hit) d3d9_common_release(surf);
    *out = (UmeshuIDirect3DSurface9*)(hit ? hit : &surf->base);
    return S_OK;
}

static HRESULT UMESHU_STDCALL sc_get_back_buffer(
    UmeshuIDirect3DSwapChain9Ex* self, UINT idx, UINT type, UmeshuIDirect3DSurface9** out)
{
    ProxyD3d9Object* sc = (ProxyD3d9Object*)self;
    return get_back_buffer(sc, sc->chain, idx, type, out);
}

static HRESULT UMESHU_STDCALL sc_get_raster_status(UmeshuIDirect3DSwapChain9Ex* s, UMESHU_D3DRASTER_STATUS* rs) {
    return raster_status(s, 0, rs, UMESHU_DXMT_OP_D3D9_SC_GET_RASTER_STATUS);
}

static HRESULT UMESHU_STDCALL sc_get_display_mode(UmeshuIDirect3DSwapChain9Ex* s, UMESHU_D3DDISPLAYMODE* dm) {
    if (!dm) return UMESHU_D3DERR_INVALIDCALL;
    UmeshuIDirect3DDevice9* dev = (UmeshuIDirect3DDevice9*)((ProxyD3d9Object*)s)->base.owner_device;
    if (dev) return dev->lpVtbl->GetDisplayMode(dev, 0, dm);
    dm->Width = 1280; dm->Height = 720; dm->RefreshRate = 60; dm->Format = UMESHU_D3DFMT_X8R8G8B8;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL sc_get_pp(UmeshuIDirect3DSwapChain9Ex* self, UMESHU_D3DPRESENT_PARAMETERS* pp) {
    if (!pp) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_sc_present_params_t p;
    memset(&p, 0, sizeof(p));
    p.swapchain = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_SC_GET_PRESENT_PARAMS, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) unpack_present_params(&p.out_present_params, pp);
    return hr;
}

static HRESULT UMESHU_STDCALL sc_get_last_present_count(UmeshuIDirect3DSwapChain9Ex* s, UINT* cnt) {
    (void)s; if (cnt) *cnt = 0; return UMESHU_D3D_OK;
}
static HRESULT UMESHU_STDCALL sc_get_present_stats(UmeshuIDirect3DSwapChain9Ex* s, UMESHU_D3DPRESENTSTATS* st) {
    (void)s; if (st) memset(st, 0, sizeof(*st)); return UMESHU_D3D_OK;
}
static HRESULT UMESHU_STDCALL sc_get_display_mode_ex(UmeshuIDirect3DSwapChain9Ex* s, UMESHU_D3DDISPLAYMODEEX* dm, UINT* rot) {
    (void)s;
    if (dm) { dm->Size = sizeof(*dm); dm->Width = 1280; dm->Height = 720; dm->RefreshRate = 60; dm->Format = UMESHU_D3DFMT_X8R8G8B8; dm->ScanLineOrdering = UMESHU_D3DSCANLINEORDERING_PROGRESSIVE; }
    if (rot) *rot = UMESHU_D3DDISPLAYROTATION_IDENTITY;
    return UMESHU_D3D_OK;
}

static const UmeshuIDirect3DSwapChain9ExVtbl g_swapchain_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSwapChain9Ex*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DSwapChain9Ex*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DSwapChain9Ex*))d3d9_common_release,
    sc_present,
    sc_get_front_buffer,
    sc_get_back_buffer,
    sc_get_raster_status,
    sc_get_display_mode,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSwapChain9Ex*, UmeshuIDirect3DDevice9**))child_get_device,
    sc_get_pp,
    sc_get_last_present_count,
    sc_get_present_stats,
    sc_get_display_mode_ex,
};

/* ---------- IDirect3DDevice9 / Ex ---------- */

static HRESULT UMESHU_STDCALL dev_test_coop(UmeshuIDirect3DDevice9Ex* self) {
    umeshu_d3d9_dev_simple_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_TEST_COOPERATIVE_LEVEL, &p, (uint32_t)sizeof(p));
}

static UINT UMESHU_STDCALL dev_get_avail_tex_mem(UmeshuIDirect3DDevice9Ex* self) {
    umeshu_d3d9_dev_u32_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_AVAIL_TEX_MEM, &p, (uint32_t)sizeof(p)))) return 0;
    return p.out_value;
}

static HRESULT UMESHU_STDCALL dev_evict_managed(UmeshuIDirect3DDevice9Ex* s) { (void)s; return UMESHU_D3D_OK; }

static HRESULT UMESHU_STDCALL dev_get_direct3d(UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3D9** ppD3D) {
    if (!ppD3D) return UMESHU_D3DERR_INVALIDCALL;
    *ppD3D = NULL;
    umeshu_d3d9_dev_handle_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_DIRECT3D, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_handle) return hr;
    ProxyD3d9Object* d3d = alloc_d3d9_obj(&g_d3d9_vtbl, UMESHU_DXMT_KIND_D3D9_INTERFACE,
                                          p.out_handle, NULL, ((ProxyD3d9Object*)self)->is_ex);
    if (!d3d) { release_raw_handle(p.out_handle); return E_OUTOFMEMORY; }
    *ppD3D = (UmeshuIDirect3D9*)d3d;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_get_caps(UmeshuIDirect3DDevice9Ex* self, UMESHU_D3DCAPS9* pCaps) {
    if (!pCaps) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_get_caps_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_DEVICE_CAPS, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) memcpy(pCaps, &p.out_caps, sizeof(*pCaps));
    return hr;
}

static HRESULT UMESHU_STDCALL dev_get_display_mode(UmeshuIDirect3DDevice9Ex* self, UINT iSC, UMESHU_D3DDISPLAYMODE* pMode) {
    if (!pMode) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_dev_display_mode_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.swapchain_index = iSC;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_DISPLAY_MODE, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pMode->Width = p.out_mode.width;
        pMode->Height = p.out_mode.height;
        pMode->RefreshRate = p.out_mode.refresh_rate;
        pMode->Format = p.out_mode.format;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL dev_get_creation_params(UmeshuIDirect3DDevice9Ex* self, UMESHU_D3DDEVICE_CREATION_PARAMETERS* cp) {
    if (!cp) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_dev_creation_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_CREATION_PARAMS, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        cp->AdapterOrdinal = p.adapter_ordinal;
        cp->DeviceType = p.device_type;
        cp->hFocusWindow = (HWND)(uintptr_t)p.focus_window;
        cp->BehaviorFlags = p.behavior_flags;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL dev_set_cursor_props(UmeshuIDirect3DDevice9Ex* s, UINT x, UINT y, UmeshuIDirect3DSurface9* bm) {
    (void)s; (void)x; (void)y; (void)bm; return UMESHU_D3D_OK;
}
static void UMESHU_STDCALL dev_set_cursor_pos(UmeshuIDirect3DDevice9Ex* s, int x, int y, DWORD f) { (void)s; (void)x; (void)y; (void)f; }
static BOOL UMESHU_STDCALL dev_show_cursor(UmeshuIDirect3DDevice9Ex* s, BOOL b) { (void)s; return b; }

static HRESULT UMESHU_STDCALL dev_create_add_sc(
    UmeshuIDirect3DDevice9Ex* self, UMESHU_D3DPRESENT_PARAMETERS* pp, UmeshuIDirect3DSwapChain9** ppSC)
{
    if (!pp || !ppSC) return UMESHU_D3DERR_INVALIDCALL;
    *ppSC = NULL;
    umeshu_d3d9_create_swapchain_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    pack_present_params(pp, NULL, &p.present_params);
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_CREATE_ADD_SWAPCHAIN, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_swapchain) return hr;
    unpack_present_params(&p.present_params, pp);
    ProxyD3d9Object* sc = alloc_d3d9_obj(&g_swapchain_vtbl, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN,
                                         p.out_swapchain, self, ((ProxyD3d9Object*)self)->is_ex);
    if (!sc) { release_raw_handle(p.out_swapchain); return E_OUTOFMEMORY; }
    sc->chain.additional = sc->base.handle;
    d3d9_common_addref(self);
    *ppSC = (UmeshuIDirect3DSwapChain9*)sc;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_get_swapchain(UmeshuIDirect3DDevice9Ex* self, UINT iSC, UmeshuIDirect3DSwapChain9** ppSC) {
    if (!ppSC) return UMESHU_D3DERR_INVALIDCALL;
    *ppSC = NULL;
    ProxyD3d9Object* device = (ProxyD3d9Object*)self;
    if (!iSC) {
        cache_lock(device->cache);
        ProxyD3d9Object* cached = device->implicit_swapchain;
        if (cached) d3d9_common_addref(cached);
        cache_unlock(device->cache);
        if (cached) {
            *ppSC = (UmeshuIDirect3DSwapChain9*)cached;
            return UMESHU_D3D_OK;
        }
    }
    umeshu_d3d9_dev_handle_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.index = iSC;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_SWAPCHAIN, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_handle) return hr;
    ProxyD3d9Object* sc = alloc_d3d9_obj(&g_swapchain_vtbl, UMESHU_DXMT_KIND_D3D9_SWAPCHAIN,
                                         p.out_handle, self, ((ProxyD3d9Object*)self)->is_ex);
    if (!sc) { release_raw_handle(p.out_handle); return E_OUTOFMEMORY; }
    sc->chain.head = iSC;
    d3d9_common_addref(self);
    if (!iSC) {
        cache_lock(device->cache);
        ProxyD3d9Object* cached = device->implicit_swapchain;
        if (cached) d3d9_common_addref(cached);
        else device->implicit_swapchain = sc;
        cache_unlock(device->cache);
        if (cached) {
            d3d9_common_release(sc);
            sc = cached;
        }
    }
    *ppSC = (UmeshuIDirect3DSwapChain9*)sc;
    return UMESHU_D3D_OK;
}

static UINT UMESHU_STDCALL dev_get_num_swapchains(UmeshuIDirect3DDevice9Ex* self) {
    umeshu_d3d9_dev_u32_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_NUM_SWAPCHAINS, &p, (uint32_t)sizeof(p)))) return 0;
    return p.out_value;
}

static HRESULT dev_reset_impl(
    UmeshuIDirect3DDevice9Ex* self, UMESHU_D3DPRESENT_PARAMETERS* pp, UMESHU_D3DDISPLAYMODEEX* dm, uint32_t is_ex)
{
    if (!pp) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_dev_reset_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.is_ex = is_ex;
    ProxyD3d9Object* device = (ProxyD3d9Object*)self;
    cache_lock(device->cache);
    HWND window = device->cached_pp.hDeviceWindow;
    cache_unlock(device->cache);
    pack_present_params(pp, window, &p.present_params);
    if (dm) {
        p.has_fullscreen_mode = 1;
        p.fullscreen_mode.size = dm->Size;
        p.fullscreen_mode.width = dm->Width;
        p.fullscreen_mode.height = dm->Height;
        p.fullscreen_mode.refresh_rate = dm->RefreshRate;
        p.fullscreen_mode.format = dm->Format;
        p.fullscreen_mode.scan_line_ordering = dm->ScanLineOrdering;
    }
    HRESULT hr = state_call(device->cache, D3D_RESET, NULL, 0,
                            UMESHU_DXMT_OP_D3D9_DEV_RESET, &p, sizeof(p));
    if (SUCCEEDED(hr)) {
        unpack_present_params(&p.present_params, pp);
        cache_lock(device->cache);
        device->cached_pp = *pp;
        cache_unlock(device->cache);
        activate_fullscreen(pp, device->focus_window);
    }
    return hr;
}

static HRESULT UMESHU_STDCALL dev_reset(UmeshuIDirect3DDevice9Ex* self, UMESHU_D3DPRESENT_PARAMETERS* pp) {
    return dev_reset_impl(self, pp, NULL, 0);
}

static HRESULT dev_present_impl(
    UmeshuIDirect3DDevice9Ex* self,
    const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty, DWORD flags, uint32_t is_ex)
{
    umeshu_d3d9_present_call_params_t p = {0};
    umeshu_pack_dirty_region(&p.dirty, dirty);
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    if (src) { p.has_src_rect = 1; p.src_rect.left = src->left; p.src_rect.top = src->top; p.src_rect.right = src->right; p.src_rect.bottom = src->bottom; }
    if (dst) { p.has_dst_rect = 1; p.dst_rect.left = dst->left; p.dst_rect.top = dst->top; p.dst_rect.right = dst->right; p.dst_rect.bottom = dst->bottom; }
    p.dest_window_override = (uint64_t)(uintptr_t)wnd;
    p.flags = flags;
    p.is_ex = is_ex;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_PRESENT, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_present(
    UmeshuIDirect3DDevice9Ex* self, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty)
{
    return dev_present_impl(self, src, dst, wnd, dirty, 0, 0);
}

static HRESULT UMESHU_STDCALL dev_get_back_buffer(
    UmeshuIDirect3DDevice9Ex* self, UINT iSC, UINT iBB, UINT type, UmeshuIDirect3DSurface9** ppBB)
{
    return get_back_buffer((ProxyD3d9Object*)self, (D3DChainKey){.head = iSC}, iBB, type, ppBB);
}

static HRESULT UMESHU_STDCALL dev_get_raster_status(UmeshuIDirect3DDevice9Ex* s, UINT i, UMESHU_D3DRASTER_STATUS* rs) {
    return raster_status(s, i, rs, UMESHU_DXMT_OP_D3D9_DEV_GET_RASTER_STATUS);
}
static HRESULT UMESHU_STDCALL dev_set_dialog_box(UmeshuIDirect3DDevice9Ex* s, BOOL b) { (void)s; (void)b; return UMESHU_D3D_OK; }
static void UMESHU_STDCALL dev_set_gamma(UmeshuIDirect3DDevice9Ex* s, UINT i, DWORD flags, const UMESHU_D3DGAMMARAMP* r) {
    color_call((UmeshuProxyBase*)s, UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE, UMESHU_SET_GAMMA, i, flags, r, NULL);
}
static void UMESHU_STDCALL dev_get_gamma(UmeshuIDirect3DDevice9Ex* s, UINT i, UMESHU_D3DGAMMARAMP* r) {
    color_call((UmeshuProxyBase*)s, UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE, UMESHU_GET_GAMMA, i, 0, NULL, r);
}

static HRESULT UMESHU_STDCALL dev_create_texture(
    UmeshuIDirect3DDevice9Ex* self, UINT w, UINT h, UINT levels, DWORD usage, UINT fmt, UINT pool,
    UmeshuIDirect3DTexture9** ppTex, HANDLE* pShared)
{
    (void)pShared;
    if (!ppTex) return UMESHU_D3DERR_INVALIDCALL;
    *ppTex = NULL;
    umeshu_d3d9_create_texture_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.width = w; p.height = h; p.levels = levels;
    p.usage = usage; p.format = fmt; p.pool = pool;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_CREATE_TEXTURE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_texture) return hr;
    ProxyD3d9Object* tex = alloc_d3d9_obj(&g_texture_vtbl, UMESHU_DXMT_KIND_D3D9_TEXTURE, p.out_texture, self, 0);
    if (!tex) { release_raw_handle(p.out_texture); return E_OUTOFMEMORY; }
    *ppTex = (UmeshuIDirect3DTexture9*)tex;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_create_vol_tex(UmeshuIDirect3DDevice9Ex* s, UINT w, UINT h, UINT d, UINT l, DWORD u, UINT f, UINT pl, void** out, HANDLE* sh) {
    (void)s; (void)w; (void)h; (void)d; (void)l; (void)u; (void)f; (void)pl; (void)sh;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static HRESULT UMESHU_STDCALL dev_create_cube_tex(UmeshuIDirect3DDevice9Ex* s, UINT e, UINT l, DWORD u, UINT f, UINT pl, void** out, HANDLE* sh) {
    (void)s; (void)e; (void)l; (void)u; (void)f; (void)pl; (void)sh;
    if (out) *out = NULL;
    return E_NOTIMPL;
}

static HRESULT UMESHU_STDCALL dev_create_vb(
    UmeshuIDirect3DDevice9Ex* self, UINT len, DWORD usage, DWORD fvf, UINT pool,
    UmeshuIDirect3DVertexBuffer9** ppVB, HANDLE* pShared)
{
    (void)pShared;
    if (!ppVB) return UMESHU_D3DERR_INVALIDCALL;
    *ppVB = NULL;
    umeshu_d3d9_create_buffer_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.length = len; p.usage = usage; p.fvf_or_format = fvf; p.pool = pool;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_BUFFER, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_buffer) return hr;
    ProxyD3d9Object* vb = alloc_d3d9_obj(&g_vb_vtbl, UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER, p.out_buffer, self, 0);
    if (!vb) { release_raw_handle(p.out_buffer); return E_OUTOFMEMORY; }
    *ppVB = (UmeshuIDirect3DVertexBuffer9*)vb;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_create_ib(
    UmeshuIDirect3DDevice9Ex* self, UINT len, DWORD usage, UINT fmt, UINT pool,
    UmeshuIDirect3DIndexBuffer9** ppIB, HANDLE* pShared)
{
    (void)pShared;
    if (!ppIB) return UMESHU_D3DERR_INVALIDCALL;
    *ppIB = NULL;
    umeshu_d3d9_create_buffer_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.length = len; p.usage = usage; p.fvf_or_format = fmt; p.pool = pool;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_CREATE_INDEX_BUFFER, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_buffer) return hr;
    ProxyD3d9Object* ib = alloc_d3d9_obj(&g_ib_vtbl, UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER, p.out_buffer, self, 0);
    if (!ib) { release_raw_handle(p.out_buffer); return E_OUTOFMEMORY; }
    *ppIB = (UmeshuIDirect3DIndexBuffer9*)ib;
    return UMESHU_D3D_OK;
}

static HRESULT dev_create_surface_common(
    UmeshuIDirect3DDevice9Ex* self, uint32_t opcode,
    UINT w, UINT h, UINT fmt, UINT ms, DWORD msq, uint32_t pool_or_flag, UmeshuIDirect3DSurface9** ppSurf)
{
    if (!ppSurf) return UMESHU_D3DERR_INVALIDCALL;
    *ppSurf = NULL;
    umeshu_d3d9_create_surface_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.width = w; p.height = h; p.format = fmt;
    p.multi_sample_type = ms; p.multi_sample_quality = msq;
    p.pool_or_flag = pool_or_flag;
    HRESULT hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_surface) return hr;
    ProxyD3d9Object* surf = alloc_d3d9_obj(&g_surface_vtbl, UMESHU_DXMT_KIND_D3D9_SURFACE, p.out_surface, self, 0);
    if (!surf) { release_raw_handle(p.out_surface); return E_OUTOFMEMORY; }
    *ppSurf = (UmeshuIDirect3DSurface9*)surf;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_create_rt(
    UmeshuIDirect3DDevice9Ex* s, UINT w, UINT h, UINT f, UINT ms, DWORD msq, BOOL lockable,
    UmeshuIDirect3DSurface9** ppSurf, HANDLE* sh)
{
    (void)sh;
    return dev_create_surface_common(s, UMESHU_DXMT_OP_D3D9_DEV_CREATE_RENDER_TARGET, w, h, f, ms, msq, lockable ? 1u : 0u, ppSurf);
}

static HRESULT UMESHU_STDCALL dev_create_ds(
    UmeshuIDirect3DDevice9Ex* s, UINT w, UINT h, UINT f, UINT ms, DWORD msq, BOOL discard,
    UmeshuIDirect3DSurface9** ppSurf, HANDLE* sh)
{
    (void)sh;
    return dev_create_surface_common(s, UMESHU_DXMT_OP_D3D9_DEV_CREATE_DEPTH_STENCIL, w, h, f, ms, msq, discard ? 1u : 0u, ppSurf);
}

static HRESULT UMESHU_STDCALL dev_update_surface(
    UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DSurface9* src, const RECT* sr,
    UmeshuIDirect3DSurface9* dst, const POINT* dp)
{
    umeshu_d3d9_update_surface_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.src_surface = umeshu_proxy_get_handle(src, UMESHU_DXMT_KIND_D3D9_SURFACE);
    p.dst_surface = umeshu_proxy_get_handle(dst, UMESHU_DXMT_KIND_D3D9_SURFACE);
    if (sr) { p.has_src_rect = 1; p.src_rect.left = sr->left; p.src_rect.top = sr->top; p.src_rect.right = sr->right; p.src_rect.bottom = sr->bottom; }
    if (dp) { p.has_dst_point = 1; p.dst_point.x = dp->x; p.dst_point.y = dp->y; }
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_UPDATE_SURFACE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_update_texture(
    UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DBaseTexture9* src, UmeshuIDirect3DBaseTexture9* dst)
{
    umeshu_d3d9_two_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.src = umeshu_proxy_get_handle(src, UMESHU_DXMT_KIND_D3D9_TEXTURE);
    p.dst = umeshu_proxy_get_handle(dst, UMESHU_DXMT_KIND_D3D9_TEXTURE);
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_UPDATE_TEXTURE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_get_rt_data(
    UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DSurface9* rt, UmeshuIDirect3DSurface9* dst)
{
    umeshu_d3d9_two_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.src = umeshu_proxy_get_handle(rt, UMESHU_DXMT_KIND_D3D9_SURFACE);
    p.dst = umeshu_proxy_get_handle(dst, UMESHU_DXMT_KIND_D3D9_SURFACE);
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_RT_DATA, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_get_front_buffer(UmeshuIDirect3DDevice9Ex* s, UINT i, UmeshuIDirect3DSurface9* dst) {
    return get_front_buffer(s, i, dst, UMESHU_DXMT_OP_D3D9_DEV_GET_FRONT_BUFFER);
}

static HRESULT UMESHU_STDCALL dev_stretch_rect(
    UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DSurface9* src, const RECT* sr,
    UmeshuIDirect3DSurface9* dst, const RECT* dr, UINT filter)
{
    umeshu_d3d9_stretch_rect_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.src_surface = umeshu_proxy_get_handle(src, UMESHU_DXMT_KIND_D3D9_SURFACE);
    p.dst_surface = umeshu_proxy_get_handle(dst, UMESHU_DXMT_KIND_D3D9_SURFACE);
    if (sr) { p.has_src_rect = 1; p.src_rect.left = sr->left; p.src_rect.top = sr->top; p.src_rect.right = sr->right; p.src_rect.bottom = sr->bottom; }
    if (dr) { p.has_dst_rect = 1; p.dst_rect.left = dr->left; p.dst_rect.top = dr->top; p.dst_rect.right = dr->right; p.dst_rect.bottom = dr->bottom; }
    p.filter = filter;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_STRETCH_RECT, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_color_fill(
    UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DSurface9* surf, const RECT* rect, UMESHU_D3DCOLOR color)
{
    umeshu_d3d9_color_fill_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.surface = umeshu_proxy_get_handle(surf, UMESHU_DXMT_KIND_D3D9_SURFACE);
    p.color = color;
    if (rect) { p.has_rect = 1; p.rect.left = rect->left; p.rect.top = rect->top; p.rect.right = rect->right; p.rect.bottom = rect->bottom; }
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_COLOR_FILL, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_create_offscreen_surf(
    UmeshuIDirect3DDevice9Ex* s, UINT w, UINT h, UINT fmt, UINT pool, UmeshuIDirect3DSurface9** ppSurf, HANDLE* sh)
{
    (void)sh;
    return dev_create_surface_common(s, UMESHU_DXMT_OP_D3D9_DEV_CREATE_OFFSCREEN_SURFACE, w, h, fmt, 0, 0, pool, ppSurf);
}

static HRESULT UMESHU_STDCALL dev_set_rt(UmeshuIDirect3DDevice9Ex* self, DWORD idx, UmeshuIDirect3DSurface9* surf) {
    umeshu_d3d9_set_target_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.surface = umeshu_proxy_get_handle(surf, UMESHU_DXMT_KIND_D3D9_SURFACE);
    p.index = idx;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_TARGET, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_get_rt(UmeshuIDirect3DDevice9Ex* self, DWORD idx, UmeshuIDirect3DSurface9** ppSurf) {
    if (!ppSurf) return UMESHU_D3DERR_INVALIDCALL;
    *ppSurf = NULL;
    umeshu_d3d9_dev_handle_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.index = idx;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_TARGET, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_handle) return hr;
    ProxyD3d9Object* surf = alloc_d3d9_obj(&g_surface_vtbl, UMESHU_DXMT_KIND_D3D9_SURFACE, p.out_handle, self, 0);
    if (!surf) { release_raw_handle(p.out_handle); return E_OUTOFMEMORY; }
    *ppSurf = (UmeshuIDirect3DSurface9*)surf;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_set_ds(UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DSurface9* surf) {
    umeshu_d3d9_set_target_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.surface = umeshu_proxy_get_handle(surf, UMESHU_DXMT_KIND_D3D9_SURFACE);
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_DEPTH_STENCIL, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_get_ds(UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DSurface9** ppSurf) {
    if (!ppSurf) return UMESHU_D3DERR_INVALIDCALL;
    *ppSurf = NULL;
    umeshu_d3d9_dev_handle_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_DEPTH_STENCIL, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_handle) return hr;
    ProxyD3d9Object* surf = alloc_d3d9_obj(&g_surface_vtbl, UMESHU_DXMT_KIND_D3D9_SURFACE, p.out_handle, self, 0);
    if (!surf) { release_raw_handle(p.out_handle); return E_OUTOFMEMORY; }
    *ppSurf = (UmeshuIDirect3DSurface9*)surf;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_begin_scene(UmeshuIDirect3DDevice9Ex* self) {
    umeshu_d3d9_dev_simple_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_BEGIN_SCENE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_end_scene(UmeshuIDirect3DDevice9Ex* self) {
    umeshu_d3d9_dev_simple_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_END_SCENE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_clear(
    UmeshuIDirect3DDevice9Ex* self, DWORD count, const UMESHU_D3DRECT* rects,
    DWORD flags, UMESHU_D3DCOLOR color, FLOAT z, DWORD stencil)
{
    umeshu_d3d9_clear_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.count = count;
    p.flags = flags;
    p.color = color;
    p.z = z;
    p.stencil = stencil;
    p.rects_ptr = (uint64_t)(uintptr_t)rects;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_CLEAR, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_set_transform(UmeshuIDirect3DDevice9Ex* self, UINT state, const UMESHU_D3DMATRIX* mat) {
    if (!mat) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_transform_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.state = state;
    memcpy(p.matrix.m, mat, sizeof(p.matrix.m));
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_TRANSFORM, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_get_transform(UmeshuIDirect3DDevice9Ex* self, UINT state, UMESHU_D3DMATRIX* mat) {
    if (!mat) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_transform_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.state = state;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_TRANSFORM, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) memcpy(mat, p.matrix.m, sizeof(p.matrix.m));
    return hr;
}

static HRESULT UMESHU_STDCALL dev_mul_transform(UmeshuIDirect3DDevice9Ex* self, UINT state, const UMESHU_D3DMATRIX* mat) {
    if (!mat) return UMESHU_D3DERR_INVALIDCALL;
    UMESHU_D3DMATRIX cur;
    HRESULT hr = dev_get_transform(self, state, &cur);
    if (FAILED(hr)) return hr;
    UMESHU_D3DMATRIX res;
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            float sum = 0.0f;
            for (int k = 0; k < 4; k++) sum += mat->m[r][k] * cur.m[k][c];
            res.m[r][c] = sum;
        }
    }
    return dev_set_transform(self, state, &res);
}

static HRESULT UMESHU_STDCALL dev_set_viewport(UmeshuIDirect3DDevice9Ex* self, const UMESHU_D3DVIEWPORT9* vp) {
    if (!vp) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_viewport_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.viewport.x = vp->X; p.viewport.y = vp->Y;
    p.viewport.width = vp->Width; p.viewport.height = vp->Height;
    p.viewport.min_z = vp->MinZ; p.viewport.max_z = vp->MaxZ;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_VIEWPORT, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_get_viewport(UmeshuIDirect3DDevice9Ex* self, UMESHU_D3DVIEWPORT9* vp) {
    if (!vp) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_viewport_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_VIEWPORT, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        vp->X = p.viewport.x; vp->Y = p.viewport.y;
        vp->Width = p.viewport.width; vp->Height = p.viewport.height;
        vp->MinZ = p.viewport.min_z; vp->MaxZ = p.viewport.max_z;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL dev_set_material(UmeshuIDirect3DDevice9Ex* self, const UMESHU_D3DMATERIAL9* mat) {
    if (!mat) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_material_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    memcpy(&p.material, mat, sizeof(p.material));
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_MATERIAL, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_material(UmeshuIDirect3DDevice9Ex* s, UMESHU_D3DMATERIAL9* out) {
    if (!out) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_material_params_t p = {0};
    p.device = ((ProxyD3d9Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_MATERIAL, &p, sizeof(p));
    if (SUCCEEDED(hr)) memcpy(out, &p.material, sizeof(*out));
    return hr;
}

static HRESULT UMESHU_STDCALL dev_set_light(UmeshuIDirect3DDevice9Ex* self, DWORD idx, const UMESHU_D3DLIGHT9* light) {
    if (!light) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_light_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.index = idx;
    memcpy(&p.light, light, sizeof(p.light));
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_LIGHT, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_light(UmeshuIDirect3DDevice9Ex* s, DWORD index, UMESHU_D3DLIGHT9* out) {
    if (!out) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_light_params_t p = {0};
    p.device = ((ProxyD3d9Object*)s)->base.handle;
    p.index = index;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT, &p, sizeof(p));
    if (SUCCEEDED(hr)) memcpy(out, &p.light, sizeof(*out));
    return hr;
}

static HRESULT UMESHU_STDCALL dev_light_enable(UmeshuIDirect3DDevice9Ex* self, DWORD idx, BOOL en) {
    umeshu_d3d9_state_kv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.index = idx;
    p.value = en ? 1u : 0u;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_LIGHT_ENABLE, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_light_enable(UmeshuIDirect3DDevice9Ex* s, DWORD index, BOOL* out) {
    if (!out) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_state_kv_params_t p = {0};
    p.device = ((ProxyD3d9Object*)s)->base.handle;
    p.index = index;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_LIGHT_ENABLE, &p, sizeof(p));
    if (SUCCEEDED(hr)) *out = (BOOL)p.value;
    return hr;
}
static HRESULT UMESHU_STDCALL dev_set_clip_plane(UmeshuIDirect3DDevice9Ex* s, DWORD index, const FLOAT* value) {
    return clip_call((UmeshuProxyBase*)s, UMESHU_DXMT_OP_D3D9_DEV_CLIP_STATE, UMESHU_SET_CLIP_PLANE, index, value, NULL);
}
static HRESULT UMESHU_STDCALL dev_get_clip_plane(UmeshuIDirect3DDevice9Ex* s, DWORD index, FLOAT* value) {
    return clip_call((UmeshuProxyBase*)s, UMESHU_DXMT_OP_D3D9_DEV_CLIP_STATE, UMESHU_GET_CLIP_PLANE, index, NULL, value);
}

static HRESULT UMESHU_STDCALL dev_set_render_state(UmeshuIDirect3DDevice9Ex* self, UINT state, DWORD val) {
    umeshu_d3d9_state_kv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.key = state;
    p.value = val;
    D3DDeviceCache* cache = ((ProxyD3d9Object*)self)->cache;
    D3DScalar* slot = state < 256 ? &cache->state.render[state] : NULL;
    return state_call(cache, D3D_SET_SCALAR, slot, val,
                      UMESHU_DXMT_OP_D3D9_DEV_SET_RENDER_STATE, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_get_render_state(UmeshuIDirect3DDevice9Ex* self, UINT state, DWORD* pVal) {
    if (!pVal) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_state_kv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.key = state;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_RENDER_STATE, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) *pVal = p.value;
    return hr;
}

static HRESULT UMESHU_STDCALL dev_create_sb(UmeshuIDirect3DDevice9Ex* self, UINT type, UmeshuIDirect3DStateBlock9** ppSB) {
    if (!ppSB) return UMESHU_D3DERR_INVALIDCALL;
    *ppSB = NULL;
    umeshu_d3d9_state_block_create_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.sb_type = type;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_CREATE_STATE_BLOCK, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_state_block) return hr;
    ProxyD3d9Object* sb = alloc_d3d9_obj(&g_sb_vtbl, UMESHU_DXMT_KIND_D3D9_STATE_BLOCK, p.out_state_block, self, 0);
    if (!sb) { release_raw_handle(p.out_state_block); return E_OUTOFMEMORY; }
    d3d9_common_addref(self);
    *ppSB = (UmeshuIDirect3DStateBlock9*)sb;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_begin_sb(UmeshuIDirect3DDevice9Ex* self) {
    umeshu_d3d9_dev_simple_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    D3DDeviceCache* cache = ((ProxyD3d9Object*)self)->cache;
    return state_call(cache, D3D_BEGIN_BLOCK, NULL, 0,
                      UMESHU_DXMT_OP_D3D9_DEV_BEGIN_STATE_BLOCK, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_end_sb(UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DStateBlock9** ppSB) {
    if (!ppSB) return UMESHU_D3DERR_INVALIDCALL;
    *ppSB = NULL;
    umeshu_d3d9_state_block_create_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    D3DDeviceCache* cache = ((ProxyD3d9Object*)self)->cache;
    HRESULT hr = state_call(cache, D3D_END_BLOCK, NULL, 0,
                      UMESHU_DXMT_OP_D3D9_DEV_END_STATE_BLOCK, &p, sizeof(p));
    if (FAILED(hr) || !p.out_state_block) return hr;
    ProxyD3d9Object* sb = alloc_d3d9_obj(&g_sb_vtbl, UMESHU_DXMT_KIND_D3D9_STATE_BLOCK, p.out_state_block, self, 0);
    if (!sb) { release_raw_handle(p.out_state_block); return E_OUTOFMEMORY; }
    d3d9_common_addref(self);
    *ppSB = (UmeshuIDirect3DStateBlock9*)sb;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_set_clip_status(UmeshuIDirect3DDevice9Ex* s, const UMESHU_D3DCLIPSTATUS9* value) {
    return clip_call((UmeshuProxyBase*)s, UMESHU_DXMT_OP_D3D9_DEV_CLIP_STATE, UMESHU_SET_CLIP_STATUS, 0, value, NULL);
}
static HRESULT UMESHU_STDCALL dev_get_clip_status(UmeshuIDirect3DDevice9Ex* s, UMESHU_D3DCLIPSTATUS9* value) {
    return clip_call((UmeshuProxyBase*)s, UMESHU_DXMT_OP_D3D9_DEV_CLIP_STATE, UMESHU_GET_CLIP_STATUS, 0, NULL, value);
}

static HRESULT UMESHU_STDCALL dev_get_texture(UmeshuIDirect3DDevice9Ex* self, DWORD stage, UmeshuIDirect3DBaseTexture9** ppTex) {
    if (!ppTex) return UMESHU_D3DERR_INVALIDCALL;
    *ppTex = NULL;
    umeshu_d3d9_set_texture_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.stage = stage;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_TEXTURE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr)) return hr;
    if (p.texture) {
        ProxyD3d9Object* t = alloc_d3d9_obj(&g_texture_vtbl, UMESHU_DXMT_KIND_D3D9_TEXTURE, p.texture, self, 0);
        if (!t) { release_raw_handle(p.texture); return E_OUTOFMEMORY; }
        *ppTex = (UmeshuIDirect3DBaseTexture9*)t;
    }
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_set_texture(UmeshuIDirect3DDevice9Ex* self, DWORD stage, UmeshuIDirect3DBaseTexture9* tex) {
    umeshu_d3d9_set_texture_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.stage = stage;
    p.texture = umeshu_proxy_get_handle(tex, UMESHU_DXMT_KIND_D3D9_TEXTURE);
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_TEXTURE, &p, (uint32_t)sizeof(p));
}

static HRESULT get_indexed_state(ProxyD3d9Object* dev, UINT index, UINT key, DWORD* out,
                                 D3DScalar* slot, uint32_t opcode) {
    if (!out) return UMESHU_D3DERR_INVALIDCALL;
    D3DDeviceCache* cache = dev->cache;
    cache_lock(cache);
    int cacheable = slot && !cache->pending && !cache->recording;
    uint64_t epoch = cache->state_epoch;
    if (cacheable && slot->valid) {
        *out = slot->value;
        cache_unlock(cache);
        return S_OK;
    }
    cache_unlock(cache);
    umeshu_d3d9_state_kv_params_t p = {0};
    p.device = dev->base.handle;
    p.index = index;
    p.key = key;
    HRESULT hr = umeshu_proxy_call(opcode, &p, sizeof(p));
    if (SUCCEEDED(hr)) {
        *out = p.value;
        if (cacheable) {
            cache_lock(cache);
            if (epoch == cache->state_epoch) *slot = (D3DScalar){p.value, 1};
            cache_unlock(cache);
        }
    }
    return hr;
}

static HRESULT UMESHU_STDCALL dev_get_tss(UmeshuIDirect3DDevice9Ex* s, DWORD stage, UINT type, DWORD* v) {
    ProxyD3d9Object* dev = (ProxyD3d9Object*)s;
    D3DScalar* slot = stage < 8 && type && type <= 32 ? &dev->cache->state.stage[stage][type] : NULL;
    return get_indexed_state(dev, stage, type, v, slot, UMESHU_DXMT_OP_D3D9_DEV_GET_TEX_STAGE_STATE);
}
static HRESULT UMESHU_STDCALL dev_set_tss(UmeshuIDirect3DDevice9Ex* self, DWORD stage, UINT type, DWORD val) {
    umeshu_d3d9_state_kv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.index = stage; p.key = type; p.value = val;
    D3DDeviceCache* cache = ((ProxyD3d9Object*)self)->cache;
    /* DXMT clamps out-of-range stages/types. Forward those calls and
     * invalidate the aliased slot instead of caching a second copy. */
    UINT stage_idx = stage < 8 ? stage : 7;
    UINT key = type && type <= 32 ? type : 32;
    D3DScalar* slot = &cache->state.stage[stage_idx][key];
    D3DStateOp op = stage_idx == stage && key == type ? D3D_SET_SCALAR : D3D_INVALIDATE_SCALAR;
    return state_call(cache, op, slot, val,
                      UMESHU_DXMT_OP_D3D9_DEV_SET_TEX_STAGE_STATE, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_get_sampler_state(UmeshuIDirect3DDevice9Ex* s, DWORD smp, UINT type, DWORD* v) {
    ProxyD3d9Object* dev = (ProxyD3d9Object*)s;
    D3DScalar* slot = smp < 16 && type < 16 ? &dev->cache->state.sampler[smp][type] : NULL;
    return get_indexed_state(dev, smp, type, v, slot, UMESHU_DXMT_OP_D3D9_DEV_GET_SAMPLER_STATE);
}
static HRESULT UMESHU_STDCALL dev_set_sampler_state(UmeshuIDirect3DDevice9Ex* self, DWORD smp, UINT type, DWORD val) {
    umeshu_d3d9_state_kv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.index = smp; p.key = type; p.value = val;
    D3DDeviceCache* cache = ((ProxyD3d9Object*)self)->cache;
    D3DScalar* slot = smp < 16 && type < 16 ? &cache->state.sampler[smp][type] : NULL;
    return state_call(cache, D3D_SET_SCALAR, slot, val,
                      UMESHU_DXMT_OP_D3D9_DEV_SET_SAMPLER_STATE, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_validate(UmeshuIDirect3DDevice9Ex* s, DWORD* passes) { (void)s; if (passes) *passes = 1; return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_set_palette(UmeshuIDirect3DDevice9Ex* s, UINT n, const PALETTEENTRY* e) {
    return color_call((UmeshuProxyBase*)s, UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE, UMESHU_SET_PALETTE, n, 0, e, NULL);
}
static HRESULT UMESHU_STDCALL dev_get_palette(UmeshuIDirect3DDevice9Ex* s, UINT n, PALETTEENTRY* e) {
    return color_call((UmeshuProxyBase*)s, UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE, UMESHU_GET_PALETTE, n, 0, NULL, e);
}
static HRESULT UMESHU_STDCALL dev_set_cur_palette(UmeshuIDirect3DDevice9Ex* s, UINT n) {
    return color_call((UmeshuProxyBase*)s, UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE, UMESHU_SET_CURRENT_PALETTE, n, 0, NULL, NULL);
}
static HRESULT UMESHU_STDCALL dev_get_cur_palette(UmeshuIDirect3DDevice9Ex* s, UINT* n) {
    return color_call((UmeshuProxyBase*)s, UMESHU_DXMT_OP_D3D9_DEV_COLOR_STATE, UMESHU_GET_CURRENT_PALETTE, 0, 0, NULL, n);
}

static HRESULT UMESHU_STDCALL dev_set_scissor(UmeshuIDirect3DDevice9Ex* self, const RECT* rect) {
    if (!rect) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_scissor_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.rect.left = rect->left; p.rect.top = rect->top;
    p.rect.right = rect->right; p.rect.bottom = rect->bottom;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_SCISSOR_RECT, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_scissor(UmeshuIDirect3DDevice9Ex* self, RECT* rect) {
    if (!rect) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_scissor_params_t p = {0};
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_SCISSOR_RECT, &p, sizeof(p));
    if (SUCCEEDED(hr)) memcpy(rect, &p.rect, sizeof(*rect));
    return hr;
}
static HRESULT UMESHU_STDCALL dev_set_swvp(UmeshuIDirect3DDevice9Ex* s, BOOL b) { ((ProxyD3d9Object*)s)->swvp = b; return UMESHU_D3D_OK; }
static BOOL    UMESHU_STDCALL dev_get_swvp(UmeshuIDirect3DDevice9Ex* s) { return ((ProxyD3d9Object*)s)->swvp; }
static HRESULT UMESHU_STDCALL dev_set_npatch(UmeshuIDirect3DDevice9Ex* s, FLOAT v) { ((ProxyD3d9Object*)s)->npatch_mode = v; return UMESHU_D3D_OK; }
static FLOAT   UMESHU_STDCALL dev_get_npatch(UmeshuIDirect3DDevice9Ex* s) { return ((ProxyD3d9Object*)s)->npatch_mode; }

static HRESULT UMESHU_STDCALL dev_draw_prim(UmeshuIDirect3DDevice9Ex* self, UINT type, UINT startV, UINT count) {
    umeshu_d3d9_draw_primitive_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.primitive_type = type; p.start_vertex = startV; p.primitive_count = count;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_draw_indexed_prim(
    UmeshuIDirect3DDevice9Ex* self, UINT type, INT baseV, UINT minV, UINT numV, UINT startI, UINT count)
{
    umeshu_d3d9_draw_indexed_prim_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.primitive_type = type;
    p.base_vertex_index = baseV;
    p.min_vertex_index = minV;
    p.num_vertices = numV;
    p.start_index = startI;
    p.primitive_count = count;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_draw_prim_up(
    UmeshuIDirect3DDevice9Ex* self, UINT type, UINT count, const void* vbData, UINT stride)
{
    umeshu_d3d9_draw_up_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.primitive_type = type;
    p.primitive_count = count;
    p.vertex_stride = stride;
    p.vertex_data_ptr = (uint64_t)(uintptr_t)vbData;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_DRAW_PRIMITIVE_UP, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_draw_indexed_prim_up(
    UmeshuIDirect3DDevice9Ex* self, UINT type, UINT minV, UINT numV, UINT count,
    const void* ibData, UINT ibFmt, const void* vbData, UINT stride)
{
    umeshu_d3d9_draw_up_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.primitive_type = type;
    p.min_vertex_index = minV;
    p.num_vertices = numV;
    p.primitive_count = count;
    p.index_format = ibFmt;
    p.vertex_stride = stride;
    p.vertex_data_ptr = (uint64_t)(uintptr_t)vbData;
    p.index_data_ptr = (uint64_t)(uintptr_t)ibData;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_DRAW_INDEXED_PRIM_UP, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_process_verts(
    UmeshuIDirect3DDevice9Ex* s, UINT a, UINT b, UINT c, UmeshuIDirect3DVertexBuffer9* d, UmeshuIDirect3DVertexDeclaration9* e, DWORD f)
{
    (void)s; (void)a; (void)b; (void)c; (void)d; (void)e; (void)f;
    return E_NOTIMPL;
}

static HRESULT UMESHU_STDCALL dev_create_vdecl(
    UmeshuIDirect3DDevice9Ex* self, const UMESHU_D3DVERTEXELEMENT9* elems, UmeshuIDirect3DVertexDeclaration9** ppDecl)
{
    if (!elems || !ppDecl) return UMESHU_D3DERR_INVALIDCALL;
    *ppDecl = NULL;
    UINT count = 0;
    while (count < UMESHU_D3D9_MAX_DECL_ELEMS) {
        if (elems[count].Stream == 0xFFu) {
            count++;
            break;
        }
        count++;
    }
    umeshu_d3d9_create_vertex_decl_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.elements_ptr = (uint64_t)(uintptr_t)elems;
    p.num_elements = count;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_CREATE_VERTEX_DECL, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_decl) return hr;
    ProxyD3d9Object* decl = alloc_d3d9_obj(&g_vdecl_vtbl, UMESHU_DXMT_KIND_D3D9_VERTEX_DECL, p.out_decl, self, 0);
    if (!decl) { release_raw_handle(p.out_decl); return E_OUTOFMEMORY; }
    decl->decl_count = count;
    memcpy(decl->decl_elems, elems, count * sizeof(UMESHU_D3DVERTEXELEMENT9));
    *ppDecl = (UmeshuIDirect3DVertexDeclaration9*)decl;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_set_vdecl(UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DVertexDeclaration9* decl) {
    umeshu_d3d9_set_object_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.object = umeshu_proxy_get_handle(decl, UMESHU_DXMT_KIND_D3D9_VERTEX_DECL);
    D3DDeviceCache* cache = ((ProxyD3d9Object*)self)->cache;
    return state_call(cache, D3D_INVALIDATE_SCALAR, &cache->state.vertex, 0,
                      UMESHU_DXMT_OP_D3D9_DEV_SET_VERTEX_DECL, &p, sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_vdecl(UmeshuIDirect3DDevice9Ex* s, UmeshuIDirect3DVertexDeclaration9** d) {
    (void)s; if (d) *d = NULL; return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_set_fvf(UmeshuIDirect3DDevice9Ex* self, DWORD fvf) {
    umeshu_d3d9_dev_u32_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.in_value = fvf;
    D3DDeviceCache* cache = ((ProxyD3d9Object*)self)->cache;
    return state_call(cache, D3D_SET_SCALAR, &cache->state.vertex, fvf,
                      UMESHU_DXMT_OP_D3D9_DEV_SET_FVF, &p, sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_fvf(UmeshuIDirect3DDevice9Ex* self, DWORD* fvf) {
    if (!fvf) return UMESHU_D3DERR_INVALIDCALL;
    /* SetFVF(0) can succeed without replacing the current declaration. */
    D3DDeviceCache* cache = ((ProxyD3d9Object*)self)->cache;
    cache_lock(cache);
    if (!cache->recording && !cache->pending && cache->state.vertex.valid && cache->state.vertex.value) {
        *fvf = cache->state.vertex.value;
        cache_unlock(cache);
        return S_OK;
    }
    cache_unlock(cache);
    umeshu_d3d9_dev_u32_out_params_t p = {0};
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_GET_FVF, &p, sizeof(p));
    if (SUCCEEDED(hr)) *fvf = p.out_value;
    return hr;
}

static HRESULT dev_create_shader_common(
    UmeshuIDirect3DDevice9Ex* self, uint32_t opcode, uint32_t kind, const void* vtbl,
    const DWORD* fn, void** ppOut)
{
    if (!fn || !ppOut) return UMESHU_D3DERR_INVALIDCALL;
    *ppOut = NULL;
    const uint32_t dwords = measure_shader_dwords(fn);
    umeshu_d3d9_create_shader_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.bytecode_ptr = (uint64_t)(uintptr_t)fn;
    p.bytecode_dwords = dwords;
    HRESULT hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_shader) return hr;
    ProxyD3d9Object* sh = alloc_d3d9_obj(vtbl, kind, p.out_shader, self, 0);
    if (!sh) { release_raw_handle(p.out_shader); return E_OUTOFMEMORY; }
    if (dwords > 0) {
        sh->shader_tokens = (uint32_t*)malloc((size_t)dwords * 4u);
        if (sh->shader_tokens) {
            memcpy(sh->shader_tokens, fn, (size_t)dwords * 4u);
            sh->shader_dwords = dwords;
        }
    }
    *ppOut = sh;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL dev_create_vs(UmeshuIDirect3DDevice9Ex* s, const DWORD* fn, UmeshuIDirect3DVertexShader9** out) {
    return dev_create_shader_common(s, UMESHU_DXMT_OP_D3D9_DEV_CREATE_VS, UMESHU_DXMT_KIND_D3D9_VERTEX_SHADER, &g_vs_vtbl, fn, (void**)out);
}
static HRESULT UMESHU_STDCALL dev_set_vs(UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DVertexShader9* sh) {
    umeshu_d3d9_set_object_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.object = umeshu_proxy_get_handle(sh, UMESHU_DXMT_KIND_D3D9_VERTEX_SHADER);
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_VS, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_vs(UmeshuIDirect3DDevice9Ex* s, UmeshuIDirect3DVertexShader9** out) { (void)s; if (out) *out = NULL; return UMESHU_D3D_OK; }

static HRESULT dev_set_const_common(UmeshuIDirect3DDevice9Ex* self, uint32_t opcode, UINT start, const void* data, UINT count) {
    umeshu_d3d9_set_shader_const_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.start_register = start;
    p.count = count;
    p.data_ptr = (uint64_t)(uintptr_t)data;
    return umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev_set_vs_const_f(UmeshuIDirect3DDevice9Ex* s, UINT st, const FLOAT* d, UINT n) { return dev_set_const_common(s, UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_F, st, d, n); }
static HRESULT UMESHU_STDCALL dev_get_vs_const_f(UmeshuIDirect3DDevice9Ex* s, UINT st, FLOAT* d, UINT n) { (void)s; (void)st; if (d) memset(d, 0, (size_t)n * 16u); return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_set_vs_const_i(UmeshuIDirect3DDevice9Ex* s, UINT st, const int* d, UINT n) { return dev_set_const_common(s, UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_I, st, d, n); }
static HRESULT UMESHU_STDCALL dev_get_vs_const_i(UmeshuIDirect3DDevice9Ex* s, UINT st, int* d, UINT n) { (void)s; (void)st; if (d) memset(d, 0, (size_t)n * 16u); return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_set_vs_const_b(UmeshuIDirect3DDevice9Ex* s, UINT st, const BOOL* d, UINT n) { return dev_set_const_common(s, UMESHU_DXMT_OP_D3D9_DEV_SET_VS_CONST_B, st, d, n); }
static HRESULT UMESHU_STDCALL dev_get_vs_const_b(UmeshuIDirect3DDevice9Ex* s, UINT st, BOOL* d, UINT n) { (void)s; (void)st; if (d) memset(d, 0, (size_t)n * sizeof(BOOL)); return UMESHU_D3D_OK; }

static HRESULT UMESHU_STDCALL dev_set_stream_source(
    UmeshuIDirect3DDevice9Ex* self, UINT stream, UmeshuIDirect3DVertexBuffer9* vb, UINT offset, UINT stride)
{
    umeshu_d3d9_set_stream_source_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.vb = umeshu_proxy_get_handle(vb, UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER);
    p.stream_number = stream;
    p.offset_in_bytes = offset;
    p.stride = stride;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_stream_source(UmeshuIDirect3DDevice9Ex* s, UINT st, UmeshuIDirect3DVertexBuffer9** vb, UINT* off, UINT* stride) {
    (void)s; (void)st; if (vb) *vb = NULL; if (off) *off = 0; if (stride) *stride = 0; return UMESHU_D3D_OK;
}
static HRESULT UMESHU_STDCALL dev_set_stream_freq(UmeshuIDirect3DDevice9Ex* self, UINT stream, UINT setting) {
    umeshu_d3d9_state_kv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.index = stream; p.value = setting;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_STREAM_SOURCE_FREQ, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_stream_freq(UmeshuIDirect3DDevice9Ex* s, UINT st, UINT* v) {
    if (!v) return UMESHU_D3DERR_INVALIDCALL;
    DWORD value;
    HRESULT hr = get_indexed_state((ProxyD3d9Object*)s, st, 0, &value, NULL,
                                   UMESHU_DXMT_OP_D3D9_DEV_GET_STREAM_SOURCE_FREQ);
    if (SUCCEEDED(hr)) *v = value;
    return hr;
}

static HRESULT UMESHU_STDCALL dev_set_indices(UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DIndexBuffer9* ib) {
    umeshu_d3d9_set_object_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.object = umeshu_proxy_get_handle(ib, UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER);
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_INDICES, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_indices(UmeshuIDirect3DDevice9Ex* s, UmeshuIDirect3DIndexBuffer9** ib) { (void)s; if (ib) *ib = NULL; return UMESHU_D3D_OK; }

static HRESULT UMESHU_STDCALL dev_create_ps(UmeshuIDirect3DDevice9Ex* s, const DWORD* fn, UmeshuIDirect3DPixelShader9** out) {
    return dev_create_shader_common(s, UMESHU_DXMT_OP_D3D9_DEV_CREATE_PS, UMESHU_DXMT_KIND_D3D9_PIXEL_SHADER, &g_ps_vtbl, fn, (void**)out);
}
static HRESULT UMESHU_STDCALL dev_set_ps(UmeshuIDirect3DDevice9Ex* self, UmeshuIDirect3DPixelShader9* sh) {
    umeshu_d3d9_set_object_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.object = umeshu_proxy_get_handle(sh, UMESHU_DXMT_KIND_D3D9_PIXEL_SHADER);
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_SET_PS, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL dev_get_ps(UmeshuIDirect3DDevice9Ex* s, UmeshuIDirect3DPixelShader9** out) { (void)s; if (out) *out = NULL; return UMESHU_D3D_OK; }

static HRESULT UMESHU_STDCALL dev_set_ps_const_f(UmeshuIDirect3DDevice9Ex* s, UINT st, const FLOAT* d, UINT n) { return dev_set_const_common(s, UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_F, st, d, n); }
static HRESULT UMESHU_STDCALL dev_get_ps_const_f(UmeshuIDirect3DDevice9Ex* s, UINT st, FLOAT* d, UINT n) { (void)s; (void)st; if (d) memset(d, 0, (size_t)n * 16u); return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_set_ps_const_i(UmeshuIDirect3DDevice9Ex* s, UINT st, const int* d, UINT n) { return dev_set_const_common(s, UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_I, st, d, n); }
static HRESULT UMESHU_STDCALL dev_get_ps_const_i(UmeshuIDirect3DDevice9Ex* s, UINT st, int* d, UINT n) { (void)s; (void)st; if (d) memset(d, 0, (size_t)n * 16u); return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_set_ps_const_b(UmeshuIDirect3DDevice9Ex* s, UINT st, const BOOL* d, UINT n) { return dev_set_const_common(s, UMESHU_DXMT_OP_D3D9_DEV_SET_PS_CONST_B, st, d, n); }
static HRESULT UMESHU_STDCALL dev_get_ps_const_b(UmeshuIDirect3DDevice9Ex* s, UINT st, BOOL* d, UINT n) { (void)s; (void)st; if (d) memset(d, 0, (size_t)n * sizeof(BOOL)); return UMESHU_D3D_OK; }

static HRESULT UMESHU_STDCALL dev_draw_rect_patch(UmeshuIDirect3DDevice9Ex* s, UINT h, const FLOAT* segs, const void* info) { (void)s; (void)h; (void)segs; (void)info; return E_NOTIMPL; }
static HRESULT UMESHU_STDCALL dev_draw_tri_patch(UmeshuIDirect3DDevice9Ex* s, UINT h, const FLOAT* segs, const void* info) { (void)s; (void)h; (void)segs; (void)info; return E_NOTIMPL; }
static HRESULT UMESHU_STDCALL dev_delete_patch(UmeshuIDirect3DDevice9Ex* s, UINT h) { (void)s; (void)h; return UMESHU_D3D_OK; }

static HRESULT UMESHU_STDCALL dev_create_query(UmeshuIDirect3DDevice9Ex* self, UINT type, UmeshuIDirect3DQuery9** ppQuery) {
    if (!ppQuery) return UMESHU_D3D_OK; /* D3D9 spec: NULL ppQuery tests query type support */
    *ppQuery = NULL;
    umeshu_d3d9_create_query_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d9Object*)self)->base.handle;
    p.query_type = type;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_DEV_CREATE_QUERY, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_query) return hr;
    ProxyD3d9Object* q = alloc_d3d9_obj(&g_query_vtbl, UMESHU_DXMT_KIND_D3D9_QUERY, p.out_query, self, 0);
    if (!q) { release_raw_handle(p.out_query); return E_OUTOFMEMORY; }
    q->query_type = type;
    *ppQuery = (UmeshuIDirect3DQuery9*)q;
    return UMESHU_D3D_OK;
}

/* IDirect3DDevice9Ex slots 119..133 */
static HRESULT UMESHU_STDCALL dev_set_conv_mono(UmeshuIDirect3DDevice9Ex* s, UINT w, UINT h, FLOAT* r, FLOAT* c) { (void)s; (void)w; (void)h; (void)r; (void)c; return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_compose_rects(UmeshuIDirect3DDevice9Ex* s, UmeshuIDirect3DSurface9* a, UmeshuIDirect3DSurface9* b, UmeshuIDirect3DVertexBuffer9* c, UINT d, UmeshuIDirect3DVertexBuffer9* e, UINT f, int g, int h) { (void)s; (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; return E_NOTIMPL; }
static HRESULT UMESHU_STDCALL dev_present_ex(UmeshuIDirect3DDevice9Ex* self, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty, DWORD flags) {
    return dev_present_impl(self, src, dst, wnd, dirty, flags, 1);
}
static HRESULT UMESHU_STDCALL dev_get_gpu_prio(UmeshuIDirect3DDevice9Ex* s, INT* p) { if (p) *p = ((ProxyD3d9Object*)s)->gpu_thread_priority; return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_set_gpu_prio(UmeshuIDirect3DDevice9Ex* s, INT p) { ((ProxyD3d9Object*)s)->gpu_thread_priority = p; return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_wait_vblank(UmeshuIDirect3DDevice9Ex* s, UINT i) {
    return raster_status(s, i, NULL, UMESHU_DXMT_OP_D3D9_DEV_WAIT_VBLANK);
}
static HRESULT UMESHU_STDCALL dev_check_residency(UmeshuIDirect3DDevice9Ex* s, UmeshuIDirect3DResource9** r, UINT n) { (void)s; (void)r; (void)n; return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_set_max_latency(UmeshuIDirect3DDevice9Ex* s, UINT l) { ((ProxyD3d9Object*)s)->max_frame_latency = l; return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_get_max_latency(UmeshuIDirect3DDevice9Ex* s, UINT* l) { if (l) *l = ((ProxyD3d9Object*)s)->max_frame_latency; return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_check_dev_state(UmeshuIDirect3DDevice9Ex* s, HWND w) { (void)s; (void)w; return UMESHU_D3D_OK; }
static HRESULT UMESHU_STDCALL dev_create_rt_ex(UmeshuIDirect3DDevice9Ex* s, UINT w, UINT h, UINT f, UINT ms, DWORD msq, BOOL lk, UmeshuIDirect3DSurface9** pp, HANDLE* sh, DWORD u) {
    (void)u; return dev_create_rt(s, w, h, f, ms, msq, lk, pp, sh);
}
static HRESULT UMESHU_STDCALL dev_create_offscreen_ex(UmeshuIDirect3DDevice9Ex* s, UINT w, UINT h, UINT f, UINT pl, UmeshuIDirect3DSurface9** pp, HANDLE* sh, DWORD u) {
    (void)u; return dev_create_offscreen_surf(s, w, h, f, pl, pp, sh);
}
static HRESULT UMESHU_STDCALL dev_create_ds_ex(UmeshuIDirect3DDevice9Ex* s, UINT w, UINT h, UINT f, UINT ms, DWORD msq, BOOL dc, UmeshuIDirect3DSurface9** pp, HANDLE* sh, DWORD u) {
    (void)u; return dev_create_ds(s, w, h, f, ms, msq, dc, pp, sh);
}
static HRESULT UMESHU_STDCALL dev_reset_ex(UmeshuIDirect3DDevice9Ex* self, UMESHU_D3DPRESENT_PARAMETERS* pp, UMESHU_D3DDISPLAYMODEEX* dm) {
    return dev_reset_impl(self, pp, dm, 1);
}
static HRESULT UMESHU_STDCALL dev_get_display_mode_ex(UmeshuIDirect3DDevice9Ex* self, UINT iSC, UMESHU_D3DDISPLAYMODEEX* dm, UINT* rot) {
    UMESHU_D3DDISPLAYMODE m;
    HRESULT hr = dev_get_display_mode(self, iSC, &m);
    if (FAILED(hr)) return hr;
    if (dm) {
        dm->Size = sizeof(*dm);
        dm->Width = m.Width; dm->Height = m.Height;
        dm->RefreshRate = m.RefreshRate; dm->Format = m.Format;
        dm->ScanLineOrdering = UMESHU_D3DSCANLINEORDERING_PROGRESSIVE;
    }
    if (rot) *rot = UMESHU_D3DDISPLAYROTATION_IDENTITY;
    return UMESHU_D3D_OK;
}

static const UmeshuIDirect3DDevice9ExVtbl g_device_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DDevice9Ex*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DDevice9Ex*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DDevice9Ex*))d3d9_common_release,
    dev_test_coop,
    dev_get_avail_tex_mem,
    dev_evict_managed,
    dev_get_direct3d,
    dev_get_caps,
    dev_get_display_mode,
    dev_get_creation_params,
    dev_set_cursor_props,
    dev_set_cursor_pos,
    dev_show_cursor,
    dev_create_add_sc,
    dev_get_swapchain,
    dev_get_num_swapchains,
    dev_reset,
    dev_present,
    dev_get_back_buffer,
    dev_get_raster_status,
    dev_set_dialog_box,
    dev_set_gamma,
    dev_get_gamma,
    dev_create_texture,
    dev_create_vol_tex,
    dev_create_cube_tex,
    dev_create_vb,
    dev_create_ib,
    dev_create_rt,
    dev_create_ds,
    dev_update_surface,
    dev_update_texture,
    dev_get_rt_data,
    dev_get_front_buffer,
    dev_stretch_rect,
    dev_color_fill,
    dev_create_offscreen_surf,
    dev_set_rt,
    dev_get_rt,
    dev_set_ds,
    dev_get_ds,
    dev_begin_scene,
    dev_end_scene,
    dev_clear,
    dev_set_transform,
    dev_get_transform,
    dev_mul_transform,
    dev_set_viewport,
    dev_get_viewport,
    dev_set_material,
    dev_get_material,
    dev_set_light,
    dev_get_light,
    dev_light_enable,
    dev_get_light_enable,
    dev_set_clip_plane,
    dev_get_clip_plane,
    dev_set_render_state,
    dev_get_render_state,
    dev_create_sb,
    dev_begin_sb,
    dev_end_sb,
    dev_set_clip_status,
    dev_get_clip_status,
    dev_get_texture,
    dev_set_texture,
    dev_get_tss,
    dev_set_tss,
    dev_get_sampler_state,
    dev_set_sampler_state,
    dev_validate,
    dev_set_palette,
    dev_get_palette,
    dev_set_cur_palette,
    dev_get_cur_palette,
    dev_set_scissor,
    dev_get_scissor,
    dev_set_swvp,
    dev_get_swvp,
    dev_set_npatch,
    dev_get_npatch,
    dev_draw_prim,
    dev_draw_indexed_prim,
    dev_draw_prim_up,
    dev_draw_indexed_prim_up,
    dev_process_verts,
    dev_create_vdecl,
    dev_set_vdecl,
    dev_get_vdecl,
    dev_set_fvf,
    dev_get_fvf,
    dev_create_vs,
    dev_set_vs,
    dev_get_vs,
    dev_set_vs_const_f,
    dev_get_vs_const_f,
    dev_set_vs_const_i,
    dev_get_vs_const_i,
    dev_set_vs_const_b,
    dev_get_vs_const_b,
    dev_set_stream_source,
    dev_get_stream_source,
    dev_set_stream_freq,
    dev_get_stream_freq,
    dev_set_indices,
    dev_get_indices,
    dev_create_ps,
    dev_set_ps,
    dev_get_ps,
    dev_set_ps_const_f,
    dev_get_ps_const_f,
    dev_set_ps_const_i,
    dev_get_ps_const_i,
    dev_set_ps_const_b,
    dev_get_ps_const_b,
    dev_draw_rect_patch,
    dev_draw_tri_patch,
    dev_delete_patch,
    dev_create_query,
    /* IDirect3DDevice9Ex */
    dev_set_conv_mono,
    dev_compose_rects,
    dev_present_ex,
    dev_get_gpu_prio,
    dev_set_gpu_prio,
    dev_wait_vblank,
    dev_check_residency,
    dev_set_max_latency,
    dev_get_max_latency,
    dev_check_dev_state,
    dev_create_rt_ex,
    dev_create_offscreen_ex,
    dev_create_ds_ex,
    dev_reset_ex,
    dev_get_display_mode_ex,
};

/* ---------- IDirect3D9 / Ex ---------- */

static HRESULT UMESHU_STDCALL d3d9_reg_sw_dev(UmeshuIDirect3D9Ex* s, void* fn) { (void)s; (void)fn; return UMESHU_D3D_OK; }

static UINT UMESHU_STDCALL d3d9_get_adapter_count(UmeshuIDirect3D9Ex* self) {
    umeshu_d3d9_adapter_count_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_GET_ADAPTER_COUNT, &p, (uint32_t)sizeof(p)))) return 0;
    return p.out_count;
}

static HRESULT UMESHU_STDCALL d3d9_get_adapter_id(
    UmeshuIDirect3D9Ex* self, UINT adapter, DWORD flags, UMESHU_D3DADAPTER_IDENTIFIER9* pId)
{
    if (!pId) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_adapter_identifier_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = adapter;
    p.flags = flags;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_GET_ADAPTER_IDENTIFIER, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        memset(pId, 0, sizeof(*pId));
        memcpy(pId->Driver, p.identifier.driver, sizeof(pId->Driver));
        memcpy(pId->Description, p.identifier.description, sizeof(pId->Description));
        memcpy(pId->DeviceName, p.identifier.device_name, sizeof(pId->DeviceName));
        pId->DriverVersion.u.LowPart = p.identifier.driver_version_low;
        pId->DriverVersion.u.HighPart = p.identifier.driver_version_high;
        pId->VendorId = p.identifier.vendor_id;
        pId->DeviceId = p.identifier.device_id;
        pId->SubSysId = p.identifier.sub_sys_id;
        pId->Revision = p.identifier.revision;
        pId->DeviceIdentifier.Data1 = p.identifier.guid_data1;
        pId->DeviceIdentifier.Data2 = p.identifier.guid_data2;
        pId->DeviceIdentifier.Data3 = p.identifier.guid_data3;
        memcpy(pId->DeviceIdentifier.Data4, p.identifier.guid_data4, 8);
        pId->WHQLLevel = p.identifier.whql_level;
    }
    return hr;
}

static UINT UMESHU_STDCALL d3d9_get_mode_count(UmeshuIDirect3D9Ex* self, UINT adapter, UINT fmt) {
    umeshu_d3d9_adapter_mode_count_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = adapter; p.format = fmt;
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MODE_COUNT, &p, (uint32_t)sizeof(p)))) return 0;
    return p.out_count;
}

static HRESULT UMESHU_STDCALL d3d9_enum_modes(UmeshuIDirect3D9Ex* self, UINT adapter, UINT fmt, UINT mode, UMESHU_D3DDISPLAYMODE* pMode) {
    if (!pMode) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_enum_adapter_modes_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = adapter; p.format = fmt; p.mode_index = mode;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_ENUM_ADAPTER_MODES, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pMode->Width = p.out_mode.width; pMode->Height = p.out_mode.height;
        pMode->RefreshRate = p.out_mode.refresh_rate; pMode->Format = p.out_mode.format;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL d3d9_get_display_mode(UmeshuIDirect3D9Ex* self, UINT adapter, UMESHU_D3DDISPLAYMODE* pMode) {
    if (!pMode) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_adapter_display_mode_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = adapter;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_GET_ADAPTER_DISPLAY_MODE, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pMode->Width = p.out_mode.width; pMode->Height = p.out_mode.height;
        pMode->RefreshRate = p.out_mode.refresh_rate; pMode->Format = p.out_mode.format;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL d3d9_check_dev_type(UmeshuIDirect3D9Ex* self, UINT a, UINT dt, UINT af, UINT bbf, BOOL w) {
    umeshu_d3d9_check_device_type_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = a; p.dev_type = dt; p.adapter_format = af;
    p.back_buffer_format = bbf; p.windowed = w ? 1u : 0u;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_TYPE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL d3d9_check_dev_fmt(UmeshuIDirect3D9Ex* self, UINT a, UINT dt, UINT af, DWORD u, UINT rt, UINT cf) {
    umeshu_d3d9_check_device_format_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = a; p.dev_type = dt; p.adapter_format = af;
    p.usage = u; p.rtype = rt; p.check_format = cf;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL d3d9_check_ms(UmeshuIDirect3D9Ex* self, UINT a, UINT dt, UINT sf, BOOL w, UINT ms, DWORD* q) {
    umeshu_d3d9_check_multisample_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = a; p.dev_type = dt; p.surface_format = sf;
    p.windowed = w ? 1u : 0u; p.multi_sample_type = ms;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_MULTISAMPLE, &p, (uint32_t)sizeof(p));
    if (q) *q = p.out_quality_levels;
    return hr;
}

static HRESULT UMESHU_STDCALL d3d9_check_ds_match(UmeshuIDirect3D9Ex* self, UINT a, UINT dt, UINT af, UINT rtf, UINT dsf) {
    umeshu_d3d9_check_ds_match_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = a; p.dev_type = dt; p.adapter_format = af; p.rt_format = rtf; p.ds_format = dsf;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_CHECK_DEPTH_STENCIL_MATCH, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL d3d9_check_fmt_conv(UmeshuIDirect3D9Ex* self, UINT a, UINT dt, UINT sf, UINT tf) {
    umeshu_d3d9_check_format_conv_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = a; p.dev_type = dt; p.source_format = sf; p.target_format = tf;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_CHECK_DEVICE_FORMAT_CONV, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL d3d9_get_device_caps(UmeshuIDirect3D9Ex* self, UINT a, UINT dt, UMESHU_D3DCAPS9* pCaps) {
    if (!pCaps) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d9_get_caps_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = a; p.dev_type = dt;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_GET_DEVICE_CAPS, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) memcpy(pCaps, &p.out_caps, sizeof(*pCaps));
    return hr;
}

static HMONITOR UMESHU_STDCALL d3d9_get_adapter_monitor(UmeshuIDirect3D9Ex* self, UINT a) {
    umeshu_d3d9_get_monitor_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = a;
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_GET_ADAPTER_MONITOR, &p, (uint32_t)sizeof(p)))) return NULL;
    return (HMONITOR)(uintptr_t)p.out_monitor;
}

static HRESULT d3d9_create_device_impl(
    UmeshuIDirect3D9Ex* self, UINT adapter, UINT devType, HWND focusWnd, DWORD behaviorFlags,
    UMESHU_D3DPRESENT_PARAMETERS* pp, UMESHU_D3DDISPLAYMODEEX* dm, uint32_t is_ex, void** ppDev)
{
    if (!pp || !ppDev) return UMESHU_D3DERR_INVALIDCALL;
    *ppDev = NULL;
    umeshu_d3d9_create_device_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d9 = ((ProxyD3d9Object*)self)->base.handle;
    p.adapter = adapter;
    p.dev_type = devType;
    p.focus_window = (uint64_t)(uintptr_t)focusWnd;
    p.behavior_flags = behaviorFlags;
    p.is_ex = is_ex;
    pack_present_params(pp, focusWnd, &p.present_params);
    if (dm) {
        p.has_fullscreen_mode = 1;
        p.fullscreen_mode.size = dm->Size;
        p.fullscreen_mode.width = dm->Width;
        p.fullscreen_mode.height = dm->Height;
        p.fullscreen_mode.refresh_rate = dm->RefreshRate;
        p.fullscreen_mode.format = dm->Format;
        p.fullscreen_mode.scan_line_ordering = dm->ScanLineOrdering;
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_CREATE_DEVICE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_device) return hr;
    unpack_present_params(&p.present_params, pp);
    ProxyD3d9Object* dev = alloc_d3d9_obj(&g_device_vtbl, UMESHU_DXMT_KIND_D3D9_DEVICE,
                                          p.out_device, NULL, is_ex);
    if (!dev) { release_raw_handle(p.out_device); return E_OUTOFMEMORY; }
    dev->cached_pp = *pp;
    dev->focus_window = focusWnd;
    activate_fullscreen(pp, focusWnd);
    *ppDev = dev;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL d3d9_create_device(
    UmeshuIDirect3D9Ex* self, UINT a, UINT dt, HWND wnd, DWORD bf,
    UMESHU_D3DPRESENT_PARAMETERS* pp, UmeshuIDirect3DDevice9** ppDev)
{
    return d3d9_create_device_impl(self, a, dt, wnd, bf, pp, NULL, 0, (void**)ppDev);
}

static UINT UMESHU_STDCALL d3d9_get_mode_count_ex(UmeshuIDirect3D9Ex* self, UINT a, const UMESHU_D3DDISPLAYMODEFILTER* f) {
    if (!f) return 0;
    return d3d9_get_mode_count(self, a, f->Format);
}

static HRESULT UMESHU_STDCALL d3d9_enum_modes_ex(
    UmeshuIDirect3D9Ex* self, UINT a, const UMESHU_D3DDISPLAYMODEFILTER* f, UINT idx, UMESHU_D3DDISPLAYMODEEX* dm)
{
    if (!f || !dm) return UMESHU_D3DERR_INVALIDCALL;
    UMESHU_D3DDISPLAYMODE m;
    HRESULT hr = d3d9_enum_modes(self, a, f->Format, idx, &m);
    if (FAILED(hr)) return hr;
    dm->Size = sizeof(*dm); dm->Width = m.Width; dm->Height = m.Height;
    dm->RefreshRate = m.RefreshRate; dm->Format = m.Format;
    dm->ScanLineOrdering = UMESHU_D3DSCANLINEORDERING_PROGRESSIVE;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL d3d9_get_display_mode_ex(
    UmeshuIDirect3D9Ex* self, UINT a, UMESHU_D3DDISPLAYMODEEX* dm, UINT* rot)
{
    UMESHU_D3DDISPLAYMODE m;
    HRESULT hr = d3d9_get_display_mode(self, a, &m);
    if (FAILED(hr)) return hr;
    if (dm) {
        dm->Size = sizeof(*dm); dm->Width = m.Width; dm->Height = m.Height;
        dm->RefreshRate = m.RefreshRate; dm->Format = m.Format;
        dm->ScanLineOrdering = UMESHU_D3DSCANLINEORDERING_PROGRESSIVE;
    }
    if (rot) *rot = UMESHU_D3DDISPLAYROTATION_IDENTITY;
    return UMESHU_D3D_OK;
}

static HRESULT UMESHU_STDCALL d3d9_create_device_ex(
    UmeshuIDirect3D9Ex* self, UINT a, UINT dt, HWND wnd, DWORD bf,
    UMESHU_D3DPRESENT_PARAMETERS* pp, UMESHU_D3DDISPLAYMODEEX* dm, UmeshuIDirect3DDevice9Ex** ppDev)
{
    return d3d9_create_device_impl(self, a, dt, wnd, bf, pp, dm, 1, (void**)ppDev);
}

static HRESULT UMESHU_STDCALL d3d9_get_adapter_luid(UmeshuIDirect3D9Ex* self, UINT a, LUID* pLuid) {
    (void)self;
    if (!pLuid) return UMESHU_D3DERR_INVALIDCALL;
    pLuid->LowPart = a + 1u;
    pLuid->HighPart = 0;
    return UMESHU_D3D_OK;
}

static const UmeshuIDirect3D9ExVtbl g_d3d9_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3D9Ex*, UmeshuRefIID, void**))d3d9_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3D9Ex*))d3d9_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3D9Ex*))d3d9_common_release,
    d3d9_reg_sw_dev,
    d3d9_get_adapter_count,
    d3d9_get_adapter_id,
    d3d9_get_mode_count,
    d3d9_enum_modes,
    d3d9_get_display_mode,
    d3d9_check_dev_type,
    d3d9_check_dev_fmt,
    d3d9_check_ms,
    d3d9_check_ds_match,
    d3d9_check_fmt_conv,
    d3d9_get_device_caps,
    d3d9_get_adapter_monitor,
    d3d9_create_device,
    d3d9_get_mode_count_ex,
    d3d9_enum_modes_ex,
    d3d9_get_display_mode_ex,
    d3d9_create_device_ex,
    d3d9_get_adapter_luid,
};

/* ---------- DLL Entry Points ---------- */

UMESHU_DLL_EXPORT UmeshuIDirect3D9* UMESHU_STDCALL Direct3DCreate9(UINT SDKVersion) {
    umeshu_d3d9_create_params_t p;
    memset(&p, 0, sizeof(p));
    p.sdk_version = SDKVersion;
    p.is_ex = 0;
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_CREATE, &p, (uint32_t)sizeof(p))) || !p.out_d3d9) {
        return NULL;
    }
    ProxyD3d9Object* obj = alloc_d3d9_obj(&g_d3d9_vtbl, UMESHU_DXMT_KIND_D3D9_INTERFACE, p.out_d3d9, NULL, 0);
    if (!obj) {
        release_raw_handle(p.out_d3d9);
        return NULL;
    }
    return (UmeshuIDirect3D9*)obj;
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL Direct3DCreate9Ex(UINT SDKVersion, UmeshuIDirect3D9Ex** ppD3D) {
    if (!ppD3D) return UMESHU_D3DERR_INVALIDCALL;
    *ppD3D = NULL;
    umeshu_d3d9_create_params_t p;
    memset(&p, 0, sizeof(p));
    p.sdk_version = SDKVersion;
    p.is_ex = 1;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D9_CREATE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_d3d9) return FAILED(hr) ? hr : UMESHU_D3DERR_NOTAVAILABLE;
    ProxyD3d9Object* obj = alloc_d3d9_obj(&g_d3d9_vtbl, UMESHU_DXMT_KIND_D3D9_INTERFACE, p.out_d3d9, NULL, 1);
    if (!obj) {
        release_raw_handle(p.out_d3d9);
        return E_OUTOFMEMORY;
    }
    *ppD3D = (UmeshuIDirect3D9Ex*)obj;
    return UMESHU_D3D_OK;
}

static volatile int32_t g_d3dperf_depth = 0;
static DWORD g_d3dperf_options = 0;

UMESHU_DLL_EXPORT int UMESHU_STDCALL D3DPERF_BeginEvent(UMESHU_D3DCOLOR col, LPCWSTR wszName) {
    (void)col; (void)wszName;
    return (int)umeshu_proxy_inc_ref(&g_d3dperf_depth) - 1;
}

UMESHU_DLL_EXPORT int UMESHU_STDCALL D3DPERF_EndEvent(void) {
    int32_t v = umeshu_proxy_dec_ref(&g_d3dperf_depth);
    return v < 0 ? 0 : (int)v;
}

UMESHU_DLL_EXPORT void UMESHU_STDCALL D3DPERF_SetMarker(UMESHU_D3DCOLOR col, LPCWSTR wszName) {
    (void)col; (void)wszName;
}

UMESHU_DLL_EXPORT void UMESHU_STDCALL D3DPERF_SetRegion(UMESHU_D3DCOLOR col, LPCWSTR wszName) {
    (void)col; (void)wszName;
}

UMESHU_DLL_EXPORT BOOL UMESHU_STDCALL D3DPERF_QueryRepeatFrame(void) {
    return FALSE;
}

UMESHU_DLL_EXPORT void UMESHU_STDCALL D3DPERF_SetOptions(DWORD dwOptions) {
    g_d3dperf_options = dwOptions;
}

UMESHU_DLL_EXPORT DWORD UMESHU_STDCALL D3DPERF_GetStatus(void) {
    (void)g_d3dperf_options;
    return 0u;
}

UMESHU_DLL_EXPORT BOOL UMESHU_STDCALL DebugSetMute(void) {
    return TRUE;
}

UMESHU_DLL_EXPORT void UMESHU_STDCALL DebugSetLevel(DWORD level) {
    (void)level;
}

#if defined(_WIN32) && !defined(UMESHU_DXMT_HOST_TEST)
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
#endif
