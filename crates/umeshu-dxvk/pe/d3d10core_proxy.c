#include "proxy_common.h"
#include "umeshu_dxvk_d3d10_abi.h"
#include "umeshu_dxvk_d3d10_defs.h"

#include <stdlib.h>
#include <string.h>

typedef struct ProxyD3d10Object {
    UmeshuProxyBase base;
    UmeshuID3D11Device* interop;
    UINT flags;
    UINT feature_level;
    UINT eviction_priority;
    UINT text_filter_width;
    UINT text_filter_height;
    UMESHU_D3D10_BUFFER_DESC buf_desc;
    UMESHU_D3D10_TEXTURE2D_DESC tex2d_desc;
    UMESHU_D3D10_RENDER_TARGET_VIEW_DESC rtv_desc;
    UMESHU_D3D10_DEPTH_STENCIL_VIEW_DESC dsv_desc;
    UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC1 srv_desc;
    UMESHU_D3D10_RASTERIZER_DESC raster_desc;
    UMESHU_D3D10_BLEND_DESC blend_desc;
    UMESHU_D3D10_BLEND_DESC1 blend1_desc;
    UMESHU_D3D10_DEPTH_STENCIL_DESC depth_desc;
    UMESHU_D3D10_SAMPLER_DESC sampler_desc;
    UMESHU_D3D10_QUERY_DESC query_desc;
} ProxyD3d10Object;

static const UmeshuID3D10Device1Vtbl            g_device10_vtbl;
static const UmeshuID3D10BufferVtbl             g_buffer10_vtbl;
static const UmeshuID3D10Texture2DVtbl          g_texture2d10_vtbl;
static const UmeshuID3D10RenderTargetViewVtbl   g_rtv10_vtbl;
static const UmeshuID3D10DepthStencilViewVtbl   g_dsv10_vtbl;
static const UmeshuID3D10ShaderResourceView1Vtbl g_srv10_vtbl;
static const UmeshuID3D10DeviceChildVtbl        g_child10_vtbl;
static const UmeshuID3D10RasterizerStateVtbl    g_raster10_vtbl;
static const UmeshuID3D10BlendState1Vtbl        g_blend10_vtbl;
static const UmeshuID3D10DepthStencilStateVtbl  g_depth10_vtbl;
static const UmeshuID3D10SamplerStateVtbl       g_sampler10_vtbl;
static const UmeshuID3D10QueryVtbl              g_query10_vtbl;

static ProxyD3d10Object* alloc_d3d10_obj(
    const void* vtbl, uint32_t kind, umeshu_dxvk_handle_t handle, void* owner)
{
    ProxyD3d10Object* obj = (ProxyD3d10Object*)calloc(1, sizeof(ProxyD3d10Object));
    if (!obj) return NULL;
    obj->base.lpVtbl = vtbl;
    obj->base.magic = UMESHU_PROXY_MAGIC;
    obj->base.kind = kind;
    obj->base.refcount = 1;
    obj->base.handle = handle;
    obj->base.owner_device = owner;
    return obj;
}

static void release_raw_handle10(umeshu_dxvk_handle_t h) {
    if (!h) return;
    umeshu_dxvk_ref_params_t p;
    memset(&p, 0, sizeof(p));
    p.handle = h;
    umeshu_proxy_call(UMESHU_DXVK_OP_RELEASE, &p, (uint32_t)sizeof(p));
}

/* ---------- Common IUnknown + ID3D10DeviceChild helpers ---------- */

static ULONG UMESHU_STDCALL common10_addref(void* self) {
    return (ULONG)umeshu_proxy_inc_ref(&((ProxyD3d10Object*)self)->base.refcount);
}

static void destroy_interop(UmeshuID3D11Device* inner) {
    if (!inner) return;
    /* Detach the controlling unknown before dropping the private reference. */
    ((UmeshuProxyBase*)inner)->owner_device = NULL;
    inner->lpVtbl->Release(inner);
}

static ULONG UMESHU_STDCALL common10_release(void* self) {
    ProxyD3d10Object* obj = self;
    if (obj->base.kind != UMESHU_DXVK_KIND_D3D10_DEVICE) return umeshu_proxy_release_base(&obj->base);
    ULONG refs = (ULONG)umeshu_proxy_dec_ref(&obj->base.refcount);
    if (!refs) {
        destroy_interop(obj->interop);
        release_raw_handle10(obj->base.handle);
        free(obj);
    }
    return refs;
}

static void UMESHU_STDCALL child10_get_device(void* self, UmeshuID3D10Device** ppDevice) {
    if (!ppDevice) return;
    UmeshuID3D10Device* dev = (UmeshuID3D10Device*)((ProxyD3d10Object*)self)->base.owner_device;
    *ppDevice = dev;
    if (dev) dev->lpVtbl->AddRef(dev);
}

static HRESULT UMESHU_STDCALL child10_get_priv(void* s, UmeshuRefIID g, UINT* sz, void* d) {
    (void)s; (void)g; (void)sz; (void)d; return DXGI_ERROR_NOT_FOUND;
}
static HRESULT UMESHU_STDCALL child10_set_priv(void* s, UmeshuRefIID g, UINT sz, const void* d) {
    (void)s; (void)g; (void)sz; (void)d; return S_OK;
}
static HRESULT UMESHU_STDCALL child10_set_privi(void* s, UmeshuRefIID g, const void* d) {
    (void)s; (void)g; (void)d; return S_OK;
}

static HRESULT UMESHU_STDCALL child10_qi(void* self, UmeshuRefIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    ProxyD3d10Object* o = (ProxyD3d10Object*)self;
    int match = umeshu_guid_eq(riid, &UMESHU_IID_IUnknown) ||
                umeshu_guid_eq(riid, &UMESHU_IID_ID3D10DeviceChild);
    switch (o->base.kind) {
        case UMESHU_DXVK_KIND_D3D10_BUFFER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10Resource) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10Buffer);
            break;
        case UMESHU_DXVK_KIND_D3D10_TEXTURE2D:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10Resource) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10Texture2D);
            break;
        case UMESHU_DXVK_KIND_D3D10_RTV:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10View) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10RenderTargetView);
            break;
        case UMESHU_DXVK_KIND_D3D10_DSV:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10View) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10DepthStencilView);
            break;
        case UMESHU_DXVK_KIND_D3D10_SRV:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10View) ||
                    umeshu_guid_eq(riid, &UMESHU_IID_ID3D10ShaderResourceView) ||
                    umeshu_guid_eq(riid, &UMESHU_IID_ID3D10ShaderResourceView1);
            break;
        case UMESHU_DXVK_KIND_D3D10_VERTEX_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10VertexShader);
            break;
        case UMESHU_DXVK_KIND_D3D10_PIXEL_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10PixelShader);
            break;
        case UMESHU_DXVK_KIND_D3D10_GEOM_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10GeometryShader);
            break;
        case UMESHU_DXVK_KIND_D3D10_INPUT_LAYOUT:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10InputLayout);
            break;
        case UMESHU_DXVK_KIND_D3D10_RASTER_STATE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10RasterizerState);
            break;
        case UMESHU_DXVK_KIND_D3D10_BLEND_STATE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10BlendState) ||
                    umeshu_guid_eq(riid, &UMESHU_IID_ID3D10BlendState1);
            break;
        case UMESHU_DXVK_KIND_D3D10_DEPTH_STATE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10DepthStencilState);
            break;
        case UMESHU_DXVK_KIND_D3D10_SAMPLER_STATE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10SamplerState);
            break;
        case UMESHU_DXVK_KIND_D3D10_QUERY:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10Asynchronous) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D10Query);
            break;
        default:
            break;
    }
    if (!match) return E_NOINTERFACE;
    *ppv = self;
    common10_addref(self);
    return S_OK;
}

/* ---------- Resource / Buffer / Texture2D methods ---------- */

static void UMESHU_STDCALL res10_get_type(void* self, UINT* dim) {
    if (!dim) return;
    ProxyD3d10Object* o = (ProxyD3d10Object*)self;
    *dim = (o->base.kind == UMESHU_DXVK_KIND_D3D10_BUFFER)
        ? UMESHU_D3D10_RESOURCE_DIMENSION_BUFFER
        : UMESHU_D3D10_RESOURCE_DIMENSION_TEXTURE2D;
}
static void UMESHU_STDCALL res10_set_evict(void* self, UINT p) { ((ProxyD3d10Object*)self)->eviction_priority = p; }
static UINT UMESHU_STDCALL res10_get_evict(void* self) { return ((ProxyD3d10Object*)self)->eviction_priority; }

static HRESULT UMESHU_STDCALL buf10_map(UmeshuID3D10Buffer* self, UINT mapType, UINT mapFlags, void** ppData) {
    if (!ppData) return E_POINTER;
    *ppData = NULL;
    ProxyD3d10Object* o = (ProxyD3d10Object*)self;
    size_t hint_bytes = o->buf_desc.ByteWidth;
    size_t bounce_cap = 0;
    void* bounce_mem = NULL;
    if (hint_bytes > 0) {
        bounce_mem = umeshu_bounce_acquire(o->base.handle, 0, hint_bytes, &bounce_cap);
    }

    umeshu_d3d10_map_params_t p;
    memset(&p, 0, sizeof(p));
    p.resource = o->base.handle;
    p.subresource = 0;
    p.map_type = mapType;
    p.map_flags = mapFlags;
    p.force_bounce = (uint32_t)umeshu_bounce_force_enabled();
    p.bounce_ptr = (uint64_t)(uintptr_t)bounce_mem;
    p.bounce_capacity = (uint64_t)bounce_cap;

    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_BUFFER_MAP, &p, (uint32_t)sizeof(p));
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
        hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_BUFFER_MAP, &p, (uint32_t)sizeof(p));
    }
    if (FAILED(hr)) {
        if (bounce_mem) umeshu_bounce_unlock(o->base.handle, 0);
        return hr;
    }
    if (!p.used_bounce && bounce_mem) {
        umeshu_bounce_unlock(o->base.handle, 0);
    }
    *ppData = p.used_bounce ? bounce_mem : (void*)(uintptr_t)p.direct_ptr;
    return S_OK;
}

