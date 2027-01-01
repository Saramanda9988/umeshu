#include "umeshu_dxvk_d3d8_abi.h"
#include "umeshu_dxvk_d3d8_defs.h"
#include "d3d_device_cache.h"
#include "../../umeshu-guest/include/umeshu_guest_d3d8_tokens.h"

#include <stdlib.h>
#include <string.h>

typedef struct ProxyD3d8Object {
    UmeshuProxyBase base;
    struct ProxyD3d8Object* parent_texture;
    union {
        D3DDeviceCache* cache;
        D3DChainKey chain;
        D3DBackBuffer back_buffer;
    };
    uint32_t cached_width;
    uint32_t cached_height;
    uint32_t cached_size;
    uint32_t cached_priority;
    uint32_t cached_lod;
    uint32_t cached_rtype;
} ProxyD3d8Object;

static const UmeshuIDirect3D8Vtbl             g_d3d8_vtbl;
static const UmeshuIDirect3DDevice8Vtbl       g_d3d8_device_vtbl;
static const UmeshuIDirect3DSwapChain8Vtbl    g_d3d8_swapchain_vtbl;
static const UmeshuIDirect3DSurface8Vtbl      g_d3d8_surface_vtbl;
static const UmeshuIDirect3DTexture8Vtbl      g_d3d8_texture_vtbl;
static const UmeshuIDirect3DVertexBuffer8Vtbl g_d3d8_vb_vtbl;
static const UmeshuIDirect3DIndexBuffer8Vtbl  g_d3d8_ib_vtbl;

static ProxyD3d8Object* alloc_d3d8_obj(
    const void* vtbl, uint32_t kind, umeshu_dxvk_handle_t handle, void* owner_dev, uint32_t rtype)
{
    ProxyD3d8Object* obj = (ProxyD3d8Object*)calloc(1, sizeof(ProxyD3d8Object));
    if (!obj) return NULL;
    if (kind == UMESHU_DXVK_KIND_D3D8_DEVICE) {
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
    if (kind == UMESHU_DXVK_KIND_D3D8_SURFACE || kind == UMESHU_DXVK_KIND_D3D8_TEXTURE)
        umeshu_proxy_inc_ref(&((ProxyD3d8Object*)owner_dev)->base.refcount);
    obj->cached_rtype = rtype;
    return obj;
}

static void release_d3d8_handle(umeshu_dxvk_handle_t h) {
    if (!h) return;
    umeshu_dxvk_ref_params_t p;
    memset(&p, 0, sizeof(p));
    p.handle = h;
    umeshu_proxy_call(UMESHU_DXVK_OP_RELEASE, &p, (uint32_t)sizeof(p));
}

static void pack_present_params(
    HWND focus_hwnd,
    const UMESHU_D3DPRESENT_PARAMETERS8* in,
    umeshu_d3d8_present_params_t* out)
{
    memset(out, 0, sizeof(*out));
    if (!in) return;
    out->back_buffer_width = in->BackBufferWidth;
    out->back_buffer_height = in->BackBufferHeight;
    out->back_buffer_format = in->BackBufferFormat;
    out->back_buffer_count = in->BackBufferCount;
    out->multi_sample_type = in->MultiSampleType;
    out->swap_effect = in->SwapEffect;
    out->h_device_window = (uint64_t)(uintptr_t)in->hDeviceWindow;
    out->windowed = in->Windowed ? 1u : 0u;
    out->enable_auto_depth_stencil = in->EnableAutoDepthStencil ? 1u : 0u;
    out->auto_depth_stencil_format = in->AutoDepthStencilFormat;
    out->flags = in->Flags;
    out->fullscreen_refresh_rate_hz = in->FullScreen_RefreshRateInHz;
    out->fullscreen_presentation_interval = in->FullScreen_PresentationInterval;
    HWND target_hwnd = in->hDeviceWindow ? in->hDeviceWindow : focus_hwnd;
    umeshu_query_hwnd_size(target_hwnd, &out->client_width, &out->client_height);
}

static void unpack_present_params(
    const umeshu_d3d8_present_params_t* in,
    UMESHU_D3DPRESENT_PARAMETERS8* out)
{
    if (!in || !out) return;
    out->BackBufferWidth = in->back_buffer_width;
    out->BackBufferHeight = in->back_buffer_height;
    out->BackBufferFormat = in->back_buffer_format;
    out->BackBufferCount = in->back_buffer_count;
    out->MultiSampleType = in->multi_sample_type;
    out->SwapEffect = in->swap_effect;
    out->hDeviceWindow = (HWND)(uintptr_t)in->h_device_window;
    out->Windowed = in->windowed ? TRUE : FALSE;
    out->EnableAutoDepthStencil = in->enable_auto_depth_stencil ? TRUE : FALSE;
    out->AutoDepthStencilFormat = in->auto_depth_stencil_format;
    out->Flags = in->flags;
    out->FullScreen_RefreshRateInHz = in->fullscreen_refresh_rate_hz;
    out->FullScreen_PresentationInterval = in->fullscreen_presentation_interval;
}

static void unpack_surface_desc(const umeshu_d3d8_surface_desc_t* in, UMESHU_D3DSURFACE_DESC8* out) {
    out->Format = in->format;
    out->Type = in->type;
    out->Usage = in->usage;
    out->Pool = in->pool;
    out->Size = in->size;
    out->MultiSampleType = in->multi_sample_type;
    out->Width = in->width;
    out->Height = in->height;
}

static void unpack_caps(const umeshu_d3d8_caps_t* in, UMESHU_D3DCAPS8* out) {
    memcpy(out, in, sizeof(*out));
}

/* ---------- Common IUnknown & Resource8 helpers ---------- */

static ULONG UMESHU_STDCALL d3d8_common_addref(void* self) {
    return (ULONG)umeshu_proxy_inc_ref(&((ProxyD3d8Object*)self)->base.refcount);
}

static ULONG UMESHU_STDCALL d3d8_common_release(void* self) {
    ProxyD3d8Object* obj = self;
    if (!obj) return 0;
    if (obj->base.kind == UMESHU_DXVK_KIND_D3D8_DEVICE) {
        D3DDeviceCache* cache = obj->cache;
        ULONG refs = umeshu_proxy_release_base(&obj->base);
        if (!refs) {
            /* Every live backbuffer holds its device, never the reverse. */
            cache_destroy(cache);
            free(cache);
        }
        return refs;
    }
    if (obj->base.kind == UMESHU_DXVK_KIND_D3D8_TEXTURE ||
        (obj->base.kind == UMESHU_DXVK_KIND_D3D8_SURFACE && !obj->back_buffer.proxy)) {
        void* device = obj->base.owner_device;
        void* texture = obj->parent_texture;
        ULONG refs = umeshu_proxy_release_base(&obj->base);
        if (!refs) {
            if (texture) d3d8_common_release(texture);
            d3d8_common_release(device);
        }
        return refs;
    }
    int buffer = obj->base.kind == UMESHU_DXVK_KIND_D3D8_SURFACE && obj->back_buffer.proxy;
    if (buffer || obj->base.kind == UMESHU_DXVK_KIND_D3D8_SWAPCHAIN) {
        ProxyD3d8Object* device = obj->base.owner_device;
        D3DDeviceCache* cache = device->cache;
        cache_lock(cache);
        ULONG refs = (ULONG)umeshu_proxy_dec_ref(&obj->base.refcount);
        if (!refs) {
            if (buffer) detach_buffers_locked(cache, &obj->back_buffer, 0);
            else if (obj->chain.additional) detach_buffers_locked(cache, NULL, obj->chain.additional);
        }
        cache_unlock(cache);
        if (!refs) {
            if (buffer) umeshu_bounce_release_for_resource(obj->base.handle);
            release_d3d8_handle(obj->base.handle);
            free(obj);
            d3d8_common_release(device);
        }
        return refs;
    }
    return umeshu_proxy_release_base(&obj->base);
}

static HRESULT UMESHU_STDCALL d3d8_common_qi(void* self, UmeshuRefIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    ProxyD3d8Object* o = (ProxyD3d8Object*)self;
    int match = umeshu_guid_eq(riid, &UMESHU_IID_IUnknown);
    switch (o->base.kind) {
        case UMESHU_DXVK_KIND_D3D8_INTERFACE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3D8);
            break;
        case UMESHU_DXVK_KIND_D3D8_DEVICE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DDevice8);
            break;
        case UMESHU_DXVK_KIND_D3D8_SWAPCHAIN:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DSwapChain8);
            break;
        case UMESHU_DXVK_KIND_D3D8_SURFACE:
            /* IDirect3DSurface8 inherits IUnknown directly in D3D8 (NOT IDirect3DResource8). */
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DSurface8);
            break;
        case UMESHU_DXVK_KIND_D3D8_TEXTURE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DResource8)
                          || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DBaseTexture8)
                          || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DTexture8);
            break;
        case UMESHU_DXVK_KIND_D3D8_VERTEX_BUFFER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DResource8)
                          || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DVertexBuffer8);
            break;
        case UMESHU_DXVK_KIND_D3D8_INDEX_BUFFER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DResource8)
                          || umeshu_guid_eq(riid, &UMESHU_IID_IDirect3DIndexBuffer8);
            break;
        default:
            break;
    }
    if (!match) return E_NOINTERFACE;
    *ppv = self;
    d3d8_common_addref(self);
    return S_OK;
}

static HRESULT UMESHU_STDCALL d3d8_child_get_device(void* self, UmeshuIDirect3DDevice8** ppDev) {
    if (!ppDev) return UMESHU_D3DERR_INVALIDCALL;
    UmeshuIDirect3DDevice8* dev = (UmeshuIDirect3DDevice8*)((ProxyD3d8Object*)self)->base.owner_device;
    *ppDev = dev;
    if (dev) dev->lpVtbl->AddRef(dev);
    return dev ? S_OK : UMESHU_D3DERR_INVALIDCALL;
}