static void UMESHU_STDCALL buf10_unmap(UmeshuID3D10Buffer* self) {
    umeshu_d3d10_unmap_params_t p;
    memset(&p, 0, sizeof(p));
    p.resource = ((ProxyD3d10Object*)self)->base.handle;
    p.subresource = 0;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_BUFFER_UNMAP, &p, (uint32_t)sizeof(p));
    umeshu_bounce_unlock(p.resource, 0);
}

static void UMESHU_STDCALL buf10_get_desc(UmeshuID3D10Buffer* self, UMESHU_D3D10_BUFFER_DESC* pDesc) {
    if (!pDesc) return;
    *pDesc = ((ProxyD3d10Object*)self)->buf_desc;
}

static HRESULT UMESHU_STDCALL tex2d10_map(
    UmeshuID3D10Texture2D* self, UINT subresource, UINT mapType, UINT mapFlags, UMESHU_D3D10_MAPPED_TEXTURE2D* pMappedTex2D)
{
    if (!pMappedTex2D) return E_POINTER;
    memset(pMappedTex2D, 0, sizeof(*pMappedTex2D));
    ProxyD3d10Object* o = (ProxyD3d10Object*)self;

    size_t hint_bytes = 0;
    if (o->tex2d_desc.Width && o->tex2d_desc.Height) {
        hint_bytes = (size_t)o->tex2d_desc.Width * (size_t)o->tex2d_desc.Height * 4u;
    }
    size_t bounce_cap = 0;
    void* bounce_mem = NULL;
    if (hint_bytes > 0) {
        bounce_mem = umeshu_bounce_acquire(o->base.handle, subresource, hint_bytes, &bounce_cap);
    }

    umeshu_d3d10_map_params_t p;
    memset(&p, 0, sizeof(p));
    p.resource = o->base.handle;
    p.subresource = subresource;
    p.map_type = mapType;
    p.map_flags = mapFlags;
    p.force_bounce = (uint32_t)umeshu_bounce_force_enabled();
    p.bounce_ptr = (uint64_t)(uintptr_t)bounce_mem;
    p.bounce_capacity = (uint64_t)bounce_cap;

    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_TEX2D_MAP, &p, (uint32_t)sizeof(p));
    if (hr == E_OUTOFMEMORY && p.required_bytes > bounce_cap) {
        if (bounce_mem) {
            umeshu_bounce_unlock(o->base.handle, subresource);
            bounce_mem = NULL;
            bounce_cap = 0;
        }
        bounce_mem = umeshu_bounce_acquire(o->base.handle, subresource, (size_t)p.required_bytes, &bounce_cap);
        if (!bounce_mem) return E_OUTOFMEMORY;
        p.bounce_ptr = (uint64_t)(uintptr_t)bounce_mem;
        p.bounce_capacity = (uint64_t)bounce_cap;
        hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_TEX2D_MAP, &p, (uint32_t)sizeof(p));
    }
    if (FAILED(hr)) {
        if (bounce_mem) umeshu_bounce_unlock(o->base.handle, subresource);
        return hr;
    }
    if (!p.used_bounce && bounce_mem) {
        umeshu_bounce_unlock(o->base.handle, subresource);
    }
    pMappedTex2D->pData = p.used_bounce ? bounce_mem : (void*)(uintptr_t)p.direct_ptr;
    pMappedTex2D->RowPitch = p.row_pitch;
    return S_OK;
}

static void UMESHU_STDCALL tex2d10_unmap(UmeshuID3D10Texture2D* self, UINT subresource) {
    umeshu_d3d10_unmap_params_t p;
    memset(&p, 0, sizeof(p));
    p.resource = ((ProxyD3d10Object*)self)->base.handle;
    p.subresource = subresource;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_TEX2D_UNMAP, &p, (uint32_t)sizeof(p));
    umeshu_bounce_unlock(p.resource, subresource);
}

static void UMESHU_STDCALL tex2d10_get_desc(UmeshuID3D10Texture2D* self, UMESHU_D3D10_TEXTURE2D_DESC* pDesc) {
    if (!pDesc) return;
    ProxyD3d10Object* o = (ProxyD3d10Object*)self;
    if (o->tex2d_desc.Width == 0) {
        umeshu_d3d10_resource_info_params_t p;
        memset(&p, 0, sizeof(p));
        p.resource = o->base.handle;
        if (SUCCEEDED(umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_RESOURCE_GET_INFO, &p, (uint32_t)sizeof(p)))) {
            o->tex2d_desc.Width = p.texture2d_desc.width;
            o->tex2d_desc.Height = p.texture2d_desc.height;
            o->tex2d_desc.MipLevels = p.texture2d_desc.mip_levels;
            o->tex2d_desc.ArraySize = p.texture2d_desc.array_size;
            o->tex2d_desc.Format = p.texture2d_desc.format;
            o->tex2d_desc.SampleDesc.Count = p.texture2d_desc.sample_desc.count;
            o->tex2d_desc.SampleDesc.Quality = p.texture2d_desc.sample_desc.quality;
            o->tex2d_desc.Usage = p.texture2d_desc.usage;
            o->tex2d_desc.BindFlags = p.texture2d_desc.bind_flags;
            o->tex2d_desc.CPUAccessFlags = p.texture2d_desc.cpu_access_flags;
            o->tex2d_desc.MiscFlags = p.texture2d_desc.misc_flags;
        }
    }
    *pDesc = o->tex2d_desc;
}

/* ---------- Views / States / Query methods ---------- */

static void UMESHU_STDCALL view10_get_resource(void* s, UmeshuID3D10Resource** r) { (void)s; if (r) *r = NULL; }
static void UMESHU_STDCALL rtv10_get_desc(UmeshuID3D10RenderTargetView* s, UMESHU_D3D10_RENDER_TARGET_VIEW_DESC* d) { if (d) *d = ((ProxyD3d10Object*)s)->rtv_desc; }
static void UMESHU_STDCALL dsv10_get_desc(UmeshuID3D10DepthStencilView* s, UMESHU_D3D10_DEPTH_STENCIL_VIEW_DESC* d) { if (d) *d = ((ProxyD3d10Object*)s)->dsv_desc; }
static void UMESHU_STDCALL srv10_get_desc(UmeshuID3D10ShaderResourceView1* s, UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC* d) { if (d) *d = ((ProxyD3d10Object*)s)->srv_desc; }
static void UMESHU_STDCALL srv10_get_desc1(UmeshuID3D10ShaderResourceView1* s, UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC1* d) { if (d) *d = ((ProxyD3d10Object*)s)->srv_desc; }
static void UMESHU_STDCALL raster10_get_desc(UmeshuID3D10RasterizerState* s, UMESHU_D3D10_RASTERIZER_DESC* d) { if (d) *d = ((ProxyD3d10Object*)s)->raster_desc; }
static void UMESHU_STDCALL blend10_get_desc(UmeshuID3D10BlendState1* s, UMESHU_D3D10_BLEND_DESC* d) { if (d) *d = ((ProxyD3d10Object*)s)->blend_desc; }
static void UMESHU_STDCALL blend10_get_desc1(UmeshuID3D10BlendState1* s, UMESHU_D3D10_BLEND_DESC1* d) { if (d) *d = ((ProxyD3d10Object*)s)->blend1_desc; }
static void UMESHU_STDCALL depth10_get_desc(UmeshuID3D10DepthStencilState* s, UMESHU_D3D10_DEPTH_STENCIL_DESC* d) { if (d) *d = ((ProxyD3d10Object*)s)->depth_desc; }
static void UMESHU_STDCALL sampler10_get_desc(UmeshuID3D10SamplerState* s, UMESHU_D3D10_SAMPLER_DESC* d) { if (d) *d = ((ProxyD3d10Object*)s)->sampler_desc; }

static void UMESHU_STDCALL query10_begin(UmeshuID3D10Query* self) {
    umeshu_d3d10_query_op_params_t p;
    memset(&p, 0, sizeof(p));
    p.query = ((ProxyD3d10Object*)self)->base.handle;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_QUERY_BEGIN, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL query10_end(UmeshuID3D10Query* self) {
    umeshu_d3d10_query_op_params_t p;
    memset(&p, 0, sizeof(p));
    p.query = ((ProxyD3d10Object*)self)->base.handle;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_QUERY_END, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL query10_get_data(UmeshuID3D10Query* self, void* data, UINT size, UINT flags) {
    umeshu_d3d10_query_get_data_params_t p;
    memset(&p, 0, sizeof(p));
    p.query = ((ProxyD3d10Object*)self)->base.handle;
    p.data_ptr = (uint64_t)(uintptr_t)data;
    p.data_size = size;
    p.get_data_flags = flags;
    return umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_QUERY_GET_DATA, &p, (uint32_t)sizeof(p));
}
static UINT UMESHU_STDCALL query10_get_data_size(UmeshuID3D10Query* self) {
    umeshu_d3d10_query_op_params_t p;
    memset(&p, 0, sizeof(p));
    p.query = ((ProxyD3d10Object*)self)->base.handle;
    if (SUCCEEDED(umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_QUERY_GET_DATA_SIZE, &p, (uint32_t)sizeof(p))) && p.out_value) {
        return p.out_value;
    }
    return sizeof(BOOL);
}
static void UMESHU_STDCALL query10_get_desc(UmeshuID3D10Query* s, UMESHU_D3D10_QUERY_DESC* d) {
    if (d) *d = ((ProxyD3d10Object*)s)->query_desc;
}

static const UmeshuID3D10BufferVtbl g_buffer10_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Buffer*, UmeshuRefIID, void**))child10_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10Buffer*))common10_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10Buffer*))common10_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10Buffer*, UmeshuID3D10Device**))child10_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Buffer*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Buffer*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Buffer*, UmeshuRefIID, const void*))child10_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10Buffer*, UINT*))res10_get_type,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10Buffer*, UINT))res10_set_evict,
    (UINT    (UMESHU_STDCALL *)(UmeshuID3D10Buffer*))res10_get_evict,
    buf10_map,
    buf10_unmap,
    buf10_get_desc,
};

static const UmeshuID3D10Texture2DVtbl g_texture2d10_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Texture2D*, UmeshuRefIID, void**))child10_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10Texture2D*))common10_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10Texture2D*))common10_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10Texture2D*, UmeshuID3D10Device**))child10_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Texture2D*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Texture2D*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Texture2D*, UmeshuRefIID, const void*))child10_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10Texture2D*, UINT*))res10_get_type,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10Texture2D*, UINT))res10_set_evict,
    (UINT    (UMESHU_STDCALL *)(UmeshuID3D10Texture2D*))res10_get_evict,
    tex2d10_map,
    tex2d10_unmap,
    tex2d10_get_desc,
};

static const UmeshuID3D10RenderTargetViewVtbl g_rtv10_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10RenderTargetView*, UmeshuRefIID, void**))child10_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10RenderTargetView*))common10_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10RenderTargetView*))common10_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10RenderTargetView*, UmeshuID3D10Device**))child10_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10RenderTargetView*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10RenderTargetView*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10RenderTargetView*, UmeshuRefIID, const void*))child10_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10RenderTargetView*, UmeshuID3D10Resource**))view10_get_resource,
    rtv10_get_desc,
};

static const UmeshuID3D10DepthStencilViewVtbl g_dsv10_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilView*, UmeshuRefIID, void**))child10_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilView*))common10_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilView*))common10_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilView*, UmeshuID3D10Device**))child10_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilView*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilView*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilView*, UmeshuRefIID, const void*))child10_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilView*, UmeshuID3D10Resource**))view10_get_resource,
    dsv10_get_desc,
};

static const UmeshuID3D10ShaderResourceView1Vtbl g_srv10_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10ShaderResourceView1*, UmeshuRefIID, void**))child10_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10ShaderResourceView1*))common10_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10ShaderResourceView1*))common10_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10ShaderResourceView1*, UmeshuID3D10Device**))child10_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10ShaderResourceView1*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10ShaderResourceView1*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10ShaderResourceView1*, UmeshuRefIID, const void*))child10_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10ShaderResourceView1*, UmeshuID3D10Resource**))view10_get_resource,
    srv10_get_desc,
    srv10_get_desc1,
};

static const UmeshuID3D10DeviceChildVtbl g_child10_vtbl = {
    child10_qi,
    common10_addref,
    common10_release,
    child10_get_device,
    child10_get_priv,
    child10_set_priv,
    child10_set_privi,
};

static const UmeshuID3D10RasterizerStateVtbl g_raster10_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10RasterizerState*, UmeshuRefIID, void**))child10_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10RasterizerState*))common10_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10RasterizerState*))common10_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10RasterizerState*, UmeshuID3D10Device**))child10_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10RasterizerState*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10RasterizerState*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10RasterizerState*, UmeshuRefIID, const void*))child10_set_privi,
    raster10_get_desc,
};

static const UmeshuID3D10BlendState1Vtbl g_blend10_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10BlendState1*, UmeshuRefIID, void**))child10_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10BlendState1*))common10_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10BlendState1*))common10_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10BlendState1*, UmeshuID3D10Device**))child10_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10BlendState1*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10BlendState1*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10BlendState1*, UmeshuRefIID, const void*))child10_set_privi,
    blend10_get_desc,
    blend10_get_desc1,
};

static const UmeshuID3D10DepthStencilStateVtbl g_depth10_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilState*, UmeshuRefIID, void**))child10_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilState*))common10_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilState*))common10_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilState*, UmeshuID3D10Device**))child10_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilState*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilState*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10DepthStencilState*, UmeshuRefIID, const void*))child10_set_privi,
    depth10_get_desc,
};

static const UmeshuID3D10SamplerStateVtbl g_sampler10_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10SamplerState*, UmeshuRefIID, void**))child10_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10SamplerState*))common10_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10SamplerState*))common10_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10SamplerState*, UmeshuID3D10Device**))child10_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10SamplerState*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10SamplerState*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10SamplerState*, UmeshuRefIID, const void*))child10_set_privi,
    sampler10_get_desc,
};

static const UmeshuID3D10QueryVtbl g_query10_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Query*, UmeshuRefIID, void**))child10_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10Query*))common10_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D10Query*))common10_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D10Query*, UmeshuID3D10Device**))child10_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Query*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Query*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Query*, UmeshuRefIID, const void*))child10_set_privi,
    query10_begin,
    query10_end,
    query10_get_data,
    query10_get_data_size,
    query10_get_desc,
};

/* Cross-DLL wrapper called by dxgi_proxy.c for IDXGISwapChain::GetBuffer(IID_ID3D10Texture2D). */
UMESHU_DLL_EXPORT void* umeshu_wrap_d3d10_texture2d(umeshu_dxvk_handle_t handle, void* device) {
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_texture2d10_vtbl, UMESHU_DXVK_KIND_D3D10_TEXTURE2D, handle, device);
    return (void*)o;
}

#if defined(UMESHU_DXVK_HOST_TEST) && !defined(_WIN32)
__attribute__((constructor))
static void umeshu_d3d10_register_wrapper_ctor(void) {
    umeshu_register_d3d10_tex2d_wrapper(umeshu_wrap_d3d10_texture2d);
}
#endif

/* ---------- ID3D10Device / ID3D10Device1 ---------- */

static HRESULT dev10_interop(ProxyD3d10Object* dev, UmeshuRefIID iid, void** out) {
    UmeshuID3D11Device* inner = __atomic_load_n(&dev->interop, __ATOMIC_ACQUIRE);
    if (!inner) {
#if defined(_WIN32) && !defined(UMESHU_DXVK_HOST_TEST)
        typedef UmeshuID3D11Device* (__cdecl *wrap_fn)(UmeshuIUnknown*, umeshu_dxvk_handle_t, UINT, UINT);
        HMODULE mod = GetModuleHandleA("d3d11.dll");
        if (!mod) mod = LoadLibraryA("d3d11.dll");
        wrap_fn wrap = mod ? (wrap_fn)(void*)GetProcAddress(mod, "umeshu_wrap_d3d11_device") : NULL;
        if (!wrap) return E_NOINTERFACE;
#else
        UmeshuID3D11Device* (*wrap)(UmeshuIUnknown*, umeshu_dxvk_handle_t, UINT, UINT) = umeshu_wrap_d3d11_device;
#endif
        umeshu_dxgi_query_device_params_t p = {0};
        p.device10 = dev->base.handle;
        p.flags = dev->flags;
        p.feature_level = dev->feature_level;
        HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_DXGI_QUERY_D3D11_DEVICE, &p, sizeof(p));
        if (FAILED(hr) || !p.out_device) return FAILED(hr) ? hr : E_NOINTERFACE;
        UmeshuID3D11Device* candidate = wrap((UmeshuIUnknown*)dev, p.out_device, dev->flags, dev->feature_level);
        if (!candidate) { release_raw_handle10(p.out_device); return E_OUTOFMEMORY; }
        if (__atomic_compare_exchange_n(&dev->interop, &inner, candidate, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            inner = candidate;
        else
            destroy_interop(candidate);
    }
    return inner->lpVtbl->QueryInterface(inner, iid, out);
}

static HRESULT UMESHU_STDCALL dev10_qi(UmeshuID3D10Device1* self, UmeshuRefIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    if (umeshu_guid_eq(riid, &UMESHU_IID_IUnknown) ||
        umeshu_guid_eq(riid, &UMESHU_IID_ID3D10Device) ||
        umeshu_guid_eq(riid, &UMESHU_IID_ID3D10Device1)) {
        *ppv = self;
        common10_addref(self);
        return S_OK;
    }
    if (umeshu_guid_eq(riid, &UMESHU_IID_IDXGIDevice) || umeshu_guid_eq(riid, &UMESHU_IID_IDXGIDevice1) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIObject) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Device) ||
        umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Device1))
        return dev10_interop((ProxyD3d10Object*)self, riid, ppv);
    return E_NOINTERFACE;
}

static void dev10_set_slots_common(
    UmeshuID3D10Device1* self, uint32_t opcode, UINT startSlot, UINT count, void* const* objs, uint32_t expected_kind)
{
    umeshu_d3d10_set_slots_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)self)->base.handle;
    p.start_slot = startSlot;
    p.count = count > 16u ? 16u : count;
    for (uint32_t i = 0; i < p.count; i++) {
        p.handles[i] = objs ? umeshu_proxy_get_handle(objs[i], expected_kind) : UMESHU_DXVK_HANDLE_INVALID;
    }
    umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
}