static HRESULT UMESHU_STDCALL d3d8_priv_set(void* s, UmeshuRefIID g, const void* d, DWORD sz, DWORD f) {
    (void)s; (void)g; (void)d; (void)sz; (void)f; return S_OK;
}
static HRESULT UMESHU_STDCALL d3d8_priv_get(void* s, UmeshuRefIID g, void* d, DWORD* sz) {
    (void)s; (void)g; (void)d; (void)sz; return UMESHU_D3DERR_NOTFOUND;
}
static HRESULT UMESHU_STDCALL d3d8_priv_free(void* s, UmeshuRefIID g) {
    (void)s; (void)g; return S_OK;
}
static DWORD UMESHU_STDCALL d3d8_res_set_priority(void* s, DWORD p) {
    ProxyD3d8Object* o = (ProxyD3d8Object*)s;
    DWORD old = o->cached_priority;
    o->cached_priority = p;
    return old;
}
static DWORD UMESHU_STDCALL d3d8_res_get_priority(void* s) {
    return ((ProxyD3d8Object*)s)->cached_priority;
}
static void UMESHU_STDCALL d3d8_res_preload(void* s) { (void)s; }
static UINT UMESHU_STDCALL d3d8_res_get_type(void* s) {
    return ((ProxyD3d8Object*)s)->cached_rtype;
}

/* ---------- IDirect3DSurface8 ---------- */

static HRESULT UMESHU_STDCALL surf8_get_container(UmeshuIDirect3DSurface8* s, UmeshuRefIID riid, void** pp) {
    if (!pp || !riid) return UMESHU_D3DERR_INVALIDCALL;
    ProxyD3d8Object* surface = (ProxyD3d8Object*)s;
    void* parent = surface->parent_texture ? surface->parent_texture : surface->base.owner_device;
    return d3d8_common_qi(parent, riid, pp);
}

static HRESULT UMESHU_STDCALL surf8_get_desc(UmeshuIDirect3DSurface8* self, UMESHU_D3DSURFACE_DESC8* pDesc) {
    if (!pDesc) return UMESHU_D3DERR_INVALIDCALL;
    ProxyD3d8Object* o = (ProxyD3d8Object*)self;
    umeshu_d3d8_surface_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = o->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_SURF_GET_DESC, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        unpack_surface_desc(&p.desc, pDesc);
        o->cached_width = p.desc.width;
        o->cached_height = p.desc.height;
    }
    return hr;
}

static HRESULT lock_rect_common(
    ProxyD3d8Object* o,
    uint32_t opcode,
    UINT level,
    UMESHU_D3DLOCKED_RECT8* pLockedRect,
    const RECT* pRect,
    DWORD flags)
{
    if (!pLockedRect) return UMESHU_D3DERR_INVALIDCALL;
    memset(pLockedRect, 0, sizeof(*pLockedRect));

    size_t hint_bytes = 0;
    if (level < 32u && o->cached_width > 0 && o->cached_height > 0) {
        uint32_t w = o->cached_width >> level;
        uint32_t h = o->cached_height >> level;
        if (w == 0) w = 1;
        if (h == 0) h = 1;
        if (w <= SIZE_MAX / 4u / h) hint_bytes = (size_t)w * h * 4u;
    }

    size_t bounce_cap = 0;
    void* bounce_mem = NULL;
    if (hint_bytes > 0) {
        bounce_mem = umeshu_bounce_acquire(o->base.handle, level, hint_bytes, &bounce_cap);
    }

    umeshu_d3d8_lock_rect_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = o->base.handle;
    p.level = level;
    p.flags = flags;
    p.force_bounce = (uint32_t)umeshu_bounce_force_enabled();
    if (pRect) {
        p.has_rect = 1u;
        p.rect.left = pRect->left;
        p.rect.top = pRect->top;
        p.rect.right = pRect->right;
        p.rect.bottom = pRect->bottom;
    }
    p.bounce_ptr = (uint64_t)(uintptr_t)bounce_mem;
    p.bounce_capacity = (uint64_t)bounce_cap;

    HRESULT hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
    if (hr == E_OUTOFMEMORY && p.required_bytes > bounce_cap) {
        if (bounce_mem) {
            umeshu_bounce_unlock(o->base.handle, level);
            bounce_mem = NULL;
            bounce_cap = 0;
        }
        bounce_mem = umeshu_bounce_acquire(o->base.handle, level, (size_t)p.required_bytes, &bounce_cap);
        if (!bounce_mem) return E_OUTOFMEMORY;
        p.bounce_ptr = (uint64_t)(uintptr_t)bounce_mem;
        p.bounce_capacity = (uint64_t)bounce_cap;
        hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
    }
    if (FAILED(hr)) {
        if (bounce_mem) umeshu_bounce_unlock(o->base.handle, level);
        return hr;
    }
    if (!p.used_bounce && bounce_mem) {
        umeshu_bounce_unlock(o->base.handle, level);
    }

    pLockedRect->Pitch = p.pitch;
    pLockedRect->pBits = p.used_bounce ? bounce_mem : (void*)(uintptr_t)p.direct_ptr;
    return S_OK;
}

static HRESULT UMESHU_STDCALL surf8_lock_rect(
    UmeshuIDirect3DSurface8* self, UMESHU_D3DLOCKED_RECT8* pLockedRect, const RECT* pRect, DWORD flags)
{
    return lock_rect_common((ProxyD3d8Object*)self, UMESHU_DXVK_OP_D3D8_SURF_LOCK_RECT, 0, pLockedRect, pRect, flags);
}

static HRESULT UMESHU_STDCALL surf8_unlock_rect(UmeshuIDirect3DSurface8* self) {
    umeshu_d3d8_unlock_rect_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)self)->base.handle;
    p.level = 0;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_SURF_UNLOCK_RECT, &p, (uint32_t)sizeof(p));
    umeshu_bounce_unlock(p.object, 0);
    return hr;
}

static const UmeshuIDirect3DSurface8Vtbl g_d3d8_surface_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSurface8*, UmeshuRefIID, void**))d3d8_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DSurface8*))d3d8_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DSurface8*))d3d8_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSurface8*, UmeshuIDirect3DDevice8**))d3d8_child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSurface8*, UmeshuRefIID, const void*, DWORD, DWORD))d3d8_priv_set,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSurface8*, UmeshuRefIID, void*, DWORD*))d3d8_priv_get,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSurface8*, UmeshuRefIID))d3d8_priv_free,
    surf8_get_container,
    surf8_get_desc,
    surf8_lock_rect,
    surf8_unlock_rect,
};

/* ---------- IDirect3DTexture8 ---------- */

static DWORD UMESHU_STDCALL tex8_set_lod(UmeshuIDirect3DTexture8* self, DWORD lod) {
    ProxyD3d8Object* o = (ProxyD3d8Object*)self;
    DWORD old = o->cached_lod;
    o->cached_lod = lod;
    return old;
}
static DWORD UMESHU_STDCALL tex8_get_lod(UmeshuIDirect3DTexture8* self) {
    return ((ProxyD3d8Object*)self)->cached_lod;
}
static DWORD UMESHU_STDCALL tex8_get_level_count(UmeshuIDirect3DTexture8* self) {
    umeshu_d3d8_u32_query_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)self)->base.handle;
    if (FAILED(umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_TEX_GET_LEVEL_COUNT, &p, (uint32_t)sizeof(p)))) return 0;
    return p.out_value;
}
static HRESULT UMESHU_STDCALL tex8_get_level_desc(UmeshuIDirect3DTexture8* self, UINT level, UMESHU_D3DSURFACE_DESC8* pDesc) {
    if (!pDesc) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_surface_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)self)->base.handle;
    p.level = level;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_TEX_GET_LEVEL_DESC, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) unpack_surface_desc(&p.desc, pDesc);
    return hr;
}
static HRESULT UMESHU_STDCALL tex8_get_surface_level(UmeshuIDirect3DTexture8* self, UINT level, UmeshuIDirect3DSurface8** ppSurf) {
    if (!ppSurf) return UMESHU_D3DERR_INVALIDCALL;
    *ppSurf = NULL;
    ProxyD3d8Object* o = (ProxyD3d8Object*)self;
    umeshu_d3d8_dev_get_object_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = o->base.handle;
    p.index = level;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_TEX_GET_SURFACE_LEVEL, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_object) return hr;
    ProxyD3d8Object* surf = alloc_d3d8_obj(&g_d3d8_surface_vtbl, UMESHU_DXVK_KIND_D3D8_SURFACE, p.out_object, o->base.owner_device, UMESHU_D3D8_RTYPE_SURFACE);
    if (!surf) { release_d3d8_handle(p.out_object); return E_OUTOFMEMORY; }
    d3d8_common_addref(self);
    surf->parent_texture = (ProxyD3d8Object*)self;
    *ppSurf = (UmeshuIDirect3DSurface8*)surf;
    return S_OK;
}
static HRESULT UMESHU_STDCALL tex8_lock_rect(
    UmeshuIDirect3DTexture8* self, UINT level, UMESHU_D3DLOCKED_RECT8* pLockedRect, const RECT* pRect, DWORD flags)
{
    return lock_rect_common((ProxyD3d8Object*)self, UMESHU_DXVK_OP_D3D8_TEX_LOCK_RECT, level, pLockedRect, pRect, flags);
}
static HRESULT UMESHU_STDCALL tex8_unlock_rect(UmeshuIDirect3DTexture8* self, UINT level) {
    umeshu_d3d8_unlock_rect_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)self)->base.handle;
    p.level = level;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_TEX_UNLOCK_RECT, &p, (uint32_t)sizeof(p));
    umeshu_bounce_unlock(p.object, level);
    return hr;
}
static HRESULT UMESHU_STDCALL tex8_add_dirty_rect(UmeshuIDirect3DTexture8* self, const RECT* pDirtyRect) {
    umeshu_d3d8_tex_add_dirty_rect_params_t p;
    memset(&p, 0, sizeof(p));
    p.texture = ((ProxyD3d8Object*)self)->base.handle;
    if (pDirtyRect) {
        p.has_rect = 1u;
        p.rect.left = (int32_t)pDirtyRect->left;
        p.rect.top = (int32_t)pDirtyRect->top;
        p.rect.right = (int32_t)pDirtyRect->right;
        p.rect.bottom = (int32_t)pDirtyRect->bottom;
    }
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_TEX_ADD_DIRTY_RECT, &p, (uint32_t)sizeof(p));
}

static const UmeshuIDirect3DTexture8Vtbl g_d3d8_texture_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*, UmeshuRefIID, void**))d3d8_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*))d3d8_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*))d3d8_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*, UmeshuIDirect3DDevice8**))d3d8_child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*, UmeshuRefIID, const void*, DWORD, DWORD))d3d8_priv_set,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*, UmeshuRefIID, void*, DWORD*))d3d8_priv_get,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*, UmeshuRefIID))d3d8_priv_free,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*, DWORD))d3d8_res_set_priority,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*))d3d8_res_get_priority,
    (void    (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*))d3d8_res_preload,
    (UINT    (UMESHU_STDCALL *)(UmeshuIDirect3DTexture8*))d3d8_res_get_type,
    tex8_set_lod,
    tex8_get_lod,
    tex8_get_level_count,
    tex8_get_level_desc,
    tex8_get_surface_level,
    tex8_lock_rect,
    tex8_unlock_rect,
    tex8_add_dirty_rect,
};

/* ---------- IDirect3DVertexBuffer8 & IDirect3DIndexBuffer8 ---------- */

static HRESULT UMESHU_STDCALL buf8_lock(void* self, UINT offset, UINT size, BYTE** ppbData, DWORD flags) {
    if (!ppbData) return UMESHU_D3DERR_INVALIDCALL;
    *ppbData = NULL;
    ProxyD3d8Object* o = (ProxyD3d8Object*)self;

    size_t hint_bytes = size ? (size_t)size : (size_t)o->cached_size;
    size_t bounce_cap = 0;
    void* bounce_mem = NULL;
    if (hint_bytes > 0) {
        bounce_mem = umeshu_bounce_acquire(o->base.handle, 0, hint_bytes, &bounce_cap);
    }

    umeshu_d3d8_buf_lock_params_t p;
    memset(&p, 0, sizeof(p));
    p.buffer = o->base.handle;
    p.offset_to_lock = offset;
    p.size_to_lock = size;
    p.flags = flags;
    p.force_bounce = (uint32_t)umeshu_bounce_force_enabled();
    p.bounce_ptr = (uint64_t)(uintptr_t)bounce_mem;
    p.bounce_capacity = (uint64_t)bounce_cap;

    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_BUF_LOCK, &p, (uint32_t)sizeof(p));
    if (hr == E_OUTOFMEMORY && p.required_bytes > bounce_cap) {
        if (bounce_mem) {
            umeshu_bounce_unlock(o->base.handle, 0);
            bounce_mem = NULL;
            bounce_cap = 0;
        }
        bounce_mem = umeshu_bounce_acquire(o->base.handle, 0, (size_t)p.required_bytes, &bounce_cap);
        if (!bounce_mem) return E_OUTOFMEMORY;
        p.bounce_ptr = (uint64_t)(uintptr_t)bounce_mem;
        p.bounce_capacity = (uint64_t)bounce_cap;
        hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_BUF_LOCK, &p, (uint32_t)sizeof(p));
    }
    if (FAILED(hr)) {
        if (bounce_mem) umeshu_bounce_unlock(o->base.handle, 0);
        return hr;
    }
    if (!p.used_bounce && bounce_mem) {
        umeshu_bounce_unlock(o->base.handle, 0);
    }

    *ppbData = (BYTE*)(p.used_bounce ? bounce_mem : (void*)(uintptr_t)p.direct_ptr);
    return S_OK;
}

static HRESULT UMESHU_STDCALL buf8_unlock(void* self) {
    umeshu_d3d8_buf_unlock_params_t p;
    memset(&p, 0, sizeof(p));
    p.buffer = ((ProxyD3d8Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_BUF_UNLOCK, &p, (uint32_t)sizeof(p));
    umeshu_bounce_unlock(p.buffer, 0);
    return hr;
}

static HRESULT UMESHU_STDCALL vb8_get_desc(UmeshuIDirect3DVertexBuffer8* self, UMESHU_D3DVERTEXBUFFER_DESC8* pDesc) {
    if (!pDesc) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_buffer_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.buffer = ((ProxyD3d8Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_BUF_GET_DESC, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pDesc->Format = p.desc.format;
        pDesc->Type = p.desc.type;
        pDesc->Usage = p.desc.usage;
        pDesc->Pool = p.desc.pool;
        pDesc->Size = p.desc.size;
        pDesc->FVF = p.desc.fvf;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL ib8_get_desc(UmeshuIDirect3DIndexBuffer8* self, UMESHU_D3DINDEXBUFFER_DESC8* pDesc) {
    if (!pDesc) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_buffer_desc_params_t p;
    memset(&p, 0, sizeof(p));
    p.buffer = ((ProxyD3d8Object*)self)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_BUF_GET_DESC, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pDesc->Format = p.desc.format;
        pDesc->Type = p.desc.type;
        pDesc->Usage = p.desc.usage;
        pDesc->Pool = p.desc.pool;
        pDesc->Size = p.desc.size;
    }
    return hr;
}

static const UmeshuIDirect3DVertexBuffer8Vtbl g_d3d8_vb_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*, UmeshuRefIID, void**))d3d8_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*))d3d8_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*))d3d8_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*, UmeshuIDirect3DDevice8**))d3d8_child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*, UmeshuRefIID, const void*, DWORD, DWORD))d3d8_priv_set,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*, UmeshuRefIID, void*, DWORD*))d3d8_priv_get,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*, UmeshuRefIID))d3d8_priv_free,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*, DWORD))d3d8_res_set_priority,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*))d3d8_res_get_priority,
    (void    (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*))d3d8_res_preload,
    (UINT    (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*))d3d8_res_get_type,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*, UINT, UINT, BYTE**, DWORD))buf8_lock,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DVertexBuffer8*))buf8_unlock,
    vb8_get_desc,
};

static const UmeshuIDirect3DIndexBuffer8Vtbl g_d3d8_ib_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*, UmeshuRefIID, void**))d3d8_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*))d3d8_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*))d3d8_common_release,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*, UmeshuIDirect3DDevice8**))d3d8_child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*, UmeshuRefIID, const void*, DWORD, DWORD))d3d8_priv_set,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*, UmeshuRefIID, void*, DWORD*))d3d8_priv_get,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*, UmeshuRefIID))d3d8_priv_free,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*, DWORD))d3d8_res_set_priority,
    (DWORD   (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*))d3d8_res_get_priority,
    (void    (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*))d3d8_res_preload,
    (UINT    (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*))d3d8_res_get_type,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*, UINT, UINT, BYTE**, DWORD))buf8_lock,
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DIndexBuffer8*))buf8_unlock,
    ib8_get_desc,
};

/* ---------- IDirect3DSwapChain8 ---------- */

static HRESULT UMESHU_STDCALL sc8_present(
    UmeshuIDirect3DSwapChain8* self, const RECT* src, const RECT* dst, HWND hwnd, const RGNDATA* dirty)
{
    umeshu_d3d8_present_call_params_t p = {0};
    umeshu_pack_dirty_region(&p.dirty, dirty);
    p.target = ((ProxyD3d8Object*)self)->base.handle;
    if (src) { p.has_src_rect = 1u; p.src_rect.left = src->left; p.src_rect.top = src->top; p.src_rect.right = src->right; p.src_rect.bottom = src->bottom; }
    if (dst) { p.has_dst_rect = 1u; p.dst_rect.left = dst->left; p.dst_rect.top = dst->top; p.dst_rect.right = dst->right; p.dst_rect.bottom = dst->bottom; }
    p.h_dest_window_override = (uint64_t)(uintptr_t)hwnd;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_SC_PRESENT, &p, (uint32_t)sizeof(p));
}

static HRESULT get_back_buffer(ProxyD3d8Object* source, D3DChainKey chain, UINT idx, UINT type,
                               UmeshuIDirect3DSurface8** out) {
    if (!out) return UMESHU_D3DERR_INVALIDCALL;
    int swapchain = source->base.kind == UMESHU_DXVK_KIND_D3D8_SWAPCHAIN;
    ProxyD3d8Object* device = swapchain ? source->base.owner_device : source;
    uint64_t epoch;
    *out = (UmeshuIDirect3DSurface8*)lookup_buffer(device->cache, chain, idx, type, &epoch);
    if (*out) return S_OK;

    umeshu_d3d8_dev_get_object_params_t p = {0};
    p.object = source->base.handle;
    p.index = idx;
    p.type = type;
    uint32_t opcode = swapchain ? UMESHU_DXVK_OP_D3D8_SC_GET_BACK_BUFFER
                                : UMESHU_DXVK_OP_D3D8_DEV_GET_BACK_BUFFER;
    HRESULT hr = umeshu_proxy_call(opcode, &p, sizeof(p));
    if (FAILED(hr) || !p.out_object) return hr;
    ProxyD3d8Object* surf = alloc_d3d8_obj(&g_d3d8_surface_vtbl, UMESHU_DXVK_KIND_D3D8_SURFACE,
                                         p.out_object, device, UMESHU_D3D8_RTYPE_SURFACE);
    if (!surf) { release_d3d8_handle(p.out_object); return E_OUTOFMEMORY; }
    UmeshuProxyBase* hit = publish_buffer(device->cache, &surf->back_buffer, &surf->base,
                                          chain, idx, type, epoch);
    if (hit) d3d8_common_release(surf);
    *out = (UmeshuIDirect3DSurface8*)(hit ? hit : &surf->base);
    return S_OK;
}

static HRESULT UMESHU_STDCALL sc8_get_back_buffer(
    UmeshuIDirect3DSwapChain8* self, UINT idx, UINT type, UmeshuIDirect3DSurface8** out)
{
    ProxyD3d8Object* sc = (ProxyD3d8Object*)self;
    return get_back_buffer(sc, sc->chain, idx, type, out);
}

static const UmeshuIDirect3DSwapChain8Vtbl g_d3d8_swapchain_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DSwapChain8*, UmeshuRefIID, void**))d3d8_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DSwapChain8*))d3d8_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DSwapChain8*))d3d8_common_release,
    sc8_present,
    sc8_get_back_buffer,
};

/* ---------- IDirect3DDevice8 ---------- */

static HRESULT UMESHU_STDCALL dev8_test_coop(UmeshuIDirect3DDevice8* s) {
    umeshu_d3d8_dev_simple_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_TEST_COOP_LEVEL, &p, (uint32_t)sizeof(p));
}

static UINT UMESHU_STDCALL dev8_get_avail_tex_mem(UmeshuIDirect3DDevice8* s) {
    umeshu_d3d8_u32_query_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    if (FAILED(umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_AVAIL_TEX_MEM, &p, (uint32_t)sizeof(p)))) return 0;
    return p.out_value;
}