static void UMESHU_STDCALL dev10_vs_set_cb(UmeshuID3D10Device1* s, UINT st, UINT n, UmeshuID3D10Buffer* const* b) {
    dev10_set_slots_common(s, UMESHU_DXVK_OP_D3D10_VS_SET_CBUFFERS, st, n, (void* const*)b, UMESHU_DXVK_KIND_D3D10_BUFFER);
}
static void UMESHU_STDCALL dev10_ps_set_srvs(UmeshuID3D10Device1* s, UINT st, UINT n, UmeshuID3D10ShaderResourceView* const* v) {
    dev10_set_slots_common(s, UMESHU_DXVK_OP_D3D10_PS_SET_SRVS, st, n, (void* const*)v, UMESHU_DXVK_KIND_D3D10_SRV);
}
static void UMESHU_STDCALL dev10_ps_set_shader(UmeshuID3D10Device1* s, UmeshuID3D10PixelShader* sh) {
    umeshu_d3d10_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(sh, UMESHU_DXVK_KIND_D3D10_PIXEL_SHADER);
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_PS_SET_SHADER, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_ps_set_samplers(UmeshuID3D10Device1* s, UINT st, UINT n, UmeshuID3D10SamplerState* const* smp) {
    dev10_set_slots_common(s, UMESHU_DXVK_OP_D3D10_PS_SET_SAMPLERS, st, n, (void* const*)smp, UMESHU_DXVK_KIND_D3D10_SAMPLER_STATE);
}
static void UMESHU_STDCALL dev10_vs_set_shader(UmeshuID3D10Device1* s, UmeshuID3D10VertexShader* sh) {
    umeshu_d3d10_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(sh, UMESHU_DXVK_KIND_D3D10_VERTEX_SHADER);
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_VS_SET_SHADER, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_draw_indexed(UmeshuID3D10Device1* s, UINT idxCount, UINT startIdx, INT baseVtx) {
    umeshu_d3d10_draw_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.count = idxCount;
    p.start_location = startIdx;
    p.base_vertex_location = baseVtx;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DRAW_INDEXED, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_draw(UmeshuID3D10Device1* s, UINT vtxCount, UINT startVtx) {
    umeshu_d3d10_draw_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.count = vtxCount;
    p.start_location = startVtx;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DRAW, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_ps_set_cb(UmeshuID3D10Device1* s, UINT st, UINT n, UmeshuID3D10Buffer* const* b) {
    dev10_set_slots_common(s, UMESHU_DXVK_OP_D3D10_PS_SET_CBUFFERS, st, n, (void* const*)b, UMESHU_DXVK_KIND_D3D10_BUFFER);
}
static void UMESHU_STDCALL dev10_ia_set_layout(UmeshuID3D10Device1* s, UmeshuID3D10InputLayout* l) {
    umeshu_d3d10_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(l, UMESHU_DXVK_KIND_D3D10_INPUT_LAYOUT);
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_IA_SET_INPUT_LAYOUT, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_ia_set_vbs(
    UmeshuID3D10Device1* s, UINT startSlot, UINT numBuffers,
    UmeshuID3D10Buffer* const* ppVBs, const UINT* pStrides, const UINT* pOffsets)
{
    umeshu_d3d10_ia_set_vb_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.start_slot = startSlot;
    p.num_buffers = numBuffers > 16u ? 16u : numBuffers;
    for (uint32_t i = 0; i < p.num_buffers; i++) {
        p.buffers[i] = ppVBs ? umeshu_proxy_get_handle(ppVBs[i], UMESHU_DXVK_KIND_D3D10_BUFFER) : UMESHU_DXVK_HANDLE_INVALID;
        p.strides[i] = pStrides ? pStrides[i] : 0u;
        p.offsets[i] = pOffsets ? pOffsets[i] : 0u;
    }
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_IA_SET_VERTEX_BUFFERS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_ia_set_ib(UmeshuID3D10Device1* s, UmeshuID3D10Buffer* ib, UINT fmt, UINT off) {
    umeshu_d3d10_ia_set_ib_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.buffer = umeshu_proxy_get_handle(ib, UMESHU_DXVK_KIND_D3D10_BUFFER);
    p.format = fmt;
    p.offset = off;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_IA_SET_INDEX_BUFFER, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_draw_idx_inst(UmeshuID3D10Device1* s, UINT cnt, UINT inst, UINT startIdx, INT baseVtx, UINT startInst) {
    umeshu_d3d10_draw_instanced_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)s)->base.handle;
    p.count_per_instance = cnt;
    p.instance_count = inst;
    p.start_location = startIdx;
    p.base_vertex_location = baseVtx;
    p.start_instance_location = startInst;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DRAW_INDEXED_INSTANCED, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_draw_inst(UmeshuID3D10Device1* s, UINT cnt, UINT inst, UINT startVtx, UINT startInst) {
    umeshu_d3d10_draw_instanced_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)s)->base.handle;
    p.count_per_instance = cnt;
    p.instance_count = inst;
    p.start_location = startVtx;
    p.start_instance_location = startInst;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DRAW_INSTANCED, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_gs_set_cb(UmeshuID3D10Device1* s, UINT st, UINT n, UmeshuID3D10Buffer* const* b) {
    dev10_set_slots_common(s, UMESHU_DXVK_OP_D3D10_GS_SET_CBUFFERS, st, n, (void* const*)b, UMESHU_DXVK_KIND_D3D10_BUFFER);
}
static void UMESHU_STDCALL dev10_gs_set_shader(UmeshuID3D10Device1* s, UmeshuID3D10GeometryShader* sh) {
    umeshu_d3d10_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(sh, UMESHU_DXVK_KIND_D3D10_GEOM_SHADER);
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_GS_SET_SHADER, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_ia_set_topology(UmeshuID3D10Device1* s, UINT topo) {
    umeshu_d3d10_set_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.value = topo;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_IA_SET_TOPOLOGY, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_noop_set_srvs(UmeshuID3D10Device1* s, UINT a, UINT b, UmeshuID3D10ShaderResourceView* const* c) { (void)s;(void)a;(void)b;(void)c; }
static void UMESHU_STDCALL dev10_noop_set_smp(UmeshuID3D10Device1* s, UINT a, UINT b, UmeshuID3D10SamplerState* const* c) { (void)s;(void)a;(void)b;(void)c; }
static void UMESHU_STDCALL dev10_noop_pred(UmeshuID3D10Device1* s, void* a, BOOL b) { (void)s;(void)a;(void)b; }
static void UMESHU_STDCALL dev10_om_set_rtvs(
    UmeshuID3D10Device1* s, UINT numViews,
    UmeshuID3D10RenderTargetView* const* ppRTVs, UmeshuID3D10DepthStencilView* pDSV)
{
    umeshu_d3d10_om_set_rtvs_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.num_views = numViews > 8u ? 8u : numViews;
    for (uint32_t i = 0; i < p.num_views; i++) {
        p.rtvs[i] = ppRTVs ? umeshu_proxy_get_handle(ppRTVs[i], UMESHU_DXVK_KIND_D3D10_RTV) : UMESHU_DXVK_HANDLE_INVALID;
    }
    p.dsv = umeshu_proxy_get_handle(pDSV, UMESHU_DXVK_KIND_D3D10_DSV);
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_OM_SET_RENDER_TARGETS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_om_set_blend(UmeshuID3D10Device1* s, UmeshuID3D10BlendState* b, const FLOAT factor[4], UINT mask) {
    umeshu_d3d10_om_set_blend_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.blend_state = umeshu_proxy_get_handle(b, UMESHU_DXVK_KIND_D3D10_BLEND_STATE);
    if (factor) memcpy(p.blend_factor, factor, sizeof(p.blend_factor));
    else { p.blend_factor[0]=1.0f; p.blend_factor[1]=1.0f; p.blend_factor[2]=1.0f; p.blend_factor[3]=1.0f; }
    p.sample_mask = mask;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_OM_SET_BLEND_STATE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_om_set_depth(UmeshuID3D10Device1* s, UmeshuID3D10DepthStencilState* d, UINT ref) {
    umeshu_d3d10_om_set_depth_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.depth_state = umeshu_proxy_get_handle(d, UMESHU_DXVK_KIND_D3D10_DEPTH_STATE);
    p.stencil_ref = ref;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_OM_SET_DEPTH_STATE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_noop_so(UmeshuID3D10Device1* s, UINT a, UmeshuID3D10Buffer* const* b, const UINT* c) { (void)s;(void)a;(void)b;(void)c; }
static void UMESHU_STDCALL dev10_noop_auto(UmeshuID3D10Device1* s) { (void)s; }
static void UMESHU_STDCALL dev10_rs_set_state(UmeshuID3D10Device1* s, UmeshuID3D10RasterizerState* r) {
    umeshu_d3d10_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(r, UMESHU_DXVK_KIND_D3D10_RASTER_STATE);
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_RS_SET_STATE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_rs_set_viewports(UmeshuID3D10Device1* s, UINT n, const UMESHU_D3D10_VIEWPORT* vps) {
    umeshu_d3d10_rs_set_viewports_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)s)->base.handle;
    p.num_viewports = n > 16u ? 16u : n;
    for (uint32_t i = 0; i < p.num_viewports && vps; i++) {
        p.viewports[i].top_left_x = vps[i].TopLeftX;
        p.viewports[i].top_left_y = vps[i].TopLeftY;
        p.viewports[i].width = vps[i].Width;
        p.viewports[i].height = vps[i].Height;
        p.viewports[i].min_depth = vps[i].MinDepth;
        p.viewports[i].max_depth = vps[i].MaxDepth;
    }
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_RS_SET_VIEWPORTS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_rs_set_scissors(UmeshuID3D10Device1* s, UINT n, const RECT* rects) {
    umeshu_d3d10_rs_set_scissors_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.num_rects = n > 16u ? 16u : n;
    for (uint32_t i = 0; i < p.num_rects && rects; i++) {
        p.rects[i].left = rects[i].left;
        p.rects[i].top = rects[i].top;
        p.rects[i].right = rects[i].right;
        p.rects[i].bottom = rects[i].bottom;
    }
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_RS_SET_SCISSOR_RECTS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_copy_region(
    UmeshuID3D10Device1* s, UmeshuID3D10Resource* dst, UINT dstSub, UINT dx, UINT dy, UINT dz,
    UmeshuID3D10Resource* src, UINT srcSub, const UMESHU_D3D10_BOX* box)
{
    umeshu_d3d10_copy_region_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.dst_resource = umeshu_proxy_get_handle(dst, UMESHU_DXVK_KIND_NONE);
    p.src_resource = umeshu_proxy_get_handle(src, UMESHU_DXVK_KIND_NONE);
    p.dst_subresource = dstSub;
    p.dst_x = dx; p.dst_y = dy; p.dst_z = dz;
    p.src_subresource = srcSub;
    if (box) {
        p.has_src_box = 1;
        p.src_box.left = box->left; p.src_box.top = box->top; p.src_box.front = box->front;
        p.src_box.right = box->right; p.src_box.bottom = box->bottom; p.src_box.back = box->back;
    }
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_COPY_SUBRESOURCE_REGION, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_copy_resource(UmeshuID3D10Device1* s, UmeshuID3D10Resource* dst, UmeshuID3D10Resource* src) {
    umeshu_d3d10_copy_resource_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.dst_resource = umeshu_proxy_get_handle(dst, UMESHU_DXVK_KIND_NONE);
    p.src_resource = umeshu_proxy_get_handle(src, UMESHU_DXVK_KIND_NONE);
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_COPY_RESOURCE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_update_subresource(
    UmeshuID3D10Device1* s, UmeshuID3D10Resource* dst, UINT dstSub,
    const UMESHU_D3D10_BOX* box, const void* srcData, UINT rowPitch, UINT depthPitch)
{
    umeshu_d3d10_update_subresource_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.dst_resource = umeshu_proxy_get_handle(dst, UMESHU_DXVK_KIND_NONE);
    p.dst_subresource = dstSub;
    if (box) {
        p.has_dst_box = 1;
        p.dst_box.left = box->left; p.dst_box.top = box->top; p.dst_box.front = box->front;
        p.dst_box.right = box->right; p.dst_box.bottom = box->bottom; p.dst_box.back = box->back;
    }
    p.src_data_ptr = (uint64_t)(uintptr_t)srcData;
    p.src_row_pitch = rowPitch;
    p.src_depth_pitch = depthPitch;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_UPDATE_SUBRESOURCE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_clear_rtv(UmeshuID3D10Device1* s, UmeshuID3D10RenderTargetView* rtv, const FLOAT rgba[4]) {
    if (!rtv || !rgba) return;
    umeshu_d3d10_clear_rtv_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.rtv = umeshu_proxy_get_handle(rtv, UMESHU_DXVK_KIND_D3D10_RTV);
    memcpy(p.color, rgba, sizeof(p.color));
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_CLEAR_RTV, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_clear_dsv(UmeshuID3D10Device1* s, UmeshuID3D10DepthStencilView* dsv, UINT flags, FLOAT depth, UINT8 stencil) {
    if (!dsv) return;
    umeshu_d3d10_clear_dsv_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.dsv = umeshu_proxy_get_handle(dsv, UMESHU_DXVK_KIND_D3D10_DSV);
    p.clear_flags = flags;
    p.depth = depth;
    p.stencil = stencil;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_CLEAR_DSV, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_generate_mips(UmeshuID3D10Device1* s, UmeshuID3D10ShaderResourceView* srv) {
    if (!srv) return;
    umeshu_d3d10_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(srv, UMESHU_DXVK_KIND_D3D10_SRV);
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_GENERATE_MIPS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_resolve_subresource(
    UmeshuID3D10Device1* s, UmeshuID3D10Resource* dst, UINT dstSub, UmeshuID3D10Resource* src, UINT srcSub, UINT fmt)
{
    umeshu_d3d10_resolve_subresource_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)s)->base.handle;
    p.dst_resource = umeshu_proxy_get_handle(dst, UMESHU_DXVK_KIND_NONE);
    p.src_resource = umeshu_proxy_get_handle(src, UMESHU_DXVK_KIND_NONE);
    p.dst_subresource = dstSub;
    p.src_subresource = srcSub;
    p.format = fmt;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_RESOLVE_SUBRESOURCE, &p, (uint32_t)sizeof(p));
}

/* Slots 39..62: Pipeline state getter stubs (zero out-params safely) */
static void UMESHU_STDCALL dev10_get_bufs_stub(UmeshuID3D10Device1* s, UINT st, UINT n, UmeshuID3D10Buffer** out) { (void)s;(void)st; if (out && n) memset(out, 0, sizeof(*out) * n); }
static void UMESHU_STDCALL dev10_get_srvs_stub(UmeshuID3D10Device1* s, UINT st, UINT n, UmeshuID3D10ShaderResourceView** out) { (void)s;(void)st; if (out && n) memset(out, 0, sizeof(*out) * n); }
static void UMESHU_STDCALL dev10_get_ps_stub(UmeshuID3D10Device1* s, UmeshuID3D10PixelShader** out) { (void)s; if (out) *out = NULL; }
static void UMESHU_STDCALL dev10_get_smp_stub(UmeshuID3D10Device1* s, UINT st, UINT n, UmeshuID3D10SamplerState** out) { (void)s;(void)st; if (out && n) memset(out, 0, sizeof(*out) * n); }
static void UMESHU_STDCALL dev10_get_vs_stub(UmeshuID3D10Device1* s, UmeshuID3D10VertexShader** out) { (void)s; if (out) *out = NULL; }
static void UMESHU_STDCALL dev10_get_il_stub(UmeshuID3D10Device1* s, UmeshuID3D10InputLayout** out) { (void)s; if (out) *out = NULL; }
static void UMESHU_STDCALL dev10_get_vbs_stub(UmeshuID3D10Device1* s, UINT st, UINT n, UmeshuID3D10Buffer** b, UINT* str, UINT* off) {
    (void)s;(void)st;
    if (b && n) memset(b, 0, sizeof(*b) * n);
    if (str && n) memset(str, 0, sizeof(*str) * n);
    if (off && n) memset(off, 0, sizeof(*off) * n);
}
static void UMESHU_STDCALL dev10_get_ib_stub(UmeshuID3D10Device1* s, UmeshuID3D10Buffer** b, UINT* f, UINT* o) {
    (void)s; if (b) *b = NULL; if (f) *f = 0; if (o) *o = 0;
}
static void UMESHU_STDCALL dev10_get_gs_stub(UmeshuID3D10Device1* s, UmeshuID3D10GeometryShader** out) { (void)s; if (out) *out = NULL; }
static void UMESHU_STDCALL dev10_get_topo_stub(UmeshuID3D10Device1* s, UINT* t) { (void)s; if (t) *t = 0; }
static void UMESHU_STDCALL dev10_get_pred_stub(UmeshuID3D10Device1* s, void** p, BOOL* v) { (void)s; if (p) *p = NULL; if (v) *v = FALSE; }
static void UMESHU_STDCALL dev10_get_rtvs_stub(UmeshuID3D10Device1* s, UINT n, UmeshuID3D10RenderTargetView** r, UmeshuID3D10DepthStencilView** d) {
    (void)s; if (r && n) memset(r, 0, sizeof(*r) * n); if (d) *d = NULL;
}
static void UMESHU_STDCALL dev10_get_blend_stub(UmeshuID3D10Device1* s, UmeshuID3D10BlendState** b, FLOAT f[4], UINT* m) {
    (void)s; if (b) *b = NULL; if (f) memset(f, 0, sizeof(FLOAT) * 4); if (m) *m = 0xFFFFFFFFu;
}
static void UMESHU_STDCALL dev10_get_depth_stub(UmeshuID3D10Device1* s, UmeshuID3D10DepthStencilState** d, UINT* r) {
    (void)s; if (d) *d = NULL; if (r) *r = 0;
}
static void UMESHU_STDCALL dev10_get_so_stub(UmeshuID3D10Device1* s, UINT n, UmeshuID3D10Buffer** b, UINT* o) {
    (void)s; if (b && n) memset(b, 0, sizeof(*b) * n); if (o && n) memset(o, 0, sizeof(*o) * n);
}
static void UMESHU_STDCALL dev10_get_rs_stub(UmeshuID3D10Device1* s, UmeshuID3D10RasterizerState** r) { (void)s; if (r) *r = NULL; }
static void UMESHU_STDCALL dev10_get_vps_stub(UmeshuID3D10Device1* s, UINT* n, UMESHU_D3D10_VIEWPORT* v) { (void)s;(void)v; if (n) *n = 0; }
static void UMESHU_STDCALL dev10_get_sc_stub(UmeshuID3D10Device1* s, UINT* n, RECT* r) { (void)s;(void)r; if (n) *n = 0; }

/* Slots 63..70 */
static HRESULT UMESHU_STDCALL dev10_get_removed_reason(UmeshuID3D10Device1* s) { (void)s; return S_OK; }
static HRESULT UMESHU_STDCALL dev10_set_exc_mode(UmeshuID3D10Device1* s, UINT f) { (void)s;(void)f; return S_OK; }
static UINT    UMESHU_STDCALL dev10_get_exc_mode(UmeshuID3D10Device1* s) { (void)s; return 0; }
static void    UMESHU_STDCALL dev10_clear_state(UmeshuID3D10Device1* s) {
    umeshu_d3d10_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_CLEAR_STATE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL dev10_flush(UmeshuID3D10Device1* s) {
    umeshu_d3d10_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d10Object*)s)->base.handle;
    umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_FLUSH, &p, (uint32_t)sizeof(p));
}

/* Slots 71..89: Create* */
static HRESULT UMESHU_STDCALL dev10_create_buffer(
    UmeshuID3D10Device1* self, const UMESHU_D3D10_BUFFER_DESC* pDesc,
    const UMESHU_D3D10_SUBRESOURCE_DATA* pInit, UmeshuID3D10Buffer** ppBuf)
{
    if (!pDesc) return E_INVALIDARG;
    if (ppBuf) *ppBuf = NULL;
    umeshu_d3d10_create_buffer_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.desc.byte_width = pDesc->ByteWidth;
    p.desc.usage = pDesc->Usage;
    p.desc.bind_flags = pDesc->BindFlags;
    p.desc.cpu_access_flags = pDesc->CPUAccessFlags;
    p.desc.misc_flags = pDesc->MiscFlags;
    if (pInit) {
        p.has_initial_data = 1;
        p.initial_data.sys_mem_ptr = (uint64_t)(uintptr_t)pInit->pSysMem;
        p.initial_data.sys_mem_pitch = pInit->SysMemPitch;
        p.initial_data.sys_mem_slice_pitch = pInit->SysMemSlicePitch;
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_BUFFER, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_buffer) return hr;
    if (!ppBuf) { release_raw_handle10(p.out_buffer); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_buffer10_vtbl, UMESHU_DXVK_KIND_D3D10_BUFFER, p.out_buffer, self);
    if (!o) { release_raw_handle10(p.out_buffer); return E_OUTOFMEMORY; }
    o->buf_desc = *pDesc;
    *ppBuf = (UmeshuID3D10Buffer*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_tex1d(UmeshuID3D10Device1* s, const void* d, const UMESHU_D3D10_SUBRESOURCE_DATA* i, void** o) {
    (void)s;(void)d;(void)i; if (o) *o = NULL; return E_NOTIMPL;
}

static HRESULT UMESHU_STDCALL dev10_create_tex2d(
    UmeshuID3D10Device1* self, const UMESHU_D3D10_TEXTURE2D_DESC* pDesc,
    const UMESHU_D3D10_SUBRESOURCE_DATA* pInit, UmeshuID3D10Texture2D** ppTex)
{
    if (!pDesc) return E_INVALIDARG;
    if (ppTex) *ppTex = NULL;
    umeshu_d3d10_create_texture2d_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.desc.width = pDesc->Width;
    p.desc.height = pDesc->Height;
    p.desc.mip_levels = pDesc->MipLevels;
    p.desc.array_size = pDesc->ArraySize;
    p.desc.format = pDesc->Format;
    p.desc.sample_desc.count = pDesc->SampleDesc.Count;
    p.desc.sample_desc.quality = pDesc->SampleDesc.Quality;
    p.desc.usage = pDesc->Usage;
    p.desc.bind_flags = pDesc->BindFlags;
    p.desc.cpu_access_flags = pDesc->CPUAccessFlags;
    p.desc.misc_flags = pDesc->MiscFlags;

    umeshu_d3d11_subresource_data_t init_stack[16];
    umeshu_d3d11_subresource_data_t* init_buf = NULL;
    if (pInit) {
        uint32_t levels = 0;
        for (UINT size = pDesc->Width > pDesc->Height ? pDesc->Width : pDesc->Height;
             size; size >>= 1u) ++levels;
        const UINT mips = pDesc->MipLevels ? pDesc->MipLevels : levels;
        if (!pDesc->Width || !pDesc->Height || !pDesc->ArraySize || mips > levels ||
            pDesc->ArraySize > 65536u / mips) return E_INVALIDARG;
        const UINT total = mips * pDesc->ArraySize;
        if (total <= 16u) {
            init_buf = init_stack;
        } else {
            init_buf = (umeshu_d3d11_subresource_data_t*)calloc(total, sizeof(*init_buf));
            if (!init_buf) return E_OUTOFMEMORY;
        }
        for (uint32_t i = 0; i < total; i++) {
            init_buf[i].sys_mem_ptr = (uint64_t)(uintptr_t)pInit[i].pSysMem;
            init_buf[i].sys_mem_pitch = pInit[i].SysMemPitch;
            init_buf[i].sys_mem_slice_pitch = pInit[i].SysMemSlicePitch;
        }
        p.initial_data_count = total;
        p.initial_data_ptr = (uint64_t)(uintptr_t)init_buf;
    }

    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_TEXTURE2D, &p, (uint32_t)sizeof(p));
    if (init_buf && init_buf != init_stack) free(init_buf);
    if (FAILED(hr) || !p.out_texture) return hr;
    if (!ppTex) { release_raw_handle10(p.out_texture); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_texture2d10_vtbl, UMESHU_DXVK_KIND_D3D10_TEXTURE2D, p.out_texture, self);
    if (!o) { release_raw_handle10(p.out_texture); return E_OUTOFMEMORY; }
    o->tex2d_desc = *pDesc;
    *ppTex = (UmeshuID3D10Texture2D*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_tex3d(UmeshuID3D10Device1* s, const void* d, const UMESHU_D3D10_SUBRESOURCE_DATA* i, void** o) {
    (void)s;(void)d;(void)i; if (o) *o = NULL; return E_NOTIMPL;
}

static HRESULT create_srv_common10(
    UmeshuID3D10Device1* self, uint32_t opcode, UmeshuID3D10Resource* res,
    const UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC1* desc, void** ppSRV)
{
    if (!res) return E_INVALIDARG;
    if (ppSRV) *ppSRV = NULL;
    umeshu_d3d10_create_srv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.resource = umeshu_proxy_get_handle(res, UMESHU_DXVK_KIND_NONE);
    if (desc) {
        p.has_desc = 1;
        p.desc.format = desc->Format;
        p.desc.view_dimension = desc->ViewDimension;
        p.desc.param0 = desc->Param0; p.desc.param1 = desc->Param1;
        p.desc.param2 = desc->Param2; p.desc.param3 = desc->Param3;
    }
    HRESULT hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_srv) return hr;
    if (!ppSRV) { release_raw_handle10(p.out_srv); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_srv10_vtbl, UMESHU_DXVK_KIND_D3D10_SRV, p.out_srv, self);
    if (!o) { release_raw_handle10(p.out_srv); return E_OUTOFMEMORY; }
    if (desc) o->srv_desc = *desc;
    *ppSRV = o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_srv(
    UmeshuID3D10Device1* self, UmeshuID3D10Resource* res,
    const UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC* desc, UmeshuID3D10ShaderResourceView** ppSRV)
{
    return create_srv_common10(self, UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_SRV, res, desc, (void**)ppSRV);
}

static HRESULT UMESHU_STDCALL dev10_create_srv1(
    UmeshuID3D10Device1* self, UmeshuID3D10Resource* res,
    const UMESHU_D3D10_SHADER_RESOURCE_VIEW_DESC1* desc, UmeshuID3D10ShaderResourceView1** ppSRV)
{
    return create_srv_common10(self, UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_SRV1, res, desc, (void**)ppSRV);
}

static HRESULT UMESHU_STDCALL dev10_create_rtv(
    UmeshuID3D10Device1* self, UmeshuID3D10Resource* res,
    const UMESHU_D3D10_RENDER_TARGET_VIEW_DESC* desc, UmeshuID3D10RenderTargetView** ppRTV)
{
    if (!res) return E_INVALIDARG;
    if (ppRTV) *ppRTV = NULL;
    umeshu_d3d10_create_rtv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.resource = umeshu_proxy_get_handle(res, UMESHU_DXVK_KIND_NONE);
    if (desc) {
        p.has_desc = 1;
        p.desc.format = desc->Format;
        p.desc.view_dimension = desc->ViewDimension;
        p.desc.param0 = desc->Param0; p.desc.param1 = desc->Param1; p.desc.param2 = desc->Param2;
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_RTV, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_rtv) return hr;
    if (!ppRTV) { release_raw_handle10(p.out_rtv); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_rtv10_vtbl, UMESHU_DXVK_KIND_D3D10_RTV, p.out_rtv, self);
    if (!o) { release_raw_handle10(p.out_rtv); return E_OUTOFMEMORY; }
    if (desc) o->rtv_desc = *desc;
    *ppRTV = (UmeshuID3D10RenderTargetView*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_dsv(
    UmeshuID3D10Device1* self, UmeshuID3D10Resource* res,
    const UMESHU_D3D10_DEPTH_STENCIL_VIEW_DESC* desc, UmeshuID3D10DepthStencilView** ppDSV)
{
    if (!res) return E_INVALIDARG;
    if (ppDSV) *ppDSV = NULL;
    umeshu_d3d10_create_dsv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.resource = umeshu_proxy_get_handle(res, UMESHU_DXVK_KIND_NONE);
    if (desc) {
        p.has_desc = 1;
        p.desc.format = desc->Format;
        p.desc.view_dimension = desc->ViewDimension;
        p.desc.param0 = desc->Param0; p.desc.param1 = desc->Param1; p.desc.param2 = desc->Param2;
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_DSV, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_dsv) return hr;
    if (!ppDSV) { release_raw_handle10(p.out_dsv); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_dsv10_vtbl, UMESHU_DXVK_KIND_D3D10_DSV, p.out_dsv, self);
    if (!o) { release_raw_handle10(p.out_dsv); return E_OUTOFMEMORY; }
    if (desc) o->dsv_desc = *desc;
    *ppDSV = (UmeshuID3D10DepthStencilView*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_input_layout(
    UmeshuID3D10Device1* self, const UMESHU_D3D10_INPUT_ELEMENT_DESC* pElems, UINT numElems,
    const void* bytecode, SIZE_T len, UmeshuID3D10InputLayout** ppLayout)
{
    if (!pElems || numElems == 0 || numElems > 32u || !bytecode || len == 0) return E_INVALIDARG;
    if (ppLayout) *ppLayout = NULL;
    umeshu_d3d11_input_element_desc_t* arr = (umeshu_d3d11_input_element_desc_t*)calloc(numElems, sizeof(*arr));
    if (!arr) return E_OUTOFMEMORY;
    for (UINT i = 0; i < numElems; i++) {
        if (pElems[i].SemanticName) {
            size_t slen = strlen(pElems[i].SemanticName);
            if (slen >= sizeof(arr[i].semantic_name)) slen = sizeof(arr[i].semantic_name) - 1;
            memcpy(arr[i].semantic_name, pElems[i].SemanticName, slen);
        }
        arr[i].semantic_index = pElems[i].SemanticIndex;
        arr[i].format = pElems[i].Format;
        arr[i].input_slot = pElems[i].InputSlot;
        arr[i].aligned_byte_offset = pElems[i].AlignedByteOffset;
        arr[i].input_slot_class = pElems[i].InputSlotClass;
        arr[i].instance_data_step_rate = pElems[i].InstanceDataStepRate;
    }
    umeshu_d3d10_create_input_layout_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.elements_ptr = (uint64_t)(uintptr_t)arr;
    p.bytecode_ptr = (uint64_t)(uintptr_t)bytecode;
    p.bytecode_length = (uint64_t)len;
    p.num_elements = numElems;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_INPUT_LAYOUT, &p, (uint32_t)sizeof(p));
    free(arr);
    if (FAILED(hr) || !p.out_layout) return hr;
    if (!ppLayout) { release_raw_handle10(p.out_layout); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_child10_vtbl, UMESHU_DXVK_KIND_D3D10_INPUT_LAYOUT, p.out_layout, self);
    if (!o) { release_raw_handle10(p.out_layout); return E_OUTOFMEMORY; }
    *ppLayout = (UmeshuID3D10InputLayout*)o;
    return S_OK;
}

static HRESULT create_shader_common10(
    UmeshuID3D10Device1* self, uint32_t opcode, uint32_t kind,
    const void* bytecode, SIZE_T len, void** ppShader)
{
    if (!bytecode || len == 0) return E_INVALIDARG;
    if (ppShader) *ppShader = NULL;
    umeshu_d3d10_create_shader_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.bytecode_ptr = (uint64_t)(uintptr_t)bytecode;
    p.bytecode_length = (uint64_t)len;
    HRESULT hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_shader) return hr;
    if (!ppShader) { release_raw_handle10(p.out_shader); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_child10_vtbl, kind, p.out_shader, self);
    if (!o) { release_raw_handle10(p.out_shader); return E_OUTOFMEMORY; }
    *ppShader = o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_vs(UmeshuID3D10Device1* s, const void* b, SIZE_T l, UmeshuID3D10VertexShader** o) {
    return create_shader_common10(s, UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_VS, UMESHU_DXVK_KIND_D3D10_VERTEX_SHADER, b, l, (void**)o);
}
static HRESULT UMESHU_STDCALL dev10_create_gs(UmeshuID3D10Device1* s, const void* b, SIZE_T l, UmeshuID3D10GeometryShader** o) {
    return create_shader_common10(s, UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_GS, UMESHU_DXVK_KIND_D3D10_GEOM_SHADER, b, l, (void**)o);
}
static HRESULT UMESHU_STDCALL dev10_create_gs_so_stub(
    UmeshuID3D10Device1* s, const void* b, SIZE_T l, const void* d, UINT ne, UINT st, UmeshuID3D10GeometryShader** o)
{
    (void)s;(void)b;(void)l;(void)d;(void)ne;(void)st; if (o) *o = NULL; return E_NOTIMPL;
}
static HRESULT UMESHU_STDCALL dev10_create_ps(UmeshuID3D10Device1* s, const void* b, SIZE_T l, UmeshuID3D10PixelShader** o) {
    return create_shader_common10(s, UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_PS, UMESHU_DXVK_KIND_D3D10_PIXEL_SHADER, b, l, (void**)o);
}

static HRESULT UMESHU_STDCALL dev10_create_blend(
    UmeshuID3D10Device1* self, const UMESHU_D3D10_BLEND_DESC* desc, UmeshuID3D10BlendState** ppState)
{
    if (!desc) return E_INVALIDARG;
    if (ppState) *ppState = NULL;
    umeshu_d3d10_create_blend_state_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.desc.alpha_to_coverage_enable = desc->AlphaToCoverageEnable ? 1u : 0u;
    for (int i = 0; i < 8; i++) {
        p.desc.blend_enable[i] = desc->BlendEnable[i] ? 1u : 0u;
        p.desc.render_target_write_mask[i] = desc->RenderTargetWriteMask[i];
    }
    p.desc.src_blend = desc->SrcBlend;
    p.desc.dest_blend = desc->DestBlend;
    p.desc.blend_op = desc->BlendOp;
    p.desc.src_blend_alpha = desc->SrcBlendAlpha;
    p.desc.dest_blend_alpha = desc->DestBlendAlpha;
    p.desc.blend_op_alpha = desc->BlendOpAlpha;

    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_BLEND_STATE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_state) return hr;
    if (!ppState) { release_raw_handle10(p.out_state); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_blend10_vtbl, UMESHU_DXVK_KIND_D3D10_BLEND_STATE, p.out_state, self);
    if (!o) { release_raw_handle10(p.out_state); return E_OUTOFMEMORY; }
    o->blend_desc = *desc;
    o->blend1_desc.AlphaToCoverageEnable = desc->AlphaToCoverageEnable;
    o->blend1_desc.IndependentBlendEnable = FALSE;
    for (int i = 0; i < 8; i++) {
        o->blend1_desc.RenderTarget[i].BlendEnable = desc->BlendEnable[i];
        o->blend1_desc.RenderTarget[i].SrcBlend = desc->SrcBlend;
        o->blend1_desc.RenderTarget[i].DestBlend = desc->DestBlend;
        o->blend1_desc.RenderTarget[i].BlendOp = desc->BlendOp;
        o->blend1_desc.RenderTarget[i].SrcBlendAlpha = desc->SrcBlendAlpha;
        o->blend1_desc.RenderTarget[i].DestBlendAlpha = desc->DestBlendAlpha;
        o->blend1_desc.RenderTarget[i].BlendOpAlpha = desc->BlendOpAlpha;
        o->blend1_desc.RenderTarget[i].RenderTargetWriteMask = desc->RenderTargetWriteMask[i];
    }
    *ppState = (UmeshuID3D10BlendState*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_blend1(
    UmeshuID3D10Device1* self, const UMESHU_D3D10_BLEND_DESC1* desc, UmeshuID3D10BlendState1** ppState)
{
    if (!desc) return E_INVALIDARG;
    if (ppState) *ppState = NULL;
    umeshu_d3d10_create_blend_state1_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.desc.alpha_to_coverage_enable = desc->AlphaToCoverageEnable ? 1u : 0u;
    p.desc.independent_blend_enable = desc->IndependentBlendEnable ? 1u : 0u;
    for (int i = 0; i < 8; i++) {
        p.desc.render_target[i].blend_enable = desc->RenderTarget[i].BlendEnable ? 1u : 0u;
        p.desc.render_target[i].src_blend = desc->RenderTarget[i].SrcBlend;
        p.desc.render_target[i].dest_blend = desc->RenderTarget[i].DestBlend;
        p.desc.render_target[i].blend_op = desc->RenderTarget[i].BlendOp;
        p.desc.render_target[i].src_blend_alpha = desc->RenderTarget[i].SrcBlendAlpha;
        p.desc.render_target[i].dest_blend_alpha = desc->RenderTarget[i].DestBlendAlpha;
        p.desc.render_target[i].blend_op_alpha = desc->RenderTarget[i].BlendOpAlpha;
        p.desc.render_target[i].render_target_write_mask = desc->RenderTarget[i].RenderTargetWriteMask;
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_BLEND_STATE1, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_state) return hr;
    if (!ppState) { release_raw_handle10(p.out_state); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_blend10_vtbl, UMESHU_DXVK_KIND_D3D10_BLEND_STATE, p.out_state, self);
    if (!o) { release_raw_handle10(p.out_state); return E_OUTOFMEMORY; }
    o->blend1_desc = *desc;
    o->blend_desc.AlphaToCoverageEnable = desc->AlphaToCoverageEnable;
    o->blend_desc.SrcBlend = desc->RenderTarget[0].SrcBlend;
    o->blend_desc.DestBlend = desc->RenderTarget[0].DestBlend;
    o->blend_desc.BlendOp = desc->RenderTarget[0].BlendOp;
    o->blend_desc.SrcBlendAlpha = desc->RenderTarget[0].SrcBlendAlpha;
    o->blend_desc.DestBlendAlpha = desc->RenderTarget[0].DestBlendAlpha;
    o->blend_desc.BlendOpAlpha = desc->RenderTarget[0].BlendOpAlpha;
    for (int i = 0; i < 8; i++) {
        o->blend_desc.BlendEnable[i] = desc->RenderTarget[i].BlendEnable;
        o->blend_desc.RenderTargetWriteMask[i] = desc->RenderTarget[i].RenderTargetWriteMask;
    }
    *ppState = (UmeshuID3D10BlendState1*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_depth(
    UmeshuID3D10Device1* self, const UMESHU_D3D10_DEPTH_STENCIL_DESC* desc, UmeshuID3D10DepthStencilState** ppState)
{
    if (!desc) return E_INVALIDARG;
    if (ppState) *ppState = NULL;
    umeshu_d3d10_create_depth_state_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.desc.depth_enable = desc->DepthEnable ? 1u : 0u;
    p.desc.depth_write_mask = desc->DepthWriteMask;
    p.desc.depth_func = desc->DepthFunc;
    p.desc.stencil_enable = desc->StencilEnable ? 1u : 0u;
    p.desc.stencil_read_mask = desc->StencilReadMask;
    p.desc.stencil_write_mask = desc->StencilWriteMask;
    p.desc.front_face.stencil_fail_op = desc->FrontFace.StencilFailOp;
    p.desc.front_face.stencil_depth_fail_op = desc->FrontFace.StencilDepthFailOp;
    p.desc.front_face.stencil_pass_op = desc->FrontFace.StencilPassOp;
    p.desc.front_face.stencil_func = desc->FrontFace.StencilFunc;
    p.desc.back_face.stencil_fail_op = desc->BackFace.StencilFailOp;
    p.desc.back_face.stencil_depth_fail_op = desc->BackFace.StencilDepthFailOp;
    p.desc.back_face.stencil_pass_op = desc->BackFace.StencilPassOp;
    p.desc.back_face.stencil_func = desc->BackFace.StencilFunc;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_DEPTH_STATE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_state) return hr;
    if (!ppState) { release_raw_handle10(p.out_state); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_depth10_vtbl, UMESHU_DXVK_KIND_D3D10_DEPTH_STATE, p.out_state, self);
    if (!o) { release_raw_handle10(p.out_state); return E_OUTOFMEMORY; }
    o->depth_desc = *desc;
    *ppState = (UmeshuID3D10DepthStencilState*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_raster(
    UmeshuID3D10Device1* self, const UMESHU_D3D10_RASTERIZER_DESC* desc, UmeshuID3D10RasterizerState** ppState)
{
    if (!desc) return E_INVALIDARG;
    if (ppState) *ppState = NULL;
    umeshu_d3d10_create_raster_state_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.desc.fill_mode = desc->FillMode;
    p.desc.cull_mode = desc->CullMode;
    p.desc.front_counter_clockwise = desc->FrontCounterClockwise ? 1u : 0u;
    p.desc.depth_bias = desc->DepthBias;
    p.desc.depth_bias_clamp = desc->DepthBiasClamp;
    p.desc.slope_scaled_depth_bias = desc->SlopeScaledDepthBias;
    p.desc.depth_clip_enable = desc->DepthClipEnable ? 1u : 0u;
    p.desc.scissor_enable = desc->ScissorEnable ? 1u : 0u;
    p.desc.multisample_enable = desc->MultisampleEnable ? 1u : 0u;
    p.desc.antialiased_line_enable = desc->AntialiasedLineEnable ? 1u : 0u;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_RASTER_STATE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_state) return hr;
    if (!ppState) { release_raw_handle10(p.out_state); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_raster10_vtbl, UMESHU_DXVK_KIND_D3D10_RASTER_STATE, p.out_state, self);
    if (!o) { release_raw_handle10(p.out_state); return E_OUTOFMEMORY; }
    o->raster_desc = *desc;
    *ppState = (UmeshuID3D10RasterizerState*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_sampler(
    UmeshuID3D10Device1* self, const UMESHU_D3D10_SAMPLER_DESC* desc, UmeshuID3D10SamplerState** ppState)
{
    if (!desc) return E_INVALIDARG;
    if (ppState) *ppState = NULL;
    umeshu_d3d10_create_sampler_state_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.desc.filter = desc->Filter;
    p.desc.address_u = desc->AddressU;
    p.desc.address_v = desc->AddressV;
    p.desc.address_w = desc->AddressW;
    p.desc.mip_lod_bias = desc->MipLODBias;
    p.desc.max_anisotropy = desc->MaxAnisotropy;
    p.desc.comparison_func = desc->ComparisonFunc;
    memcpy(p.desc.border_color, desc->BorderColor, sizeof(p.desc.border_color));
    p.desc.min_lod = desc->MinLOD;
    p.desc.max_lod = desc->MaxLOD;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_SAMPLER_STATE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_state) return hr;
    if (!ppState) { release_raw_handle10(p.out_state); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_sampler10_vtbl, UMESHU_DXVK_KIND_D3D10_SAMPLER_STATE, p.out_state, self);
    if (!o) { release_raw_handle10(p.out_state); return E_OUTOFMEMORY; }
    o->sampler_desc = *desc;
    *ppState = (UmeshuID3D10SamplerState*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_query(
    UmeshuID3D10Device1* self, const UMESHU_D3D10_QUERY_DESC* desc, UmeshuID3D10Query** ppQuery)
{
    if (!desc) return E_INVALIDARG;
    if (ppQuery) *ppQuery = NULL;
    umeshu_d3d10_create_query_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.desc.query_type = desc->Query;
    p.desc.misc_flags = desc->MiscFlags;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CREATE_QUERY, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_query) return hr;
    if (!ppQuery) { release_raw_handle10(p.out_query); return S_FALSE; }
    ProxyD3d10Object* o = alloc_d3d10_obj(&g_query10_vtbl, UMESHU_DXVK_KIND_D3D10_QUERY, p.out_query, self);
    if (!o) { release_raw_handle10(p.out_query); return E_OUTOFMEMORY; }
    o->query_desc = *desc;
    *ppQuery = (UmeshuID3D10Query*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev10_create_pred_stub(UmeshuID3D10Device1* s, const UMESHU_D3D10_QUERY_DESC* d, void** o) { (void)s;(void)d; if (o) *o = NULL; return E_NOTIMPL; }
static HRESULT UMESHU_STDCALL dev10_create_ctr_stub(UmeshuID3D10Device1* s, const void* d, void** o) { (void)s;(void)d; if (o) *o = NULL; return E_NOTIMPL; }

/* Slots 90..100 */
static HRESULT UMESHU_STDCALL dev10_check_format(UmeshuID3D10Device1* self, UINT fmt, UINT* support) {
    if (!support) return E_POINTER;
    umeshu_d3d10_device_query_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d10Object*)self)->base.handle;
    p.input_value = fmt;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_DEVICE_CHECK_FORMAT_SUPPORT, &p, (uint32_t)sizeof(p));
    *support = p.output_value;
    return hr;
}
static HRESULT UMESHU_STDCALL dev10_check_msaa(UmeshuID3D10Device1* s, UINT f, UINT sc, UINT* q) { (void)s;(void)f; if (q) *q = (sc == 1 ? 1u : 0u); return S_OK; }
static void    UMESHU_STDCALL dev10_check_ctr_info(UmeshuID3D10Device1* s, void* i) { (void)s;(void)i; }
static HRESULT UMESHU_STDCALL dev10_check_ctr(UmeshuID3D10Device1* s, const void* a, void* b, void* c, char* d, UINT* e, char* f, UINT* g, char* h, UINT* i) {
    (void)s;(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g;(void)h;(void)i; return E_NOTIMPL;
}
static UINT    UMESHU_STDCALL dev10_get_creation_flags(UmeshuID3D10Device1* self) { return ((ProxyD3d10Object*)self)->flags; }
static HRESULT UMESHU_STDCALL dev10_open_shared_stub(UmeshuID3D10Device1* s, HANDLE h, UmeshuRefIID r, void** o) { (void)s;(void)h;(void)r; if (o) *o = NULL; return E_NOTIMPL; }
static void    UMESHU_STDCALL dev10_set_text_filter(UmeshuID3D10Device1* self, UINT w, UINT h) {
    ProxyD3d10Object* o = (ProxyD3d10Object*)self;
    o->text_filter_width = w;
    o->text_filter_height = h;
}
static void    UMESHU_STDCALL dev10_get_text_filter(UmeshuID3D10Device1* self, UINT* w, UINT* h) {
    ProxyD3d10Object* o = (ProxyD3d10Object*)self;
    if (w) *w = o->text_filter_width;
    if (h) *h = o->text_filter_height;
}
static UINT    UMESHU_STDCALL dev10_get_feature_level(UmeshuID3D10Device1* self) {
    return ((ProxyD3d10Object*)self)->feature_level;
}

static const UmeshuID3D10Device1Vtbl g_device10_vtbl = {
    /* 0..2 */
    dev10_qi,
    (ULONG (UMESHU_STDCALL *)(UmeshuID3D10Device1*))common10_addref,
    (ULONG (UMESHU_STDCALL *)(UmeshuID3D10Device1*))common10_release,
    /* 3..38 */
    dev10_vs_set_cb, dev10_ps_set_srvs, dev10_ps_set_shader, dev10_ps_set_samplers,
    dev10_vs_set_shader, dev10_draw_indexed, dev10_draw, dev10_ps_set_cb,
    dev10_ia_set_layout, dev10_ia_set_vbs, dev10_ia_set_ib, dev10_draw_idx_inst,
    dev10_draw_inst, dev10_gs_set_cb, dev10_gs_set_shader, dev10_ia_set_topology,
    dev10_noop_set_srvs, dev10_noop_set_smp, dev10_noop_pred, dev10_noop_set_srvs,
    dev10_noop_set_smp, dev10_om_set_rtvs, dev10_om_set_blend, dev10_om_set_depth,
    dev10_noop_so, dev10_noop_auto, dev10_rs_set_state, dev10_rs_set_viewports,
    dev10_rs_set_scissors, dev10_copy_region, dev10_copy_resource, dev10_update_subresource,
    dev10_clear_rtv, dev10_clear_dsv, dev10_generate_mips, dev10_resolve_subresource,
    /* 39..62 */
    dev10_get_bufs_stub, dev10_get_srvs_stub, dev10_get_ps_stub, dev10_get_smp_stub,
    dev10_get_vs_stub, dev10_get_bufs_stub, dev10_get_il_stub, dev10_get_vbs_stub,
    dev10_get_ib_stub, dev10_get_bufs_stub, dev10_get_gs_stub, dev10_get_topo_stub,
    dev10_get_srvs_stub, dev10_get_smp_stub, dev10_get_pred_stub, dev10_get_srvs_stub,
    dev10_get_smp_stub, dev10_get_rtvs_stub, dev10_get_blend_stub, dev10_get_depth_stub,
    dev10_get_so_stub, dev10_get_rs_stub, dev10_get_vps_stub, dev10_get_sc_stub,
    /* 63..70 */
    dev10_get_removed_reason, dev10_set_exc_mode, dev10_get_exc_mode,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Device1*, UmeshuRefIID, UINT*, void*))child10_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Device1*, UmeshuRefIID, UINT, const void*))child10_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D10Device1*, UmeshuRefIID, const void*))child10_set_privi,
    dev10_clear_state, dev10_flush,
    /* 71..89 */
    dev10_create_buffer, dev10_create_tex1d, dev10_create_tex2d, dev10_create_tex3d,
    dev10_create_srv, dev10_create_rtv, dev10_create_dsv, dev10_create_input_layout,
    dev10_create_vs, dev10_create_gs, dev10_create_gs_so_stub, dev10_create_ps,
    dev10_create_blend, dev10_create_depth, dev10_create_raster, dev10_create_sampler,
    dev10_create_query, dev10_create_pred_stub, dev10_create_ctr_stub,
    /* 90..97 */
    dev10_check_format, dev10_check_msaa, dev10_check_ctr_info, dev10_check_ctr,
    dev10_get_creation_flags, dev10_open_shared_stub, dev10_set_text_filter, dev10_get_text_filter,
    /* 98..100: ID3D10Device1 */
    dev10_create_srv1, dev10_create_blend1, dev10_get_feature_level,
};

/* ---------- d3d10core.dll public exports ---------- */

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL D3D10CoreCreateDevice(
    UmeshuIDXGIFactory1* pFactory,
    UmeshuIDXGIAdapter1* pAdapter,
    UINT flags,
    UINT featureLevel,
    UmeshuID3D10Device** ppDevice)
{
    if (!ppDevice) return E_INVALIDARG;
    *ppDevice = NULL;

#if defined(UMESHU_DXVK_HOST_TEST)
    umeshu_register_d3d10_tex2d_wrapper(umeshu_wrap_d3d10_texture2d);
#endif

    umeshu_d3d10_create_device_params_t p;
    memset(&p, 0, sizeof(p));
    p.factory = umeshu_proxy_get_handle(pFactory, UMESHU_DXVK_KIND_DXGI_FACTORY);
    p.adapter = umeshu_proxy_get_handle(pAdapter, UMESHU_DXVK_KIND_DXGI_ADAPTER);
    p.flags = flags;
    p.feature_level = featureLevel ? featureLevel : UMESHU_D3D10_FEATURE_LEVEL_10_0;

    HRESULT hr = umeshu_proxy_call(UMESHU_DXVK_OP_D3D10_CREATE_DEVICE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_device) return hr;

    ProxyD3d10Object* dev = alloc_d3d10_obj(&g_device10_vtbl, UMESHU_DXVK_KIND_D3D10_DEVICE, p.out_device, NULL);
    if (!dev) {
        release_raw_handle10(p.out_device);
        return E_OUTOFMEMORY;
    }
    dev->flags = flags;
    dev->feature_level = p.out_feature_level ? p.out_feature_level : p.feature_level;
    dev->text_filter_width = 1;
    dev->text_filter_height = 1;
    *ppDevice = (UmeshuID3D10Device*)dev;
    return S_OK;
}

UMESHU_DLL_EXPORT uint64_t UMESHU_STDCALL D3D10CoreGetVersion(void) {
    return 0xa000100041770ull;
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL D3D10CoreRegisterLayers(void) {
    return E_NOTIMPL;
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