static HRESULT UMESHU_STDCALL dev8_discard_bytes(UmeshuIDirect3DDevice8* s, DWORD bytes) {
    (void)s; (void)bytes; return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_get_direct3d(UmeshuIDirect3DDevice8* s, UmeshuIDirect3D8** ppD3D8) {
    if (!ppD3D8) return UMESHU_D3DERR_INVALIDCALL;
    *ppD3D8 = NULL;
    umeshu_d3d8_dev_get_object_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_DIRECT3D, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_object) return hr;
    ProxyD3d8Object* d3d = alloc_d3d8_obj(&g_d3d8_vtbl, UMESHU_DXVK_KIND_D3D8_INTERFACE, p.out_object, NULL, 0);
    if (!d3d) { release_d3d8_handle(p.out_object); return E_OUTOFMEMORY; }
    *ppD3D8 = (UmeshuIDirect3D8*)d3d;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_get_caps(UmeshuIDirect3DDevice8* s, UMESHU_D3DCAPS8* pCaps) {
    if (!pCaps) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_caps_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_DEVICE_CAPS, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) unpack_caps(&p.caps, pCaps);
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_get_display_mode(UmeshuIDirect3DDevice8* s, UMESHU_D3DDISPLAYMODE8* pMode) {
    if (!pMode) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_display_mode_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_DISPLAY_MODE, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pMode->Width = p.mode.width;
        pMode->Height = p.mode.height;
        pMode->RefreshRate = p.mode.refresh_rate;
        pMode->Format = p.mode.format;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_get_creation_params(UmeshuIDirect3DDevice8* s, UMESHU_D3DDEVICE_CREATION_PARAMETERS8* pParams) {
    if (!pParams) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_creation_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_CREATION_PARAMS, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pParams->AdapterOrdinal = p.adapter_ordinal;
        pParams->DeviceType = p.device_type;
        pParams->hFocusWindow = (HWND)(uintptr_t)p.h_focus_window;
        pParams->BehaviorFlags = p.behavior_flags;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_set_cursor_props(UmeshuIDirect3DDevice8* s, UINT x, UINT y, UmeshuIDirect3DSurface8* bmp) {
    (void)s; (void)x; (void)y; (void)bmp; return S_OK;
}
static void UMESHU_STDCALL dev8_set_cursor_pos(UmeshuIDirect3DDevice8* s, UINT x, UINT y, DWORD f) {
    (void)s; (void)x; (void)y; (void)f;
}
static BOOL UMESHU_STDCALL dev8_show_cursor(UmeshuIDirect3DDevice8* s, BOOL bShow) {
    (void)s; return bShow;
}

static HRESULT UMESHU_STDCALL dev8_create_swapchain(
    UmeshuIDirect3DDevice8* s, UMESHU_D3DPRESENT_PARAMETERS8* pp, UmeshuIDirect3DSwapChain8** ppSC)
{
    if (!pp || !ppSC) return UMESHU_D3DERR_INVALIDCALL;
    *ppSC = NULL;
    umeshu_d3d8_create_swapchain_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    pack_present_params(NULL, pp, &p.present_params);
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_CREATE_SWAPCHAIN, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_swapchain) return hr;
    unpack_present_params(&p.present_params, pp);
    ProxyD3d8Object* sc = alloc_d3d8_obj(&g_d3d8_swapchain_vtbl, UMESHU_DXVK_KIND_D3D8_SWAPCHAIN, p.out_swapchain, s, 0);
    if (!sc) { release_d3d8_handle(p.out_swapchain); return E_OUTOFMEMORY; }
    sc->chain.additional = sc->base.handle;
    d3d8_common_addref(s);
    *ppSC = (UmeshuIDirect3DSwapChain8*)sc;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_reset(UmeshuIDirect3DDevice8* s, UMESHU_D3DPRESENT_PARAMETERS8* pp) {
    if (!pp) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_reset_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    pack_present_params(NULL, pp, &p.present_params);
    D3DDeviceCache* cache = ((ProxyD3d8Object*)s)->cache;
    HRESULT hr = state_call(cache, D3D_RESET, NULL, 0,
                      UMESHU_DXVK_OP_D3D8_DEV_RESET, &p, sizeof(p));
    if (SUCCEEDED(hr)) unpack_present_params(&p.present_params, pp);
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_present(
    UmeshuIDirect3DDevice8* s, const RECT* src, const RECT* dst, HWND hwnd, const RGNDATA* dirty)
{
    umeshu_d3d8_present_call_params_t p = {0};
    umeshu_pack_dirty_region(&p.dirty, dirty);
    p.target = ((ProxyD3d8Object*)s)->base.handle;
    if (src) { p.has_src_rect = 1u; p.src_rect.left = src->left; p.src_rect.top = src->top; p.src_rect.right = src->right; p.src_rect.bottom = src->bottom; }
    if (dst) { p.has_dst_rect = 1u; p.dst_rect.left = dst->left; p.dst_rect.top = dst->top; p.dst_rect.right = dst->right; p.dst_rect.bottom = dst->bottom; }
    p.h_dest_window_override = (uint64_t)(uintptr_t)hwnd;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_PRESENT, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_back_buffer(
    UmeshuIDirect3DDevice8* s, UINT idx, UINT type, UmeshuIDirect3DSurface8** ppSurf)
{
    return get_back_buffer((ProxyD3d8Object*)s, (D3DChainKey){0}, idx, type, ppSurf);
}

static HRESULT UMESHU_STDCALL dev8_get_raster_status(UmeshuIDirect3DDevice8* s, UMESHU_D3DRASTER_STATUS8* rs) {
    if (!rs) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_raster_params_t p = {0};
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_RASTER_STATUS, &p, sizeof(p));
    if (SUCCEEDED(hr)) {
        rs->InVBlank = p.in_vblank;
        rs->ScanLine = p.scan_line;
    }
    return hr;
}
static void UMESHU_STDCALL dev8_set_gamma(UmeshuIDirect3DDevice8* s, DWORD flags, const UMESHU_D3DGAMMARAMP8* r) {
    color_call((UmeshuProxyBase*)s, UMESHU_DXVK_OP_D3D8_DEV_COLOR_STATE, UMESHU_SET_GAMMA, 0, flags, r, NULL);
}
static void UMESHU_STDCALL dev8_get_gamma(UmeshuIDirect3DDevice8* s, UMESHU_D3DGAMMARAMP8* r) {
    color_call((UmeshuProxyBase*)s, UMESHU_DXVK_OP_D3D8_DEV_COLOR_STATE, UMESHU_GET_GAMMA, 0, 0, NULL, r);
}

static HRESULT UMESHU_STDCALL dev8_create_texture(
    UmeshuIDirect3DDevice8* s, UINT w, UINT h, UINT levels, DWORD usage, UINT fmt, UINT pool, UmeshuIDirect3DTexture8** ppTex)
{
    if (!ppTex) return UMESHU_D3DERR_INVALIDCALL;
    *ppTex = NULL;
    umeshu_d3d8_create_texture_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.width = w; p.height = h; p.levels = levels;
    p.usage = usage; p.format = fmt; p.pool = pool;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_CREATE_TEXTURE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_texture) return hr;
    ProxyD3d8Object* tex = alloc_d3d8_obj(&g_d3d8_texture_vtbl, UMESHU_DXVK_KIND_D3D8_TEXTURE, p.out_texture, s, UMESHU_D3D8_RTYPE_TEXTURE);
    if (!tex) { release_d3d8_handle(p.out_texture); return E_OUTOFMEMORY; }
    tex->cached_width = w;
    tex->cached_height = h;
    *ppTex = (UmeshuIDirect3DTexture8*)tex;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_create_vol_tex(
    UmeshuIDirect3DDevice8* s, UINT w, UINT h, UINT d, UINT l, DWORD u, UINT fmt, UINT pool, UmeshuIDirect3DVolumeTexture8** pp)
{
    (void)s; (void)w; (void)h; (void)d; (void)l; (void)u; (void)fmt; (void)pool;
    if (pp) *pp = NULL;
    return E_NOTIMPL;
}

static HRESULT UMESHU_STDCALL dev8_create_cube_tex(
    UmeshuIDirect3DDevice8* s, UINT e, UINT l, DWORD u, UINT fmt, UINT pool, UmeshuIDirect3DCubeTexture8** pp)
{
    (void)s; (void)e; (void)l; (void)u; (void)fmt; (void)pool;
    if (pp) *pp = NULL;
    return E_NOTIMPL;
}

static HRESULT UMESHU_STDCALL dev8_create_vb(
    UmeshuIDirect3DDevice8* s, UINT len, DWORD usage, DWORD fvf, UINT pool, UmeshuIDirect3DVertexBuffer8** ppVB)
{
    if (!ppVB) return UMESHU_D3DERR_INVALIDCALL;
    *ppVB = NULL;
    umeshu_d3d8_create_buffer_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.length = len; p.usage = usage; p.fvf_or_format = fvf; p.pool = pool;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_CREATE_VERTEX_BUFFER, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_buffer) return hr;
    ProxyD3d8Object* vb = alloc_d3d8_obj(&g_d3d8_vb_vtbl, UMESHU_DXVK_KIND_D3D8_VERTEX_BUFFER, p.out_buffer, s, UMESHU_D3D8_RTYPE_VERTEXBUFFER);
    if (!vb) { release_d3d8_handle(p.out_buffer); return E_OUTOFMEMORY; }
    vb->cached_size = len;
    *ppVB = (UmeshuIDirect3DVertexBuffer8*)vb;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_create_ib(
    UmeshuIDirect3DDevice8* s, UINT len, DWORD usage, UINT fmt, UINT pool, UmeshuIDirect3DIndexBuffer8** ppIB)
{
    if (!ppIB) return UMESHU_D3DERR_INVALIDCALL;
    *ppIB = NULL;
    umeshu_d3d8_create_buffer_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.length = len; p.usage = usage; p.fvf_or_format = fmt; p.pool = pool;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_CREATE_INDEX_BUFFER, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_buffer) return hr;
    ProxyD3d8Object* ib = alloc_d3d8_obj(&g_d3d8_ib_vtbl, UMESHU_DXVK_KIND_D3D8_INDEX_BUFFER, p.out_buffer, s, UMESHU_D3D8_RTYPE_INDEXBUFFER);
    if (!ib) { release_d3d8_handle(p.out_buffer); return E_OUTOFMEMORY; }
    ib->cached_size = len;
    *ppIB = (UmeshuIDirect3DIndexBuffer8*)ib;
    return S_OK;
}

static HRESULT create_surface_common(
    UmeshuIDirect3DDevice8* s, uint32_t opcode, UINT w, UINT h, UINT fmt, UINT ms, BOOL lockable, UmeshuIDirect3DSurface8** ppSurf)
{
    if (!ppSurf) return UMESHU_D3DERR_INVALIDCALL;
    *ppSurf = NULL;
    umeshu_d3d8_create_surface_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.width = w; p.height = h; p.format = fmt;
    p.multi_sample = ms; p.lockable = lockable ? 1u : 0u;
    HRESULT hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_surface) return hr;
    ProxyD3d8Object* surf = alloc_d3d8_obj(&g_d3d8_surface_vtbl, UMESHU_DXVK_KIND_D3D8_SURFACE, p.out_surface, s, UMESHU_D3D8_RTYPE_SURFACE);
    if (!surf) { release_d3d8_handle(p.out_surface); return E_OUTOFMEMORY; }
    surf->cached_width = w;
    surf->cached_height = h;
    *ppSurf = (UmeshuIDirect3DSurface8*)surf;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_create_rt(UmeshuIDirect3DDevice8* s, UINT w, UINT h, UINT fmt, UINT ms, BOOL lockable, UmeshuIDirect3DSurface8** pp) {
    return create_surface_common(s, UMESHU_DXVK_OP_D3D8_DEV_CREATE_RENDER_TARGET, w, h, fmt, ms, lockable, pp);
}
static HRESULT UMESHU_STDCALL dev8_create_ds(UmeshuIDirect3DDevice8* s, UINT w, UINT h, UINT fmt, UINT ms, UmeshuIDirect3DSurface8** pp) {
    return create_surface_common(s, UMESHU_DXVK_OP_D3D8_DEV_CREATE_DEPTH_STENCIL, w, h, fmt, ms, FALSE, pp);
}
static HRESULT UMESHU_STDCALL dev8_create_img_surf(UmeshuIDirect3DDevice8* s, UINT w, UINT h, UINT fmt, UmeshuIDirect3DSurface8** pp) {
    return create_surface_common(s, UMESHU_DXVK_OP_D3D8_DEV_CREATE_IMAGE_SURFACE, w, h, fmt, 0, TRUE, pp);
}

static HRESULT UMESHU_STDCALL dev8_copy_rects(
    UmeshuIDirect3DDevice8* s,
    UmeshuIDirect3DSurface8* src, const RECT* src_rects, UINT cRects,
    UmeshuIDirect3DSurface8* dst, const POINT* dst_pts)
{
    umeshu_d3d8_copy_rects_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.src_surface = umeshu_proxy_get_handle(src, UMESHU_DXVK_KIND_D3D8_SURFACE);
    p.dst_surface = umeshu_proxy_get_handle(dst, UMESHU_DXVK_KIND_D3D8_SURFACE);
    p.src_rects_ptr = (uint64_t)(uintptr_t)src_rects;
    p.dst_points_ptr = (uint64_t)(uintptr_t)dst_pts;
    p.rect_count = cRects;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_COPY_RECTS, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_update_texture(
    UmeshuIDirect3DDevice8* s, UmeshuIDirect3DBaseTexture8* src, UmeshuIDirect3DBaseTexture8* dst)
{
    umeshu_d3d8_two_obj_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.obj0 = umeshu_proxy_get_handle(src, UMESHU_DXVK_KIND_D3D8_TEXTURE);
    p.obj1 = umeshu_proxy_get_handle(dst, UMESHU_DXVK_KIND_D3D8_TEXTURE);
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_UPDATE_TEXTURE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_front_buffer(UmeshuIDirect3DDevice8* s, UmeshuIDirect3DSurface8* dst) {
    umeshu_d3d8_two_obj_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.obj0 = umeshu_proxy_get_handle(dst, UMESHU_DXVK_KIND_D3D8_SURFACE);
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_FRONT_BUFFER, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_set_rt(
    UmeshuIDirect3DDevice8* s, UmeshuIDirect3DSurface8* rt, UmeshuIDirect3DSurface8* ds)
{
    umeshu_d3d8_two_obj_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.obj0 = umeshu_proxy_get_handle(rt, UMESHU_DXVK_KIND_D3D8_SURFACE);
    p.obj1 = umeshu_proxy_get_handle(ds, UMESHU_DXVK_KIND_D3D8_SURFACE);
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_RENDER_TARGET, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_rt(UmeshuIDirect3DDevice8* s, UmeshuIDirect3DSurface8** ppRT) {
    if (!ppRT) return UMESHU_D3DERR_INVALIDCALL;
    *ppRT = NULL;
    umeshu_d3d8_dev_get_object_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_RENDER_TARGET, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_object) return hr;
    ProxyD3d8Object* surf = alloc_d3d8_obj(&g_d3d8_surface_vtbl, UMESHU_DXVK_KIND_D3D8_SURFACE, p.out_object, s, UMESHU_D3D8_RTYPE_SURFACE);
    if (!surf) { release_d3d8_handle(p.out_object); return E_OUTOFMEMORY; }
    *ppRT = (UmeshuIDirect3DSurface8*)surf;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_get_ds(UmeshuIDirect3DDevice8* s, UmeshuIDirect3DSurface8** ppDS) {
    if (!ppDS) return UMESHU_D3DERR_INVALIDCALL;
    *ppDS = NULL;
    umeshu_d3d8_dev_get_object_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_DEPTH_STENCIL, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_object) return hr;
    ProxyD3d8Object* surf = alloc_d3d8_obj(&g_d3d8_surface_vtbl, UMESHU_DXVK_KIND_D3D8_SURFACE, p.out_object, s, UMESHU_D3D8_RTYPE_SURFACE);
    if (!surf) { release_d3d8_handle(p.out_object); return E_OUTOFMEMORY; }
    *ppDS = (UmeshuIDirect3DSurface8*)surf;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_begin_scene(UmeshuIDirect3DDevice8* s) {
    umeshu_d3d8_dev_simple_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_BEGIN_SCENE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_end_scene(UmeshuIDirect3DDevice8* s) {
    umeshu_d3d8_dev_simple_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_END_SCENE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_clear(
    UmeshuIDirect3DDevice8* s, DWORD count, const UMESHU_D3DRECT8* rects, DWORD flags, UMESHU_D3DCOLOR8 color, FLOAT z, DWORD stencil)
{
    umeshu_d3d8_clear_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.count = count;
    p.flags = flags;
    p.rects_ptr = (uint64_t)(uintptr_t)rects;
    p.color = color;
    p.z = z;
    p.stencil = stencil;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_CLEAR, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_set_transform(UmeshuIDirect3DDevice8* s, UINT state, const UMESHU_D3DMATRIX8* mat) {
    if (!mat) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_transform_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.state = state;
    memcpy(p.matrix.m, mat->m, sizeof(p.matrix.m));
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_TRANSFORM, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_transform(UmeshuIDirect3DDevice8* s, UINT state, UMESHU_D3DMATRIX8* mat) {
    if (!mat) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_transform_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.state = state;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_TRANSFORM, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) memcpy(mat->m, p.matrix.m, sizeof(mat->m));
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_mul_transform(UmeshuIDirect3DDevice8* s, UINT state, const UMESHU_D3DMATRIX8* mat) {
    if (!mat) return UMESHU_D3DERR_INVALIDCALL;
    UMESHU_D3DMATRIX8 cur;
    HRESULT hr = dev8_get_transform(s, state, &cur);
    if (FAILED(hr)) return hr;
    UMESHU_D3DMATRIX8 res;
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            float sum = 0.0f;
            for (int k = 0; k < 4; k++) sum += cur.m[r][k] * mat->m[k][c];
            res.m[r][c] = sum;
        }
    }
    return dev8_set_transform(s, state, &res);
}

static HRESULT UMESHU_STDCALL dev8_set_viewport(UmeshuIDirect3DDevice8* s, const UMESHU_D3DVIEWPORT8* vp) {
    if (!vp) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_viewport_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.viewport.x = vp->X; p.viewport.y = vp->Y;
    p.viewport.width = vp->Width; p.viewport.height = vp->Height;
    p.viewport.min_z = vp->MinZ; p.viewport.max_z = vp->MaxZ;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_VIEWPORT, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_viewport(UmeshuIDirect3DDevice8* s, UMESHU_D3DVIEWPORT8* vp) {
    if (!vp) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_viewport_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_VIEWPORT, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        vp->X = p.viewport.x; vp->Y = p.viewport.y;
        vp->Width = p.viewport.width; vp->Height = p.viewport.height;
        vp->MinZ = p.viewport.min_z; vp->MaxZ = p.viewport.max_z;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_set_material(UmeshuIDirect3DDevice8* s, const UMESHU_D3DMATERIAL8* mat) {
    if (!mat) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_material_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    memcpy(&p.material, mat, sizeof(p.material));
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_MATERIAL, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_material(UmeshuIDirect3DDevice8* s, UMESHU_D3DMATERIAL8* out) {
    if (!out) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_material_params_t p = {0};
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_MATERIAL, &p, sizeof(p));
    if (SUCCEEDED(hr)) memcpy(out, &p.material, sizeof(*out));
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_set_light(UmeshuIDirect3DDevice8* s, DWORD idx, const UMESHU_D3DLIGHT8* lt) {
    if (!lt) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_light_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.index = idx;
    memcpy(&p.light, lt, sizeof(p.light));
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_LIGHT, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_light(UmeshuIDirect3DDevice8* s, DWORD index, UMESHU_D3DLIGHT8* out) {
    if (!out) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_light_params_t p = {0};
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.index = index;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_LIGHT, &p, sizeof(p));
    if (SUCCEEDED(hr)) memcpy(out, &p.light, sizeof(*out));
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_light_enable(UmeshuIDirect3DDevice8* s, DWORD idx, BOOL enable) {
    umeshu_d3d8_light_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.index = idx;
    p.enable = enable ? 1u : 0u;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_LIGHT_ENABLE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_light_enable(UmeshuIDirect3DDevice8* s, DWORD index, BOOL* out) {
    if (!out) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_light_params_t p = {0};
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.index = index;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_LIGHT_ENABLE, &p, sizeof(p));
    if (SUCCEEDED(hr)) *out = (BOOL)p.enable;
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_set_clip_plane(UmeshuIDirect3DDevice8* s, DWORD index, const FLOAT* value) {
    return clip_call((UmeshuProxyBase*)s, UMESHU_DXVK_OP_D3D8_DEV_CLIP_STATE, UMESHU_SET_CLIP_PLANE, index, value, NULL);
}
static HRESULT UMESHU_STDCALL dev8_get_clip_plane(UmeshuIDirect3DDevice8* s, DWORD index, FLOAT* value) {
    return clip_call((UmeshuProxyBase*)s, UMESHU_DXVK_OP_D3D8_DEV_CLIP_STATE, UMESHU_GET_CLIP_PLANE, index, NULL, value);
}

static HRESULT UMESHU_STDCALL dev8_set_rs(UmeshuIDirect3DDevice8* s, UINT state, DWORD val) {
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = state;
    p.value = val;
    D3DDeviceCache* cache = ((ProxyD3d8Object*)s)->cache;
    D3DScalar* slot = state < 256 ? &cache->state.render[state] : NULL;
    return state_call(cache, D3D_SET_SCALAR, slot, val,
                      UMESHU_DXVK_OP_D3D8_DEV_SET_RENDER_STATE, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_rs(UmeshuIDirect3DDevice8* s, UINT state, DWORD* val) {
    if (!val) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = state;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_RENDER_STATE, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) *val = p.value;
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_begin_sb(UmeshuIDirect3DDevice8* s) {
    umeshu_d3d8_dev_simple_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    D3DDeviceCache* cache = ((ProxyD3d8Object*)s)->cache;
    return state_call(cache, D3D_BEGIN_BLOCK, NULL, 0,
                      UMESHU_DXVK_OP_D3D8_DEV_BEGIN_STATE_BLOCK, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_end_sb(UmeshuIDirect3DDevice8* s, DWORD* tok) {
    if (!tok) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    D3DDeviceCache* cache = ((ProxyD3d8Object*)s)->cache;
    HRESULT hr = state_call(cache, D3D_END_BLOCK, NULL, 0,
                      UMESHU_DXVK_OP_D3D8_DEV_END_STATE_BLOCK, &p, sizeof(p));
    if (SUCCEEDED(hr)) *tok = p.value;
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_apply_sb(UmeshuIDirect3DDevice8* s, DWORD tok) {
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = tok;
    D3DDeviceCache* cache = ((ProxyD3d8Object*)s)->cache;
    return state_call(cache, D3D_APPLY_BLOCK, NULL, 0,
                      UMESHU_DXVK_OP_D3D8_DEV_APPLY_STATE_BLOCK, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_capture_sb(UmeshuIDirect3DDevice8* s, DWORD tok) {
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = tok;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_CAPTURE_STATE_BLOCK, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_delete_sb(UmeshuIDirect3DDevice8* s, DWORD tok) {
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = tok;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_DELETE_STATE_BLOCK, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_create_sb(UmeshuIDirect3DDevice8* s, UINT type, DWORD* tok) {
    if (!tok) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = type;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_CREATE_STATE_BLOCK, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) *tok = p.value;
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_set_clip_status(UmeshuIDirect3DDevice8* s, const UMESHU_D3DCLIPSTATUS8* value) {
    return clip_call((UmeshuProxyBase*)s, UMESHU_DXVK_OP_D3D8_DEV_CLIP_STATE, UMESHU_SET_CLIP_STATUS, 0, value, NULL);
}
static HRESULT UMESHU_STDCALL dev8_get_clip_status(UmeshuIDirect3DDevice8* s, UMESHU_D3DCLIPSTATUS8* value) {
    return clip_call((UmeshuProxyBase*)s, UMESHU_DXVK_OP_D3D8_DEV_CLIP_STATE, UMESHU_GET_CLIP_STATUS, 0, NULL, value);
}

static HRESULT UMESHU_STDCALL dev8_get_texture(UmeshuIDirect3DDevice8* s, DWORD stage, UmeshuIDirect3DBaseTexture8** ppTex) {
    if (!ppTex) return UMESHU_D3DERR_INVALIDCALL;
    *ppTex = NULL;
    umeshu_d3d8_texture_stage_obj_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.stage = stage;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_TEXTURE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr)) return hr;
    if (p.texture) {
        ProxyD3d8Object* tex = alloc_d3d8_obj(&g_d3d8_texture_vtbl, UMESHU_DXVK_KIND_D3D8_TEXTURE, p.texture, s, UMESHU_D3D8_RTYPE_TEXTURE);
        if (!tex) { release_d3d8_handle(p.texture); return E_OUTOFMEMORY; }
        *ppTex = (UmeshuIDirect3DBaseTexture8*)tex;
    }
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_set_texture(UmeshuIDirect3DDevice8* s, DWORD stage, UmeshuIDirect3DBaseTexture8* tex) {
    umeshu_d3d8_texture_stage_obj_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.stage = stage;
    p.texture = umeshu_proxy_get_handle(tex, UMESHU_DXVK_KIND_D3D8_TEXTURE);
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_TEXTURE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_tss(UmeshuIDirect3DDevice8* s, DWORD stage, UINT type, DWORD* val) {
    if (!val) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = stage; p.arg1 = type;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_TSS, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) *val = p.value;
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_set_tss(UmeshuIDirect3DDevice8* s, DWORD stage, UINT type, DWORD val) {
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = stage; p.arg1 = type; p.value = val;
    D3DDeviceCache* cache = ((ProxyD3d8Object*)s)->cache;
    D3DScalar* slot = stage < 8 && type < 36 ? &cache->state.stage[stage][type] : NULL;
    return state_call(cache, D3D_SET_SCALAR, slot, val,
                      UMESHU_DXVK_OP_D3D8_DEV_SET_TSS, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_validate_device(UmeshuIDirect3DDevice8* s, DWORD* passes) {
    (void)s;
    if (passes) *passes = 1;
    return S_OK;
}
static HRESULT UMESHU_STDCALL dev8_get_info(UmeshuIDirect3DDevice8* s, DWORD id, void* st, DWORD sz) {
    (void)s; (void)id; (void)st; (void)sz; return S_FALSE;
}
static HRESULT UMESHU_STDCALL dev8_set_palette(UmeshuIDirect3DDevice8* s, UINT n, const PALETTEENTRY* e) {
    return color_call((UmeshuProxyBase*)s, UMESHU_DXVK_OP_D3D8_DEV_COLOR_STATE, UMESHU_SET_PALETTE, n, 0, e, NULL);
}
static HRESULT UMESHU_STDCALL dev8_get_palette(UmeshuIDirect3DDevice8* s, UINT n, PALETTEENTRY* e) {
    return color_call((UmeshuProxyBase*)s, UMESHU_DXVK_OP_D3D8_DEV_COLOR_STATE, UMESHU_GET_PALETTE, n, 0, NULL, e);
}
static HRESULT UMESHU_STDCALL dev8_set_cur_palette(UmeshuIDirect3DDevice8* s, UINT n) {
    return color_call((UmeshuProxyBase*)s, UMESHU_DXVK_OP_D3D8_DEV_COLOR_STATE, UMESHU_SET_CURRENT_PALETTE, n, 0, NULL, NULL);
}
static HRESULT UMESHU_STDCALL dev8_get_cur_palette(UmeshuIDirect3DDevice8* s, UINT* n) {
    return color_call((UmeshuProxyBase*)s, UMESHU_DXVK_OP_D3D8_DEV_COLOR_STATE, UMESHU_GET_CURRENT_PALETTE, 0, 0, NULL, n);
}

static HRESULT UMESHU_STDCALL dev8_draw_prim(UmeshuIDirect3DDevice8* s, UINT pt, UINT startVtx, UINT primCount) {
    umeshu_d3d8_draw_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.primitive_type = pt;
    p.start_vertex_or_index = startVtx;
    p.primitive_count = primCount;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_DRAW_PRIMITIVE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_draw_idx_prim(
    UmeshuIDirect3DDevice8* s, UINT pt, UINT minIdx, UINT numVerts, UINT startIdx, UINT primCount)
{
    umeshu_d3d8_draw_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.primitive_type = pt;
    p.min_vertex_index = minIdx;
    p.num_vertices = numVerts;
    p.start_vertex_or_index = startIdx;
    p.primitive_count = primCount;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_DRAW_INDEXED_PRIM, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_draw_prim_up(
    UmeshuIDirect3DDevice8* s, UINT pt, UINT primCount, const void* data, UINT stride)
{
    umeshu_d3d8_draw_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.primitive_type = pt;
    p.primitive_count = primCount;
    p.vertex_data_ptr = (uint64_t)(uintptr_t)data;
    p.vertex_stride = stride;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_DRAW_PRIMITIVE_UP, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_draw_idx_prim_up(
    UmeshuIDirect3DDevice8* s, UINT pt, UINT minIdx, UINT numVerts, UINT primCount,
    const void* idxData, UINT idxFmt, const void* vtxData, UINT stride)
{
    umeshu_d3d8_draw_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.primitive_type = pt;
    p.min_vertex_index = minIdx;
    p.num_vertices = numVerts;
    p.primitive_count = primCount;
    p.index_data_ptr = (uint64_t)(uintptr_t)idxData;
    p.index_format = idxFmt;
    p.vertex_data_ptr = (uint64_t)(uintptr_t)vtxData;
    p.vertex_stride = stride;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_DRAW_INDEXED_PRIM_UP, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_process_vertices(
    UmeshuIDirect3DDevice8* s, UINT src, UINT dst, UINT cnt, UmeshuIDirect3DVertexBuffer8* buf, DWORD flags)
{
    (void)s; (void)src; (void)dst; (void)cnt; (void)buf; (void)flags;
    return E_NOTIMPL;
}

static HRESULT UMESHU_STDCALL dev8_create_vs(
    UmeshuIDirect3DDevice8* s, const DWORD* decl, const DWORD* func, DWORD* handle, DWORD usage)
{
    if (!handle) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_sized_shader_params_t p;
    memset(&p, 0, sizeof(p));
    p.decl_dwords = umeshu_d3d8_token_count(decl, UMESHU_D3D8_TOKEN_LIMIT, 1);
    p.func_dwords = umeshu_d3d8_token_count(func, UMESHU_D3D8_TOKEN_LIMIT, 0);
    if (!p.decl_dwords || (func && !p.func_dwords)) return UMESHU_D3DERR_INVALIDCALL;
    p.base.device = ((ProxyD3d8Object*)s)->base.handle;
    p.base.decl_ptr = (uint64_t)(uintptr_t)decl;
    p.base.func_ptr = (uint64_t)(uintptr_t)func;
    p.base.usage = usage;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_CREATE_VERTEX_SHADER, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) *handle = p.base.out_shader_handle;
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_set_vs(UmeshuIDirect3DDevice8* s, DWORD handle) {
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = handle;
    D3DDeviceCache* cache = ((ProxyD3d8Object*)s)->cache;
    return state_call(cache, D3D_SET_SCALAR, &cache->state.vertex, handle,
                      UMESHU_DXVK_OP_D3D8_DEV_SET_VERTEX_SHADER, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_vs(UmeshuIDirect3DDevice8* s, DWORD* handle) {
    if (!handle) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_VERTEX_SHADER, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) *handle = p.value;
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_delete_vs(UmeshuIDirect3DDevice8* s, DWORD handle) {
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = handle;
    D3DDeviceCache* cache = ((ProxyD3d8Object*)s)->cache;
    return state_call(cache, D3D_DELETE_VS, &cache->state.vertex, handle,
                      UMESHU_DXVK_OP_D3D8_DEV_DELETE_VERTEX_SHADER, &p, sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_set_vs_const(UmeshuIDirect3DDevice8* s, DWORD reg, const void* data, DWORD cnt) {
    umeshu_d3d8_shader_const_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.start_register = reg;
    p.data_ptr = (uint64_t)(uintptr_t)data;
    p.constant_count = cnt;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_VS_CONST, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_vs_const(UmeshuIDirect3DDevice8* s, DWORD reg, void* data, DWORD cnt) {
    (void)s; (void)reg;
    if (data && cnt) memset(data, 0, (size_t)cnt * 16u);
    return S_OK;
}
static HRESULT UMESHU_STDCALL dev8_get_vs_decl(UmeshuIDirect3DDevice8* s, DWORD h, void* d, DWORD* sz) {
    (void)s; (void)h; (void)d; if (sz) *sz = 0; return UMESHU_D3DERR_INVALIDCALL;
}
static HRESULT UMESHU_STDCALL dev8_get_vs_func(UmeshuIDirect3DDevice8* s, DWORD h, void* d, DWORD* sz) {
    (void)s; (void)h; (void)d; if (sz) *sz = 0; return UMESHU_D3DERR_INVALIDCALL;
}

static HRESULT UMESHU_STDCALL dev8_set_stream_src(
    UmeshuIDirect3DDevice8* s, UINT stream, UmeshuIDirect3DVertexBuffer8* vb, UINT stride)
{
    umeshu_d3d8_set_stream_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.buffer = umeshu_proxy_get_handle(vb, UMESHU_DXVK_KIND_D3D8_VERTEX_BUFFER);
    p.stream_or_base_vertex = stream;
    p.stride = stride;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_STREAM_SOURCE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_stream_src(
    UmeshuIDirect3DDevice8* s, UINT stream, UmeshuIDirect3DVertexBuffer8** ppVB, UINT* pStride)
{
    (void)s; (void)stream;
    if (ppVB) *ppVB = NULL;
    if (pStride) *pStride = 0;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_set_indices(
    UmeshuIDirect3DDevice8* s, UmeshuIDirect3DIndexBuffer8* ib, UINT baseVtx)
{
    umeshu_d3d8_set_stream_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.buffer = umeshu_proxy_get_handle(ib, UMESHU_DXVK_KIND_D3D8_INDEX_BUFFER);
    p.stream_or_base_vertex = baseVtx;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_INDICES, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_indices(
    UmeshuIDirect3DDevice8* s, UmeshuIDirect3DIndexBuffer8** ppIB, UINT* pBaseVtx)
{
    (void)s;
    if (ppIB) *ppIB = NULL;
    if (pBaseVtx) *pBaseVtx = 0;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev8_create_ps(UmeshuIDirect3DDevice8* s, const DWORD* func, DWORD* handle) {
    if (!handle) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_sized_shader_params_t p;
    memset(&p, 0, sizeof(p));
    p.func_dwords = umeshu_d3d8_token_count(func, UMESHU_D3D8_TOKEN_LIMIT, 0);
    if (!p.func_dwords) return UMESHU_D3DERR_INVALIDCALL;
    p.base.device = ((ProxyD3d8Object*)s)->base.handle;
    p.base.func_ptr = (uint64_t)(uintptr_t)func;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_CREATE_PIXEL_SHADER, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) *handle = p.base.out_shader_handle;
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_set_ps(UmeshuIDirect3DDevice8* s, DWORD handle) {
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = handle;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_PIXEL_SHADER, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_ps(UmeshuIDirect3DDevice8* s, DWORD* handle) {
    if (!handle) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_GET_PIXEL_SHADER, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) *handle = p.value;
    return hr;
}

static HRESULT UMESHU_STDCALL dev8_delete_ps(UmeshuIDirect3DDevice8* s, DWORD handle) {
    umeshu_d3d8_state_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = handle;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_DELETE_PIXEL_SHADER, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_set_ps_const(UmeshuIDirect3DDevice8* s, DWORD reg, const void* data, DWORD cnt) {
    umeshu_d3d8_shader_const_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d8Object*)s)->base.handle;
    p.start_register = reg;
    p.data_ptr = (uint64_t)(uintptr_t)data;
    p.constant_count = cnt;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_DEV_SET_PS_CONST, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL dev8_get_ps_const(UmeshuIDirect3DDevice8* s, DWORD reg, void* data, DWORD cnt) {
    (void)s; (void)reg;
    if (data && cnt) memset(data, 0, (size_t)cnt * 16u);
    return S_OK;
}
static HRESULT UMESHU_STDCALL dev8_get_ps_func(UmeshuIDirect3DDevice8* s, DWORD h, void* d, DWORD* sz) {
    (void)s; (void)h; (void)d; if (sz) *sz = 0; return UMESHU_D3DERR_INVALIDCALL;
}
static HRESULT UMESHU_STDCALL dev8_draw_rect_patch(UmeshuIDirect3DDevice8* s, UINT h, const FLOAT* segs, const UMESHU_D3DRECTPATCH_INFO8* info) {
    (void)s; (void)h; (void)segs; (void)info; return E_NOTIMPL;
}
static HRESULT UMESHU_STDCALL dev8_draw_tri_patch(UmeshuIDirect3DDevice8* s, UINT h, const FLOAT* segs, const UMESHU_D3DTRIPATCH_INFO8* info) {
    (void)s; (void)h; (void)segs; (void)info; return E_NOTIMPL;
}
static HRESULT UMESHU_STDCALL dev8_delete_patch(UmeshuIDirect3DDevice8* s, UINT h) {
    (void)s; (void)h; return S_OK;
}

static const UmeshuIDirect3DDevice8Vtbl g_d3d8_device_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuIDirect3DDevice8*, UmeshuRefIID, void**))d3d8_common_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DDevice8*))d3d8_common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuIDirect3DDevice8*))d3d8_common_release,
    dev8_test_coop,
    dev8_get_avail_tex_mem,
    dev8_discard_bytes,
    dev8_get_direct3d,
    dev8_get_caps,
    dev8_get_display_mode,
    dev8_get_creation_params,
    dev8_set_cursor_props,
    dev8_set_cursor_pos,
    dev8_show_cursor,
    dev8_create_swapchain,
    dev8_reset,
    dev8_present,
    dev8_get_back_buffer,
    dev8_get_raster_status,
    dev8_set_gamma,
    dev8_get_gamma,
    dev8_create_texture,
    dev8_create_vol_tex,
    dev8_create_cube_tex,
    dev8_create_vb,
    dev8_create_ib,
    dev8_create_rt,
    dev8_create_ds,
    dev8_create_img_surf,
    dev8_copy_rects,
    dev8_update_texture,
    dev8_get_front_buffer,
    dev8_set_rt,
    dev8_get_rt,
    dev8_get_ds,
    dev8_begin_scene,
    dev8_end_scene,
    dev8_clear,
    dev8_set_transform,
    dev8_get_transform,
    dev8_mul_transform,
    dev8_set_viewport,
    dev8_get_viewport,
    dev8_set_material,
    dev8_get_material,
    dev8_set_light,
    dev8_get_light,
    dev8_light_enable,
    dev8_get_light_enable,
    dev8_set_clip_plane,
    dev8_get_clip_plane,
    dev8_set_rs,
    dev8_get_rs,
    dev8_begin_sb,
    dev8_end_sb,
    dev8_apply_sb,
    dev8_capture_sb,
    dev8_delete_sb,
    dev8_create_sb,
    dev8_set_clip_status,
    dev8_get_clip_status,
    dev8_get_texture,
    dev8_set_texture,
    dev8_get_tss,
    dev8_set_tss,
    dev8_validate_device,
    dev8_get_info,
    dev8_set_palette,
    dev8_get_palette,
    dev8_set_cur_palette,
    dev8_get_cur_palette,
    dev8_draw_prim,
    dev8_draw_idx_prim,
    dev8_draw_prim_up,
    dev8_draw_idx_prim_up,
    dev8_process_vertices,
    dev8_create_vs,
    dev8_set_vs,
    dev8_get_vs,
    dev8_delete_vs,
    dev8_set_vs_const,
    dev8_get_vs_const,
    dev8_get_vs_decl,
    dev8_get_vs_func,
    dev8_set_stream_src,
    dev8_get_stream_src,
    dev8_set_indices,
    dev8_get_indices,
    dev8_create_ps,
    dev8_set_ps,
    dev8_get_ps,
    dev8_delete_ps,
    dev8_set_ps_const,
    dev8_get_ps_const,
    dev8_get_ps_func,
    dev8_draw_rect_patch,
    dev8_draw_tri_patch,
    dev8_delete_patch,
};

/* ---------- IDirect3D8 ---------- */

static HRESULT UMESHU_STDCALL d3d8_reg_sw_dev(UmeshuIDirect3D8* s, void* fn) {
    (void)s; (void)fn; return UMESHU_D3DERR_INVALIDCALL;
}

static UINT UMESHU_STDCALL d3d8_get_adapter_count(UmeshuIDirect3D8* s) {
    umeshu_d3d8_u32_query_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    if (FAILED(umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_GET_ADAPTER_COUNT, &p, (uint32_t)sizeof(p)))) return 0;
    return p.out_value;
}

static HRESULT UMESHU_STDCALL d3d8_get_adapter_ident(
    UmeshuIDirect3D8* s, UINT adapter, DWORD flags, UMESHU_D3DADAPTER_IDENTIFIER8* ident)
{
    if (!ident) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_adapter_ident_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d8 = ((ProxyD3d8Object*)s)->base.handle;
    p.adapter = adapter;
    p.flags = flags;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_GET_ADAPTER_IDENTIFIER, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        memset(ident, 0, sizeof(*ident));
        memcpy(ident->Driver, p.identifier.driver, sizeof(ident->Driver));
        memcpy(ident->Description, p.identifier.description, sizeof(ident->Description));
        ident->DriverVersion = p.identifier.driver_version;
        ident->VendorId = p.identifier.vendor_id;
        ident->DeviceId = p.identifier.device_id;
        ident->SubSysId = p.identifier.sub_sys_id;
        ident->Revision = p.identifier.revision;
        memcpy(&ident->DeviceIdentifier, p.identifier.device_identifier, sizeof(ident->DeviceIdentifier));
        ident->WHQLLevel = p.identifier.whql_level;
    }
    return hr;
}

static UINT UMESHU_STDCALL d3d8_get_adapter_mode_count(UmeshuIDirect3D8* s, UINT adapter) {
    umeshu_d3d8_u32_query_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = adapter;
    if (FAILED(umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_GET_ADAPTER_MODE_COUNT, &p, (uint32_t)sizeof(p)))) return 0;
    return p.out_value;
}

static HRESULT UMESHU_STDCALL d3d8_enum_adapter_modes(
    UmeshuIDirect3D8* s, UINT adapter, UINT mode, UMESHU_D3DDISPLAYMODE8* pMode)
{
    if (!pMode) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_display_mode_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    p.adapter = adapter;
    p.mode_index = mode;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_ENUM_ADAPTER_MODES, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pMode->Width = p.mode.width;
        pMode->Height = p.mode.height;
        pMode->RefreshRate = p.mode.refresh_rate;
        pMode->Format = p.mode.format;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL d3d8_get_adapter_display_mode(
    UmeshuIDirect3D8* s, UINT adapter, UMESHU_D3DDISPLAYMODE8* pMode)
{
    if (!pMode) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_display_mode_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    p.adapter = adapter;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_GET_ADAPTER_DISPLAY_MODE, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) {
        pMode->Width = p.mode.width;
        pMode->Height = p.mode.height;
        pMode->RefreshRate = p.mode.refresh_rate;
        pMode->Format = p.mode.format;
    }
    return hr;
}

static HRESULT UMESHU_STDCALL d3d8_check_device_type(
    UmeshuIDirect3D8* s, UINT adapter, UINT checkType, UINT dispFmt, UINT bbFmt, BOOL windowed)
{
    umeshu_d3d8_check_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d8 = ((ProxyD3d8Object*)s)->base.handle;
    p.adapter = adapter; p.device_type = checkType;
    p.arg0 = dispFmt; p.arg1 = bbFmt; p.arg2 = windowed ? 1u : 0u;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_CHECK_DEVICE_TYPE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL d3d8_check_device_format(
    UmeshuIDirect3D8* s, UINT adapter, UINT devType, UINT adapterFmt, DWORD usage, UINT rtype, UINT checkFmt)
{
    umeshu_d3d8_check_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d8 = ((ProxyD3d8Object*)s)->base.handle;
    p.adapter = adapter; p.device_type = devType;
    p.arg0 = adapterFmt; p.arg1 = usage; p.arg2 = rtype; p.arg3 = checkFmt;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_CHECK_DEVICE_FORMAT, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL d3d8_check_ms(
    UmeshuIDirect3D8* s, UINT adapter, UINT devType, UINT surfFmt, BOOL windowed, UINT msType)
{
    umeshu_d3d8_check_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d8 = ((ProxyD3d8Object*)s)->base.handle;
    p.adapter = adapter; p.device_type = devType;
    p.arg0 = surfFmt; p.arg1 = windowed ? 1u : 0u; p.arg2 = msType;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_CHECK_DEVICE_MULTISAMPLE, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL d3d8_check_ds_match(
    UmeshuIDirect3D8* s, UINT adapter, UINT devType, UINT adapterFmt, UINT rtFmt, UINT dsFmt)
{
    umeshu_d3d8_check_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d8 = ((ProxyD3d8Object*)s)->base.handle;
    p.adapter = adapter; p.device_type = devType;
    p.arg0 = adapterFmt; p.arg1 = rtFmt; p.arg2 = dsFmt;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_CHECK_DEPTH_STENCIL_MATCH, &p, (uint32_t)sizeof(p));
}

static HRESULT UMESHU_STDCALL d3d8_get_device_caps(
    UmeshuIDirect3D8* s, UINT adapter, UINT devType, UMESHU_D3DCAPS8* pCaps)
{
    if (!pCaps) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d8_caps_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    p.adapter = adapter; p.device_type = devType;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_GET_DEVICE_CAPS, &p, (uint32_t)sizeof(p));
    if (SUCCEEDED(hr)) unpack_caps(&p.caps, pCaps);
    return hr;
}

static HMONITOR UMESHU_STDCALL d3d8_get_adapter_monitor(UmeshuIDirect3D8* s, UINT adapter) {
    umeshu_d3d8_u64_query_params_t p;
    memset(&p, 0, sizeof(p));
    p.object = ((ProxyD3d8Object*)s)->base.handle;
    p.arg0 = adapter;
    if (FAILED(umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_GET_ADAPTER_MONITOR, &p, (uint32_t)sizeof(p)))) return NULL;
    return (HMONITOR)(uintptr_t)p.out_value;
}

static HRESULT UMESHU_STDCALL d3d8_create_device(
    UmeshuIDirect3D8* s,
    UINT adapter,
    UINT devType,
    HWND hFocusWindow,
    DWORD behaviorFlags,
    UMESHU_D3DPRESENT_PARAMETERS8* pp,
    UmeshuIDirect3DDevice8** ppDev)
{
    if (!pp || !ppDev) return UMESHU_D3DERR_INVALIDCALL;
    *ppDev = NULL;
    umeshu_d3d8_create_device_params_t p;
    memset(&p, 0, sizeof(p));
    p.d3d8 = ((ProxyD3d8Object*)s)->base.handle;
    p.adapter = adapter;
    p.device_type = devType;
    p.h_focus_window = (uint64_t)(uintptr_t)hFocusWindow;
    p.behavior_flags = behaviorFlags;
    pack_present_params(hFocusWindow, pp, &p.present_params);
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_CREATE_DEVICE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_device) return hr;
    unpack_present_params(&p.present_params, pp);
    ProxyD3d8Object* dev = alloc_d3d8_obj(&g_d3d8_device_vtbl, UMESHU_DXVK_KIND_D3D8_DEVICE, p.out_device, NULL, 0);
    if (!dev) { release_d3d8_handle(p.out_device); return E_OUTOFMEMORY; }
    *ppDev = (UmeshuIDirect3DDevice8*)dev;
    return S_OK;
}

static const UmeshuIDirect3D8Vtbl g_d3d8_vtbl = {
    (HRESULT  (UMESHU_STDCALL *)(UmeshuIDirect3D8*, UmeshuRefIID, void**))d3d8_common_qi,
    (ULONG    (UMESHU_STDCALL *)(UmeshuIDirect3D8*))d3d8_common_addref,
    (ULONG    (UMESHU_STDCALL *)(UmeshuIDirect3D8*))d3d8_common_release,
    d3d8_reg_sw_dev,
    d3d8_get_adapter_count,
    d3d8_get_adapter_ident,
    d3d8_get_adapter_mode_count,
    d3d8_enum_adapter_modes,
    d3d8_get_adapter_display_mode,
    d3d8_check_device_type,
    d3d8_check_device_format,
    d3d8_check_ms,
    d3d8_check_ds_match,
    d3d8_get_device_caps,
    d3d8_get_adapter_monitor,
    d3d8_create_device,
};

/* ---------- Public d3d8.dll exports ---------- */

UMESHU_DLL_EXPORT UmeshuIDirect3D8* UMESHU_STDCALL Direct3DCreate8(UINT SDKVersion) {
    umeshu_d3d8_create_params_t p;
    memset(&p, 0, sizeof(p));
    p.sdk_version = SDKVersion;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D8_CREATE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_d3d8) return NULL;
    ProxyD3d8Object* obj = alloc_d3d8_obj(&g_d3d8_vtbl, UMESHU_DXVK_KIND_D3D8_INTERFACE, p.out_d3d8, NULL, 0);
    if (!obj) {
        release_d3d8_handle(p.out_d3d8);
        return NULL;
    }
    return (UmeshuIDirect3D8*)obj;
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL ValidatePixelShader(
    const DWORD* pPixelShader,
    const UMESHU_D3DCAPS8* pCaps,
    BOOL ErrorReturn,
    char** pErrorString)
{
    HRESULT res = S_OK;
    const char* msg = "";
    if (!pPixelShader) {
        return E_FAIL;
    }
    uint32_t maj = UMESHU_D3D8_SHADER_VERSION_MAJOR(pPixelShader[0]);
    uint32_t min = UMESHU_D3D8_SHADER_VERSION_MINOR(pPixelShader[0]);
    if (maj != 1u || min > 4u) {
        res = E_FAIL;
        msg = "Unsupported D3D8 pixel shader version";
    } else if (pCaps && pPixelShader[0] > pCaps->PixelShaderVersion) {
        res = E_FAIL;
        msg = "Pixel shader version exceeds device caps";
    }
    if (!ErrorReturn || res == S_OK) msg = "";
#if defined(_WIN32) && !defined(UMESHU_DXVK_HOST_TEST)
    if (pErrorString) {
        size_t len = strlen(msg) + 1u;
        *pErrorString = (char*)HeapAlloc(GetProcessHeap(), 0, len);
        if (*pErrorString) memcpy(*pErrorString, msg, len);
    }
#else
    (void)msg;
    if (pErrorString) *pErrorString = NULL;
#endif
    return res;
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL ValidateVertexShader(
    const DWORD* pVertexShader,
    const DWORD* pVertexDecl,
    const UMESHU_D3DCAPS8* pCaps,
    BOOL ErrorReturn,
    char** pErrorString)
{
    (void)pVertexDecl;
    HRESULT res = S_OK;
    const char* msg = "";
    if (!pVertexShader) {
        res = E_FAIL;
        msg = "Null vertex shader";
    } else {
        uint32_t maj = UMESHU_D3D8_SHADER_VERSION_MAJOR(pVertexShader[0]);
        uint32_t min = UMESHU_D3D8_SHADER_VERSION_MINOR(pVertexShader[0]);
        if (maj != 1u || min > 1u) {
            res = E_FAIL;
            msg = "Unsupported D3D8 vertex shader version";
        } else if (pCaps && pVertexShader[0] > pCaps->VertexShaderVersion) {
            res = E_FAIL;
            msg = "Vertex shader version exceeds device caps";
        }
    }
    if (!ErrorReturn || res == S_OK) msg = "";
#if defined(_WIN32) && !defined(UMESHU_DXVK_HOST_TEST)
    if (pErrorString) {
        size_t len = strlen(msg) + 1u;
        *pErrorString = (char*)HeapAlloc(GetProcessHeap(), 0, len);
        if (*pErrorString) memcpy(*pErrorString, msg, len);
    }
#else
    (void)msg;
    if (pErrorString) *pErrorString = NULL;
#endif
    return res;
}

UMESHU_DLL_EXPORT void UMESHU_STDCALL DebugSetMute(void) {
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
