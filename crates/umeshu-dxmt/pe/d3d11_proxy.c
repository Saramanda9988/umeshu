#include "proxy_common.h"

#include <stdlib.h>
#include <string.h>

typedef struct ProxyD3d11ContextState {
    UmeshuID3D11RenderTargetView* rtvs[8];
    UmeshuID3D11DepthStencilView* dsv;
    UmeshuID3D11UnorderedAccessView* uavs[8];
    UMESHU_D3D11_VIEWPORT viewports[16];
    UINT num_viewports;
    RECT scissors[16];
    UINT num_scissors;
} ProxyD3d11ContextState;

typedef struct ProxyD3d11Object {
    UmeshuProxyBase base;
    const UmeshuIDXGIDevice1Vtbl* dxgi_device_vtbl;
    const UmeshuID3D11MultithreadVtbl* multithread_vtbl;
    const UmeshuIDXGIResourceVtbl* dxgi_resource_vtbl;
    const UmeshuIDXGISurface1Vtbl* surface_vtbl;
    UmeshuID3D11DeviceContext* surface_map_context;
    struct ProxyD3d11Object* active_state;
    UmeshuID3D11Resource* owner_resource; /* optional refcounted resource for RTV/DSV/SRV/UAV */
    ProxyD3d11ContextState* ctx_state;    /* optional guest-tracked OM/RS state for DeviceContext */
    UINT flags;
    UINT feature_level;
    UINT context_type;
    INT  gpu_thread_priority;
    UINT max_frame_latency;
    BOOL mt_protected;
    UMESHU_D3D11_BUFFER_DESC buf_desc;
    UMESHU_D3D11_TEXTURE1D_DESC tex1d_desc;
    UMESHU_D3D11_TEXTURE2D_DESC tex2d_desc;
    UMESHU_D3D11_TEXTURE3D_DESC tex3d_desc;
    UMESHU_D3D11_RENDER_TARGET_VIEW_DESC rtv_desc;
    UMESHU_D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc;
    UMESHU_D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc;
    UMESHU_D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc;
    UMESHU_D3D11_RASTERIZER_DESC raster_desc;
    UMESHU_D3D11_BLEND_DESC blend_desc;
    UMESHU_D3D11_DEPTH_STENCIL_DESC depth_desc;
    UMESHU_D3D11_SAMPLER_DESC sampler_desc;
    UMESHU_D3D11_QUERY_DESC query_desc;
    UINT eviction_priority;
} ProxyD3d11Object;

static const UmeshuID3D11Device1Vtbl              g_device_vtbl;
static const UmeshuIDXGISurface1Vtbl             g_surface_vtbl;
static void UMESHU_STDCALL tex2d_get_desc(UmeshuID3D11Texture2D*, UMESHU_D3D11_TEXTURE2D_DESC*);
static HRESULT UMESHU_STDCALL surface_unmap(UmeshuIDXGISurface1*);
static const UmeshuIDXGIDevice1Vtbl              g_dxgi_device_vtbl;
static const UmeshuID3D11MultithreadVtbl         g_multithread_vtbl;
static const UmeshuIDXGIResourceVtbl             g_dxgi_resource_vtbl;
static const UmeshuID3D11DeviceContext1Vtbl       g_context_vtbl;
static const UmeshuID3D11BufferVtbl              g_buffer_vtbl;
static const UmeshuID3D11Texture1DVtbl           g_texture1d_vtbl;
static const UmeshuID3D11Texture2DVtbl           g_texture2d_vtbl;
static const UmeshuID3D11Texture3DVtbl           g_texture3d_vtbl;
static const UmeshuID3D11RenderTargetViewVtbl    g_rtv_vtbl;
static const UmeshuID3D11DepthStencilViewVtbl    g_dsv_vtbl;
static const UmeshuID3D11ShaderResourceViewVtbl  g_srv_vtbl;
static const UmeshuID3D11UnorderedAccessViewVtbl g_uav_vtbl;
static const UmeshuID3D11DeviceChildVtbl         g_child_vtbl;
static const UmeshuID3D11RasterizerStateVtbl     g_raster_vtbl;
static const UmeshuID3D11BlendStateVtbl          g_blend_vtbl;
static const UmeshuID3D11DepthStencilStateVtbl   g_depth_vtbl;
static const UmeshuID3D11SamplerStateVtbl        g_sampler_vtbl;
static const UmeshuID3D11QueryVtbl               g_query_vtbl;
static const UmeshuID3D11CommandListVtbl         g_cmdlist_vtbl;

static UmeshuIDXGISwapChain* wrap_swapchain_cross_dll(umeshu_dxmt_handle_t handle, UmeshuID3D11Device* dev) {
#if defined(_WIN32) && !defined(UMESHU_DXMT_HOST_TEST)
    typedef UmeshuIDXGISwapChain* (__cdecl *pfn_wrap_t)(umeshu_dxmt_handle_t, UmeshuID3D11Device*);
    HMODULE mod = GetModuleHandleA("dxgi.dll");
    if (!mod) mod = LoadLibraryA("dxgi.dll");
    if (!mod) return NULL;
    pfn_wrap_t fn = (pfn_wrap_t)(void*)GetProcAddress(mod, "umeshu_wrap_dxgi_swapchain");
    return fn ? fn(handle, dev) : NULL;
#else
    return umeshu_wrap_dxgi_swapchain(handle, dev);
#endif
}

static UmeshuIDXGIAdapter1* wrap_adapter_cross_dll(umeshu_dxmt_handle_t handle) {
#if defined(_WIN32) && !defined(UMESHU_DXMT_HOST_TEST)
    typedef UmeshuIDXGIAdapter1* (__cdecl *pfn_wrap_t)(umeshu_dxmt_handle_t);
    HMODULE mod = GetModuleHandleA("dxgi.dll");
    if (!mod) mod = LoadLibraryA("dxgi.dll");
    if (!mod) return NULL;
    pfn_wrap_t fn = (pfn_wrap_t)(void*)GetProcAddress(mod, "umeshu_wrap_dxgi_adapter");
    return fn ? fn(handle) : NULL;
#else
    return umeshu_wrap_dxgi_adapter(handle);
#endif
}

static ProxyD3d11Object* alloc_d3d11_obj(
    const void* vtbl, uint32_t kind, umeshu_dxmt_handle_t handle, UmeshuID3D11Device* owner)
{
    ProxyD3d11Object* obj = (ProxyD3d11Object*)calloc(1, sizeof(ProxyD3d11Object));
    if (!obj) return NULL;
    obj->base.lpVtbl = vtbl;
    obj->base.magic = UMESHU_PROXY_MAGIC;
    obj->base.kind = kind;
    obj->base.refcount = 1;
    obj->base.handle = handle;
    obj->base.owner_device = owner;
    obj->surface_vtbl = &g_surface_vtbl;
    obj->dxgi_device_vtbl = &g_dxgi_device_vtbl;
    obj->multithread_vtbl = &g_multithread_vtbl;
    obj->dxgi_resource_vtbl = &g_dxgi_resource_vtbl;
    obj->max_frame_latency = 3u;
    if (kind == UMESHU_DXMT_KIND_D3D11_CONTEXT || kind == UMESHU_DXMT_KIND_D3D11_CONTEXT_STATE) {
        obj->ctx_state = (ProxyD3d11ContextState*)calloc(1, sizeof(ProxyD3d11ContextState));
        if (!obj->ctx_state) {
            free(obj);
            return NULL;
        }
    }
    if (owner) owner->lpVtbl->AddRef(owner);
    return obj;
}

static void ctx_state_clear_bound(ProxyD3d11ContextState* st) {
    if (!st) return;
    UmeshuID3D11RenderTargetView* old_rtvs[8];
    UmeshuID3D11DepthStencilView* old_dsv = st->dsv;
    UmeshuID3D11UnorderedAccessView* old_uavs[8];
    memcpy(old_rtvs, st->rtvs, sizeof(old_rtvs));
    memcpy(old_uavs, st->uavs, sizeof(old_uavs));
    memset(st->rtvs, 0, sizeof(st->rtvs));
    st->dsv = NULL;
    memset(st->uavs, 0, sizeof(st->uavs));
    st->num_viewports = 0;
    st->num_scissors = 0;
    for (int i = 0; i < 8; i++) {
        if (old_rtvs[i]) old_rtvs[i]->lpVtbl->Release(old_rtvs[i]);
        if (old_uavs[i]) old_uavs[i]->lpVtbl->Release(old_uavs[i]);
    }
    if (old_dsv) old_dsv->lpVtbl->Release(old_dsv);
}

static void ctx_state_set_rtvs_and_dsv(
    ProxyD3d11ContextState* st, UINT numViews,
    UmeshuID3D11RenderTargetView* const* ppRTVs, UmeshuID3D11DepthStencilView* pDSV)
{
    if (!st) return;
    UmeshuID3D11RenderTargetView* new_rtvs[8];
    memset(new_rtvs, 0, sizeof(new_rtvs));
    UINT count = numViews > 8u ? 8u : numViews;
    for (UINT i = 0; i < count; i++) {
        new_rtvs[i] = ppRTVs ? ppRTVs[i] : NULL;
        if (new_rtvs[i]) new_rtvs[i]->lpVtbl->AddRef(new_rtvs[i]);
    }
    if (pDSV) pDSV->lpVtbl->AddRef(pDSV);

    UmeshuID3D11RenderTargetView* old_rtvs[8];
    UmeshuID3D11DepthStencilView* old_dsv = st->dsv;
    memcpy(old_rtvs, st->rtvs, sizeof(old_rtvs));
    memcpy(st->rtvs, new_rtvs, sizeof(st->rtvs));
    st->dsv = pDSV;

    for (int i = 0; i < 8; i++) {
        if (old_rtvs[i]) old_rtvs[i]->lpVtbl->Release(old_rtvs[i]);
    }
    if (old_dsv) old_dsv->lpVtbl->Release(old_dsv);
}

static void ctx_state_set_uavs(
    ProxyD3d11ContextState* st, UINT startSlot, UINT numUAVs, void* const* ppUAVs)
{
    if (!st) return;
    UmeshuID3D11UnorderedAccessView* new_uavs[8];
    memset(new_uavs, 0, sizeof(new_uavs));
    if (ppUAVs && startSlot < 8u) {
        UINT limit = numUAVs > (8u - startSlot) ? (8u - startSlot) : numUAVs;
        for (UINT i = 0; i < limit; i++) {
            UmeshuID3D11UnorderedAccessView* u = (UmeshuID3D11UnorderedAccessView*)ppUAVs[i];
            new_uavs[startSlot + i] = u;
            if (u) u->lpVtbl->AddRef(u);
        }
    }
    UmeshuID3D11UnorderedAccessView* old_uavs[8];
    memcpy(old_uavs, st->uavs, sizeof(old_uavs));
    memcpy(st->uavs, new_uavs, sizeof(st->uavs));
    for (int i = 0; i < 8; i++) {
        if (old_uavs[i]) old_uavs[i]->lpVtbl->Release(old_uavs[i]);
    }
}

static void release_raw_handle(umeshu_dxmt_handle_t h) {
    if (!h) return;
    umeshu_dxmt_ref_params_t p;
    memset(&p, 0, sizeof(p));
    p.handle = h;
    umeshu_proxy_call(UMESHU_DXMT_OP_RELEASE, &p, (uint32_t)sizeof(p));
}

/* ---------- Common IUnknown + ID3D11DeviceChild helpers ---------- */

static ULONG UMESHU_STDCALL common_addref(void* self) {
    ProxyD3d11Object* o = self;
    UmeshuIUnknown* outer = o->base.owner_device;
    if (o->base.lpVtbl == &g_device_vtbl && outer) return outer->lpVtbl->AddRef(outer);
    return (ULONG)umeshu_proxy_inc_ref(&o->base.refcount);
}

static ULONG UMESHU_STDCALL common_release(void* self) {
    ProxyD3d11Object* o = (ProxyD3d11Object*)self;
    UmeshuIUnknown* owner = o->base.owner_device;
    if (o->base.lpVtbl == &g_device_vtbl && owner) return owner->lpVtbl->Release(owner);
    int32_t next = umeshu_proxy_dec_ref(&o->base.refcount);
    if (next == 0) {
        if (o->active_state) common_release(o->active_state);
        if (o->surface_map_context) surface_unmap((UmeshuIDXGISurface1*)&o->surface_vtbl);
        UmeshuID3D11Resource* res = o->owner_resource;
        ProxyD3d11ContextState* st = o->ctx_state;
        o->owner_resource = NULL;
        o->ctx_state = NULL;
        if (o->base.handle != UMESHU_DXMT_HANDLE_INVALID) {
            umeshu_bounce_release_for_resource(o->base.handle);
            release_raw_handle(o->base.handle);
            o->base.handle = UMESHU_DXMT_HANDLE_INVALID;
        }
        o->base.magic = 0;
        umeshu_dc_destroy(&o->base.dc);
        free(o);
        if (st) {
            ctx_state_clear_bound(st);
            free(st);
        }
        if (res) res->lpVtbl->Release(res);
        if (owner) owner->lpVtbl->Release(owner);
    }
    return next > 0 ? (ULONG)next : 0u;
}

static void UMESHU_STDCALL child_get_device(void* self, UmeshuID3D11Device** ppDevice) {
    if (!ppDevice) return;
    UmeshuID3D11Device* dev = (UmeshuID3D11Device*)((ProxyD3d11Object*)self)->base.owner_device;
    *ppDevice = dev;
    if (dev) dev->lpVtbl->AddRef(dev);
}

static HRESULT UMESHU_STDCALL child_get_priv(void* s, UmeshuRefIID g, UINT* sz, void* d) {
    (void)s; (void)g; (void)sz; (void)d; return DXGI_ERROR_NOT_FOUND;
}
static HRESULT UMESHU_STDCALL child_set_priv(void* s, UmeshuRefIID g, UINT sz, const void* d) {
    (void)s; (void)g; (void)sz; (void)d; return S_OK;
}
static HRESULT UMESHU_STDCALL child_set_privi(void* s, UmeshuRefIID g, const void* d) {
    (void)s; (void)g; (void)d; return S_OK;
}

static HRESULT UMESHU_STDCALL child_qi(void* self, UmeshuRefIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    ProxyD3d11Object* o = (ProxyD3d11Object*)self;
    int match = umeshu_guid_eq(riid, &UMESHU_IID_IUnknown) ||
                umeshu_guid_eq(riid, &UMESHU_IID_ID3D11DeviceChild);
    switch (o->base.kind) {
        case UMESHU_DXMT_KIND_D3D11_BUFFER:
            if (umeshu_guid_eq(riid, &UMESHU_IID_IDXGIObject) ||
                umeshu_guid_eq(riid, &UMESHU_IID_IDXGIDeviceSubObject) ||
                umeshu_guid_eq(riid, &UMESHU_IID_IDXGIResource)) {
                *ppv = &o->dxgi_resource_vtbl;
                common_addref(o);
                return S_OK;
            }
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Resource) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Buffer);
            break;
        case UMESHU_DXMT_KIND_D3D11_TEXTURE1D:
            if (umeshu_guid_eq(riid, &UMESHU_IID_IDXGIObject) ||
                umeshu_guid_eq(riid, &UMESHU_IID_IDXGIDeviceSubObject) ||
                umeshu_guid_eq(riid, &UMESHU_IID_IDXGIResource)) {
                *ppv = &o->dxgi_resource_vtbl;
                common_addref(o);
                return S_OK;
            }
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Resource) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Texture1D);
            break;
        case UMESHU_DXMT_KIND_D3D11_TEXTURE2D:
            if (umeshu_guid_eq(riid, &UMESHU_IID_IDXGISurface) || umeshu_guid_eq(riid, &UMESHU_IID_IDXGISurface1)) {
                UMESHU_D3D11_TEXTURE2D_DESC desc;
                tex2d_get_desc(self, &desc);
                if (desc.ArraySize != 1 || desc.MipLevels != 1) return E_NOINTERFACE;
                *ppv = &o->surface_vtbl;
                common_addref(o);
                return S_OK;
            }
            if (umeshu_guid_eq(riid, &UMESHU_IID_IDXGIObject) ||
                umeshu_guid_eq(riid, &UMESHU_IID_IDXGIDeviceSubObject) ||
                umeshu_guid_eq(riid, &UMESHU_IID_IDXGIResource)) {
                *ppv = &o->dxgi_resource_vtbl;
                common_addref(o);
                return S_OK;
            }
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Resource) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Texture2D);
            break;
        case UMESHU_DXMT_KIND_D3D11_TEXTURE3D:
            if (umeshu_guid_eq(riid, &UMESHU_IID_IDXGIObject) ||
                umeshu_guid_eq(riid, &UMESHU_IID_IDXGIDeviceSubObject) ||
                umeshu_guid_eq(riid, &UMESHU_IID_IDXGIResource)) {
                *ppv = &o->dxgi_resource_vtbl;
                common_addref(o);
                return S_OK;
            }
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Resource) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Texture3D);
            break;
        case UMESHU_DXMT_KIND_D3D11_RTV:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11View) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11RenderTargetView);
            break;
        case UMESHU_DXMT_KIND_D3D11_DSV:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11View) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11DepthStencilView);
            break;
        case UMESHU_DXMT_KIND_D3D11_SRV:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11View) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11ShaderResourceView);
            break;
        case UMESHU_DXMT_KIND_D3D11_UAV:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11View) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11UnorderedAccessView);
            break;
        case UMESHU_DXMT_KIND_D3D11_VERTEX_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11VertexShader);
            break;
        case UMESHU_DXMT_KIND_D3D11_GEOM_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11GeometryShader);
            break;
        case UMESHU_DXMT_KIND_D3D11_PIXEL_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11PixelShader);
            break;
        case UMESHU_DXMT_KIND_D3D11_HULL_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11HullShader);
            break;
        case UMESHU_DXMT_KIND_D3D11_DOMAIN_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11DomainShader);
            break;
        case UMESHU_DXMT_KIND_D3D11_COMPUTE_SHADER:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11ComputeShader);
            break;
        case UMESHU_DXMT_KIND_D3D11_INPUT_LAYOUT:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11InputLayout);
            break;
        case UMESHU_DXMT_KIND_D3D11_RASTER_STATE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11RasterizerState);
            break;
        case UMESHU_DXMT_KIND_D3D11_BLEND_STATE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11BlendState);
            break;
        case UMESHU_DXMT_KIND_D3D11_DEPTH_STATE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11DepthStencilState);
            break;
        case UMESHU_DXMT_KIND_D3D11_SAMPLER_STATE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11SamplerState);
            break;
        case UMESHU_DXMT_KIND_D3D11_QUERY:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Asynchronous) || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Query);
            break;
        case UMESHU_DXMT_KIND_D3D11_COMMAND_LIST:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11CommandList);
            break;
        case UMESHU_DXMT_KIND_D3D11_CONTEXT_STATE:
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3DDeviceContextState);
            break;
        case UMESHU_DXMT_KIND_D3D11_CONTEXT:
            if (umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Multithread)) {
                *ppv = &o->multithread_vtbl;
                common_addref(o);
                return S_OK;
            }
            match = match || umeshu_guid_eq(riid, &UMESHU_IID_ID3D11DeviceContext) ||
                    umeshu_guid_eq(riid, &UMESHU_IID_ID3D11DeviceContext1);
            break;
        default:
            break;
    }
    if (!match) return E_NOINTERFACE;
    *ppv = self;
    common_addref(self);
    return S_OK;
}

/* ---------- Resource / View / State / Query methods ---------- */

static void UMESHU_STDCALL res_get_type(void* self, UINT* dim) {
    if (!dim) return;
    ProxyD3d11Object* o = (ProxyD3d11Object*)self;
    switch (o->base.kind) {
        case UMESHU_DXMT_KIND_D3D11_BUFFER:    *dim = UMESHU_D3D11_RESOURCE_DIMENSION_BUFFER; break;
        case UMESHU_DXMT_KIND_D3D11_TEXTURE1D: *dim = UMESHU_D3D11_RESOURCE_DIMENSION_TEXTURE1D; break;
        case UMESHU_DXMT_KIND_D3D11_TEXTURE3D: *dim = UMESHU_D3D11_RESOURCE_DIMENSION_TEXTURE3D; break;
        default:                               *dim = UMESHU_D3D11_RESOURCE_DIMENSION_TEXTURE2D; break;
    }
}
static void UMESHU_STDCALL res_set_evict(void* self, UINT p) { ((ProxyD3d11Object*)self)->eviction_priority = p; }
static UINT UMESHU_STDCALL res_get_evict(void* self) { return ((ProxyD3d11Object*)self)->eviction_priority; }

static void UMESHU_STDCALL buf_get_desc(UmeshuID3D11Buffer* self, UMESHU_D3D11_BUFFER_DESC* pDesc) {
    if (!pDesc) return;
    *pDesc = ((ProxyD3d11Object*)self)->buf_desc;
}

static void UMESHU_STDCALL tex1d_get_desc(UmeshuID3D11Texture1D* self, UMESHU_D3D11_TEXTURE1D_DESC* pDesc) {
    if (!pDesc) return;
    *pDesc = ((ProxyD3d11Object*)self)->tex1d_desc;
}

static void UMESHU_STDCALL tex2d_get_desc(UmeshuID3D11Texture2D* self, UMESHU_D3D11_TEXTURE2D_DESC* pDesc) {
    if (!pDesc) return;
    ProxyD3d11Object* o = (ProxyD3d11Object*)self;
    if (!o->tex2d_desc.Width || !o->tex2d_desc.MipLevels) {
        umeshu_d3d11_resource_info_params_t p;
        memset(&p, 0, sizeof(p));
        p.resource = o->base.handle;
        if (SUCCEEDED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_RESOURCE_GET_INFO, &p, (uint32_t)sizeof(p)))) {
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

static void UMESHU_STDCALL tex3d_get_desc(UmeshuID3D11Texture3D* self, UMESHU_D3D11_TEXTURE3D_DESC* pDesc) {
    if (!pDesc) return;
    *pDesc = ((ProxyD3d11Object*)self)->tex3d_desc;
}

static void UMESHU_STDCALL view_get_resource(void* self, UmeshuID3D11Resource** r) {
    if (!r) return;
    UmeshuID3D11Resource* res = ((ProxyD3d11Object*)self)->owner_resource;
    *r = res;
    if (res) res->lpVtbl->AddRef(res);
}
static void UMESHU_STDCALL rtv_get_desc(UmeshuID3D11RenderTargetView* s, UMESHU_D3D11_RENDER_TARGET_VIEW_DESC* d) { if (d) *d = ((ProxyD3d11Object*)s)->rtv_desc; }
static void UMESHU_STDCALL dsv_get_desc(UmeshuID3D11DepthStencilView* s, UMESHU_D3D11_DEPTH_STENCIL_VIEW_DESC* d) { if (d) *d = ((ProxyD3d11Object*)s)->dsv_desc; }
static void UMESHU_STDCALL srv_get_desc(UmeshuID3D11ShaderResourceView* s, UMESHU_D3D11_SHADER_RESOURCE_VIEW_DESC* d) { if (d) *d = ((ProxyD3d11Object*)s)->srv_desc; }
static void UMESHU_STDCALL uav_get_desc(UmeshuID3D11UnorderedAccessView* s, UMESHU_D3D11_UNORDERED_ACCESS_VIEW_DESC* d) { if (d) *d = ((ProxyD3d11Object*)s)->uav_desc; }
static void UMESHU_STDCALL raster_get_desc(UmeshuID3D11RasterizerState* s, UMESHU_D3D11_RASTERIZER_DESC* d) { if (d) *d = ((ProxyD3d11Object*)s)->raster_desc; }
static void UMESHU_STDCALL blend_get_desc(UmeshuID3D11BlendState* s, UMESHU_D3D11_BLEND_DESC* d) { if (d) *d = ((ProxyD3d11Object*)s)->blend_desc; }
static void UMESHU_STDCALL depth_get_desc(UmeshuID3D11DepthStencilState* s, UMESHU_D3D11_DEPTH_STENCIL_DESC* d) { if (d) *d = ((ProxyD3d11Object*)s)->depth_desc; }
static void UMESHU_STDCALL sampler_get_desc(UmeshuID3D11SamplerState* s, UMESHU_D3D11_SAMPLER_DESC* d) { if (d) *d = ((ProxyD3d11Object*)s)->sampler_desc; }
static UINT UMESHU_STDCALL query_get_data_size(UmeshuID3D11Query* s) { (void)s; return sizeof(BOOL); }
static void UMESHU_STDCALL query_get_desc(UmeshuID3D11Query* s, UMESHU_D3D11_QUERY_DESC* d) { if (d) *d = ((ProxyD3d11Object*)s)->query_desc; }
static UINT UMESHU_STDCALL cmdlist_get_flags(UmeshuID3D11CommandList* s) { return ((ProxyD3d11Object*)s)->flags; }

static const UmeshuID3D11BufferVtbl g_buffer_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Buffer*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11Buffer*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11Buffer*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Buffer*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Buffer*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Buffer*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Buffer*, UmeshuRefIID, const void*))child_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Buffer*, UINT*))res_get_type,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Buffer*, UINT))res_set_evict,
    (UINT    (UMESHU_STDCALL *)(UmeshuID3D11Buffer*))res_get_evict,
    buf_get_desc,
};

static const UmeshuID3D11Texture1DVtbl g_texture1d_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture1D*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11Texture1D*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11Texture1D*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Texture1D*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture1D*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture1D*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture1D*, UmeshuRefIID, const void*))child_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Texture1D*, UINT*))res_get_type,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Texture1D*, UINT))res_set_evict,
    (UINT    (UMESHU_STDCALL *)(UmeshuID3D11Texture1D*))res_get_evict,
    tex1d_get_desc,
};

static const UmeshuID3D11Texture2DVtbl g_texture2d_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture2D*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11Texture2D*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11Texture2D*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Texture2D*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture2D*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture2D*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture2D*, UmeshuRefIID, const void*))child_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Texture2D*, UINT*))res_get_type,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Texture2D*, UINT))res_set_evict,
    (UINT    (UMESHU_STDCALL *)(UmeshuID3D11Texture2D*))res_get_evict,
    tex2d_get_desc,
};

static const UmeshuID3D11Texture3DVtbl g_texture3d_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture3D*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11Texture3D*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11Texture3D*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Texture3D*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture3D*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture3D*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Texture3D*, UmeshuRefIID, const void*))child_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Texture3D*, UINT*))res_get_type,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Texture3D*, UINT))res_set_evict,
    (UINT    (UMESHU_STDCALL *)(UmeshuID3D11Texture3D*))res_get_evict,
    tex3d_get_desc,
};

static const UmeshuID3D11RenderTargetViewVtbl g_rtv_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11RenderTargetView*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11RenderTargetView*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11RenderTargetView*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11RenderTargetView*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11RenderTargetView*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11RenderTargetView*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11RenderTargetView*, UmeshuRefIID, const void*))child_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11RenderTargetView*, UmeshuID3D11Resource**))view_get_resource,
    rtv_get_desc,
};

static const UmeshuID3D11DepthStencilViewVtbl g_dsv_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilView*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilView*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilView*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilView*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilView*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilView*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilView*, UmeshuRefIID, const void*))child_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilView*, UmeshuID3D11Resource**))view_get_resource,
    dsv_get_desc,
};

static const UmeshuID3D11ShaderResourceViewVtbl g_srv_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11ShaderResourceView*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11ShaderResourceView*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11ShaderResourceView*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11ShaderResourceView*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11ShaderResourceView*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11ShaderResourceView*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11ShaderResourceView*, UmeshuRefIID, const void*))child_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11ShaderResourceView*, UmeshuID3D11Resource**))view_get_resource,
    srv_get_desc,
};

static const UmeshuID3D11UnorderedAccessViewVtbl g_uav_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11UnorderedAccessView*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11UnorderedAccessView*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11UnorderedAccessView*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11UnorderedAccessView*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11UnorderedAccessView*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11UnorderedAccessView*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11UnorderedAccessView*, UmeshuRefIID, const void*))child_set_privi,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11UnorderedAccessView*, UmeshuID3D11Resource**))view_get_resource,
    uav_get_desc,
};

static const UmeshuID3D11DeviceChildVtbl g_child_vtbl = {
    child_qi,
    common_addref,
    common_release,
    child_get_device,
    child_get_priv,
    child_set_priv,
    child_set_privi,
};

static const UmeshuID3D11RasterizerStateVtbl g_raster_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11RasterizerState*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11RasterizerState*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11RasterizerState*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11RasterizerState*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11RasterizerState*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11RasterizerState*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11RasterizerState*, UmeshuRefIID, const void*))child_set_privi,
    raster_get_desc,
};

static const UmeshuID3D11BlendStateVtbl g_blend_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11BlendState*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11BlendState*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11BlendState*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11BlendState*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11BlendState*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11BlendState*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11BlendState*, UmeshuRefIID, const void*))child_set_privi,
    blend_get_desc,
};

static const UmeshuID3D11DepthStencilStateVtbl g_depth_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilState*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilState*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilState*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilState*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilState*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilState*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DepthStencilState*, UmeshuRefIID, const void*))child_set_privi,
    depth_get_desc,
};

static const UmeshuID3D11SamplerStateVtbl g_sampler_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11SamplerState*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11SamplerState*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11SamplerState*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11SamplerState*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11SamplerState*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11SamplerState*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11SamplerState*, UmeshuRefIID, const void*))child_set_privi,
    sampler_get_desc,
};

static const UmeshuID3D11QueryVtbl g_query_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Query*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11Query*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11Query*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11Query*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Query*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Query*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Query*, UmeshuRefIID, const void*))child_set_privi,
    query_get_data_size,
    query_get_desc,
};

static const UmeshuID3D11CommandListVtbl g_cmdlist_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11CommandList*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11CommandList*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11CommandList*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11CommandList*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11CommandList*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11CommandList*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11CommandList*, UmeshuRefIID, const void*))child_set_privi,
    cmdlist_get_flags,
};

UMESHU_DLL_EXPORT UmeshuID3D11Texture2D* umeshu_wrap_d3d11_texture2d(
    umeshu_dxmt_handle_t handle, UmeshuID3D11Device* device)
{
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_texture2d_vtbl, UMESHU_DXMT_KIND_D3D11_TEXTURE2D, handle, device);
    return (UmeshuID3D11Texture2D*)o;
}

/* ---------- ID3D11DeviceContext ---------- */

static void UMESHU_STDCALL ctx_set_slots_common(
    UmeshuID3D11DeviceContext* self, uint32_t opcode, UINT startSlot, UINT count, void* const* objs, uint32_t expected_kind)
{
    if (count == 0 || startSlot >= 128u) return;
    UINT remaining = count;
    if (remaining > 128u - startSlot) {
        remaining = 128u - startSlot;
    }
    const umeshu_dxmt_handle_t ctx_handle = ((ProxyD3d11Object*)self)->base.handle;
    UINT offset = 0;
    while (remaining > 0) {
        const UINT chunk = remaining > 16u ? 16u : remaining;
        umeshu_d3d11_ctx_set_slots_params_t p;
        memset(&p, 0, sizeof(p));
        p.context = ctx_handle;
        p.start_slot = startSlot + offset;
        p.count = chunk;
        for (uint32_t i = 0; i < chunk; i++) {
            p.handles[i] = objs ? umeshu_proxy_get_handle(objs[offset + i], expected_kind) : UMESHU_DXMT_HANDLE_INVALID;
        }
        umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
        offset += chunk;
        remaining -= chunk;
    }
}

static void UMESHU_STDCALL ctx_vs_set_cb(UmeshuID3D11DeviceContext* s, UINT st, UINT n, UmeshuID3D11Buffer* const* b) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_VS_SET_CBUFFERS, st, n, (void* const*)b, UMESHU_DXMT_KIND_D3D11_BUFFER);
}
static void UMESHU_STDCALL ctx_ps_set_srvs(UmeshuID3D11DeviceContext* s, UINT st, UINT n, UmeshuID3D11ShaderResourceView* const* v) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SRVS, st, n, (void* const*)v, UMESHU_DXMT_KIND_D3D11_SRV);
}
static void UMESHU_STDCALL ctx_ps_set_shader(UmeshuID3D11DeviceContext* s, UmeshuID3D11PixelShader* sh, void* const* ci, UINT nci) {
    (void)ci; (void)nci;
    umeshu_d3d11_ctx_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(sh, UMESHU_DXMT_KIND_D3D11_PIXEL_SHADER);
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SHADER, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_ps_set_samplers(UmeshuID3D11DeviceContext* s, UINT st, UINT n, UmeshuID3D11SamplerState* const* smp) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_PS_SET_SAMPLERS, st, n, (void* const*)smp, UMESHU_DXMT_KIND_D3D11_SAMPLER_STATE);
}
static void UMESHU_STDCALL ctx_vs_set_shader(UmeshuID3D11DeviceContext* s, UmeshuID3D11VertexShader* sh, void* const* ci, UINT nci) {
    (void)ci; (void)nci;
    umeshu_d3d11_ctx_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(sh, UMESHU_DXMT_KIND_D3D11_VERTEX_SHADER);
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SHADER, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_draw_indexed(UmeshuID3D11DeviceContext* s, UINT idxCount, UINT startIdx, INT baseVtx) {
    umeshu_d3d11_ctx_draw_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.count = idxCount;
    p.start_location = startIdx;
    p.base_vertex_location = baseVtx;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_draw(UmeshuID3D11DeviceContext* s, UINT vtxCount, UINT startVtx) {
    umeshu_d3d11_ctx_draw_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.count = vtxCount;
    p.start_location = startVtx;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_DRAW, &p, (uint32_t)sizeof(p));
}

static HRESULT map_resource(uint32_t opcode,
    UmeshuID3D11DeviceContext* self,
    UmeshuID3D11Resource* pResource,
    UINT subresource,
    UINT mapType,
    UINT mapFlags,
    UMESHU_D3D11_MAPPED_SUBRESOURCE* pMappedResource)
{
    if (!pResource || !pMappedResource) return E_INVALIDARG;
    memset(pMappedResource, 0, sizeof(*pMappedResource));
    umeshu_dxmt_handle_t res_h = umeshu_proxy_get_handle(pResource, UMESHU_DXMT_KIND_NONE);
    if (!res_h) return E_INVALIDARG;

    /* Pre-size bounce buffer from cached descriptor when available to avoid a round-trip. */
    ProxyD3d11Object* ro = (ProxyD3d11Object*)pResource;
    size_t hint_bytes = 0;
    if (ro->base.kind == UMESHU_DXMT_KIND_D3D11_BUFFER) {
        hint_bytes = ro->buf_desc.ByteWidth;
    } else if (ro->base.kind == UMESHU_DXMT_KIND_D3D11_TEXTURE1D && ro->tex1d_desc.Width) {
        hint_bytes = (size_t)ro->tex1d_desc.Width * 4u;
    } else if (ro->base.kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D && ro->tex2d_desc.Width && ro->tex2d_desc.Height) {
        hint_bytes = (size_t)ro->tex2d_desc.Width * (size_t)ro->tex2d_desc.Height * 4u;
    } else if (ro->base.kind == UMESHU_DXMT_KIND_D3D11_TEXTURE3D && ro->tex3d_desc.Width && ro->tex3d_desc.Height && ro->tex3d_desc.Depth) {
        hint_bytes = (size_t)ro->tex3d_desc.Width * (size_t)ro->tex3d_desc.Height * (size_t)ro->tex3d_desc.Depth * 4u;
    }

    size_t bounce_cap = 0;
    void* bounce_mem = NULL;
    if (hint_bytes > 0) {
        bounce_mem = umeshu_bounce_acquire(res_h, subresource, hint_bytes, &bounce_cap);
    }

    umeshu_d3d11_ctx_map_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)self)->base.handle;
    p.resource = res_h;
    p.subresource = subresource;
    p.map_type = mapType;
    p.map_flags = mapFlags;
    p.force_bounce = (uint32_t)umeshu_bounce_force_enabled();
    p.bounce_ptr = (uint64_t)(uintptr_t)bounce_mem;
    p.bounce_capacity = (uint64_t)bounce_cap;

    HRESULT hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
    if (hr == E_OUTOFMEMORY && p.required_bytes > bounce_cap) {
        if (bounce_mem) {
            umeshu_bounce_unlock(res_h, subresource);
            bounce_mem = NULL;
            bounce_cap = 0;
        }
        if (p.required_bytes > SIZE_MAX) return E_OUTOFMEMORY;
        bounce_mem = umeshu_bounce_acquire(res_h, subresource, (size_t)p.required_bytes, &bounce_cap);
        if (!bounce_mem) return E_OUTOFMEMORY;
        p.bounce_ptr = (uint64_t)(uintptr_t)bounce_mem;
        p.bounce_capacity = (uint64_t)bounce_cap;
        hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
    }
    if (FAILED(hr)) {
        if (bounce_mem) umeshu_bounce_unlock(res_h, subresource);
        return hr;
    }
    if (!p.used_bounce && bounce_mem) {
        umeshu_bounce_unlock(res_h, subresource);
    }

    pMappedResource->pData = p.used_bounce ? bounce_mem : (void*)(uintptr_t)p.direct_ptr;
    pMappedResource->RowPitch = p.row_pitch;
    pMappedResource->DepthPitch = p.depth_pitch;
    return S_OK;
}

static HRESULT UMESHU_STDCALL ctx_map(UmeshuID3D11DeviceContext* self, UmeshuID3D11Resource* resource,
    UINT subresource, UINT type, UINT flags, UMESHU_D3D11_MAPPED_SUBRESOURCE* mapped) {
    return map_resource(UMESHU_DXMT_OP_D3D11_CTX_MAP, self, resource, subresource, type, flags, mapped);
}

static void UMESHU_STDCALL ctx_unmap(UmeshuID3D11DeviceContext* self, UmeshuID3D11Resource* pResource, UINT subresource) {
    umeshu_dxmt_handle_t res_h = umeshu_proxy_get_handle(pResource, UMESHU_DXMT_KIND_NONE);
    if (!res_h) return;
    umeshu_d3d11_ctx_unmap_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)self)->base.handle;
    p.resource = res_h;
    p.subresource = subresource;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_UNMAP, &p, (uint32_t)sizeof(p));
    umeshu_bounce_unlock(res_h, subresource);
}

static void UMESHU_STDCALL ctx_ps_set_cb(UmeshuID3D11DeviceContext* s, UINT st, UINT n, UmeshuID3D11Buffer* const* b) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_PS_SET_CBUFFERS, st, n, (void* const*)b, UMESHU_DXMT_KIND_D3D11_BUFFER);
}
static void UMESHU_STDCALL ctx_ia_set_layout(UmeshuID3D11DeviceContext* s, UmeshuID3D11InputLayout* l) {
    umeshu_d3d11_ctx_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(l, UMESHU_DXMT_KIND_D3D11_INPUT_LAYOUT);
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_IA_SET_INPUT_LAYOUT, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_ia_set_vbs(
    UmeshuID3D11DeviceContext* s, UINT startSlot, UINT numBuffers,
    UmeshuID3D11Buffer* const* ppVBs, const UINT* pStrides, const UINT* pOffsets)
{
    umeshu_d3d11_ctx_ia_set_vb_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.start_slot = startSlot;
    p.num_buffers = numBuffers > 16u ? 16u : numBuffers;
    for (uint32_t i = 0; i < p.num_buffers; i++) {
        p.buffers[i] = ppVBs ? umeshu_proxy_get_handle(ppVBs[i], UMESHU_DXMT_KIND_D3D11_BUFFER) : UMESHU_DXMT_HANDLE_INVALID;
        p.strides[i] = pStrides ? pStrides[i] : 0u;
        p.offsets[i] = pOffsets ? pOffsets[i] : 0u;
    }
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_IA_SET_VERTEX_BUFFERS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_ia_set_ib(UmeshuID3D11DeviceContext* s, UmeshuID3D11Buffer* ib, UINT fmt, UINT off) {
    umeshu_d3d11_ctx_ia_set_ib_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.buffer = umeshu_proxy_get_handle(ib, UMESHU_DXMT_KIND_D3D11_BUFFER);
    p.format = fmt;
    p.offset = off;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_IA_SET_INDEX_BUFFER, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_ia_set_topology(UmeshuID3D11DeviceContext* s, UINT topo) {
    umeshu_d3d11_ctx_set_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.value = topo;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_IA_SET_TOPOLOGY, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_begin(UmeshuID3D11DeviceContext* s, UmeshuID3D11Query* q) {
    umeshu_d3d11_ctx_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(q, UMESHU_DXMT_KIND_D3D11_QUERY);
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_BEGIN, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_end(UmeshuID3D11DeviceContext* s, UmeshuID3D11Query* q) {
    umeshu_d3d11_ctx_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(q, UMESHU_DXMT_KIND_D3D11_QUERY);
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_END, &p, (uint32_t)sizeof(p));
}
static HRESULT UMESHU_STDCALL ctx_get_data(UmeshuID3D11DeviceContext* s, UmeshuID3D11Query* q, void* data, UINT sz, UINT flags) {
    umeshu_d3d11_ctx_get_data_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.async_obj = umeshu_proxy_get_handle(q, UMESHU_DXMT_KIND_D3D11_QUERY);
    p.data_ptr = (uint64_t)(uintptr_t)data;
    p.data_size = sz;
    p.get_data_flags = flags;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_GET_DATA, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_om_set_rtvs(
    UmeshuID3D11DeviceContext* s, UINT numViews,
    UmeshuID3D11RenderTargetView* const* ppRTVs, UmeshuID3D11DepthStencilView* pDSV)
{
    ProxyD3d11Object* ctx_obj = (ProxyD3d11Object*)s;
    ctx_state_set_rtvs_and_dsv(ctx_obj->ctx_state, numViews, ppRTVs, pDSV);
    ctx_state_set_uavs(ctx_obj->ctx_state, 0u, 0u, NULL);
    umeshu_d3d11_ctx_om_set_rtvs_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ctx_obj->base.handle;
    p.num_views = numViews > 8u ? 8u : numViews;
    for (uint32_t i = 0; i < p.num_views; i++) {
        p.rtvs[i] = ppRTVs ? umeshu_proxy_get_handle(ppRTVs[i], UMESHU_DXMT_KIND_D3D11_RTV) : UMESHU_DXMT_HANDLE_INVALID;
    }
    p.dsv = umeshu_proxy_get_handle(pDSV, UMESHU_DXMT_KIND_D3D11_DSV);
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_OM_SET_RENDER_TARGETS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_om_set_blend(UmeshuID3D11DeviceContext* s, UmeshuID3D11BlendState* b, const FLOAT factor[4], UINT mask) {
    umeshu_d3d11_ctx_om_set_blend_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.blend_state = umeshu_proxy_get_handle(b, UMESHU_DXMT_KIND_D3D11_BLEND_STATE);
    if (factor) memcpy(p.blend_factor, factor, sizeof(p.blend_factor));
    else { p.blend_factor[0]=1.0f; p.blend_factor[1]=1.0f; p.blend_factor[2]=1.0f; p.blend_factor[3]=1.0f; }
    p.sample_mask = mask;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_OM_SET_BLEND_STATE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_om_set_depth(UmeshuID3D11DeviceContext* s, UmeshuID3D11DepthStencilState* d, UINT ref) {
    umeshu_d3d11_ctx_om_set_depth_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.depth_state = umeshu_proxy_get_handle(d, UMESHU_DXMT_KIND_D3D11_DEPTH_STATE);
    p.stencil_ref = ref;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_OM_SET_DEPTH_STATE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_rs_set_state(UmeshuID3D11DeviceContext* s, UmeshuID3D11RasterizerState* r) {
    umeshu_d3d11_ctx_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(r, UMESHU_DXMT_KIND_D3D11_RASTER_STATE);
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_RS_SET_STATE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_rs_set_viewports(UmeshuID3D11DeviceContext* s, UINT n, const UMESHU_D3D11_VIEWPORT* vps) {
    ProxyD3d11Object* ctx_obj = (ProxyD3d11Object*)s;
    umeshu_d3d11_ctx_rs_set_viewports_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ctx_obj->base.handle;
    p.num_viewports = (vps && n) ? (n > 16u ? 16u : n) : 0u;
    if (ctx_obj->ctx_state) {
        ctx_obj->ctx_state->num_viewports = p.num_viewports;
        if (p.num_viewports > 0u) {
            memcpy(ctx_obj->ctx_state->viewports, vps, p.num_viewports * sizeof(UMESHU_D3D11_VIEWPORT));
        }
    }
    for (uint32_t i = 0; i < p.num_viewports && vps; i++) {
        p.viewports[i].top_left_x = vps[i].TopLeftX;
        p.viewports[i].top_left_y = vps[i].TopLeftY;
        p.viewports[i].width = vps[i].Width;
        p.viewports[i].height = vps[i].Height;
        p.viewports[i].min_depth = vps[i].MinDepth;
        p.viewports[i].max_depth = vps[i].MaxDepth;
    }
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_RS_SET_VIEWPORTS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_rs_set_scissors(UmeshuID3D11DeviceContext* s, UINT n, const RECT* rects) {
    ProxyD3d11Object* ctx_obj = (ProxyD3d11Object*)s;
    umeshu_d3d11_ctx_rs_set_scissors_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ctx_obj->base.handle;
    p.num_rects = (rects && n) ? (n > 16u ? 16u : n) : 0u;
    if (ctx_obj->ctx_state) {
        ctx_obj->ctx_state->num_scissors = p.num_rects;
        if (p.num_rects > 0u) {
            memcpy(ctx_obj->ctx_state->scissors, rects, p.num_rects * sizeof(RECT));
        }
    }
    for (uint32_t i = 0; i < p.num_rects && rects; i++) {
        p.rects[i].left = rects[i].left;
        p.rects[i].top = rects[i].top;
        p.rects[i].right = rects[i].right;
        p.rects[i].bottom = rects[i].bottom;
    }
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_RS_SET_SCISSOR_RECTS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_copy_region(
    UmeshuID3D11DeviceContext* s, UmeshuID3D11Resource* dst, UINT dstSub, UINT dx, UINT dy, UINT dz,
    UmeshuID3D11Resource* src, UINT srcSub, const UMESHU_D3D11_BOX* box)
{
    umeshu_d3d11_ctx_copy_region_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.dst_resource = umeshu_proxy_get_handle(dst, UMESHU_DXMT_KIND_NONE);
    p.src_resource = umeshu_proxy_get_handle(src, UMESHU_DXMT_KIND_NONE);
    p.dst_subresource = dstSub;
    p.dst_x = dx; p.dst_y = dy; p.dst_z = dz;
    p.src_subresource = srcSub;
    if (box) {
        p.has_src_box = 1;
        p.src_box.left = box->left; p.src_box.top = box->top; p.src_box.front = box->front;
        p.src_box.right = box->right; p.src_box.bottom = box->bottom; p.src_box.back = box->back;
    }
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_COPY_SUBRESOURCE_REGION, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_copy_resource(UmeshuID3D11DeviceContext* s, UmeshuID3D11Resource* dst, UmeshuID3D11Resource* src) {
    umeshu_d3d11_ctx_copy_resource_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.dst_resource = umeshu_proxy_get_handle(dst, UMESHU_DXMT_KIND_NONE);
    p.src_resource = umeshu_proxy_get_handle(src, UMESHU_DXMT_KIND_NONE);
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_COPY_RESOURCE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_update_subresource(
    UmeshuID3D11DeviceContext* s, UmeshuID3D11Resource* dst, UINT dstSub,
    const UMESHU_D3D11_BOX* box, const void* srcData, UINT rowPitch, UINT depthPitch)
{
    umeshu_d3d11_ctx_update_subresource_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.dst_resource = umeshu_proxy_get_handle(dst, UMESHU_DXMT_KIND_NONE);
    p.dst_subresource = dstSub;
    if (box) {
        p.has_dst_box = 1;
        p.dst_box.left = box->left; p.dst_box.top = box->top; p.dst_box.front = box->front;
        p.dst_box.right = box->right; p.dst_box.bottom = box->bottom; p.dst_box.back = box->back;
    }
    p.src_data_ptr = (uint64_t)(uintptr_t)srcData;
    p.src_row_pitch = rowPitch;
    p.src_depth_pitch = depthPitch;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_UPDATE_SUBRESOURCE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_clear_rtv(UmeshuID3D11DeviceContext* s, UmeshuID3D11RenderTargetView* rtv, const FLOAT rgba[4]) {
    if (!rtv || !rgba) return;
    umeshu_d3d11_ctx_clear_rtv_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.rtv = umeshu_proxy_get_handle(rtv, UMESHU_DXMT_KIND_D3D11_RTV);
    memcpy(p.color, rgba, sizeof(p.color));
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_CLEAR_RTV, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_clear_dsv(UmeshuID3D11DeviceContext* s, UmeshuID3D11DepthStencilView* dsv, UINT flags, FLOAT depth, UINT8 stencil) {
    if (!dsv) return;
    umeshu_d3d11_ctx_clear_dsv_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.dsv = umeshu_proxy_get_handle(dsv, UMESHU_DXMT_KIND_D3D11_DSV);
    p.clear_flags = flags;
    p.depth = depth;
    p.stencil = stencil;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_CLEAR_DSV, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_exec_cmdlist(UmeshuID3D11DeviceContext* s, UmeshuID3D11CommandList* cl, BOOL restore) {
    ProxyD3d11Object* ctx_obj = (ProxyD3d11Object*)s;
    umeshu_d3d11_ctx_execute_cmdlist_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ctx_obj->base.handle;
    p.command_list = umeshu_proxy_get_handle(cl, UMESHU_DXMT_KIND_D3D11_COMMAND_LIST);
    p.restore_context_state = restore ? 1u : 0u;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_EXECUTE_CMDLIST, &p, (uint32_t)sizeof(p));
    if (!restore) {
        ctx_state_clear_bound(ctx_obj->ctx_state);
    }
}
static void UMESHU_STDCALL ctx_clear_state(UmeshuID3D11DeviceContext* s) {
    ProxyD3d11Object* ctx_obj = (ProxyD3d11Object*)s;
    ctx_state_clear_bound(ctx_obj->ctx_state);
    umeshu_d3d11_ctx_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ctx_obj->base.handle;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_CLEAR_STATE, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_flush(UmeshuID3D11DeviceContext* s) {
    umeshu_d3d11_ctx_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_FLUSH, &p, (uint32_t)sizeof(p));
}
static UINT UMESHU_STDCALL ctx_get_type(UmeshuID3D11DeviceContext* s) {
    return ((ProxyD3d11Object*)s)->context_type;
}
static UINT UMESHU_STDCALL ctx_get_flags(UmeshuID3D11DeviceContext* s) {
    return ((ProxyD3d11Object*)s)->flags;
}
static HRESULT UMESHU_STDCALL ctx_finish_cmdlist(UmeshuID3D11DeviceContext* s, BOOL restore, UmeshuID3D11CommandList** ppCL) {
    if (!ppCL) return E_POINTER;
    *ppCL = NULL;
    ProxyD3d11Object* ctx_obj = (ProxyD3d11Object*)s;
    umeshu_d3d11_ctx_finish_cmdlist_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ctx_obj->base.handle;
    p.restore_deferred_context_state = restore ? 1u : 0u;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_FINISH_CMDLIST, &p, (uint32_t)sizeof(p));
    if (!restore) {
        ctx_state_clear_bound(ctx_obj->ctx_state);
    }
    if (FAILED(hr) || !p.out_command_list) return hr;
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_cmdlist_vtbl, UMESHU_DXMT_KIND_D3D11_COMMAND_LIST,
                                          p.out_command_list, (UmeshuID3D11Device*)ctx_obj->base.owner_device);
    if (!o) { release_raw_handle(p.out_command_list); return E_OUTOFMEMORY; }
    *ppCL = (UmeshuID3D11CommandList*)o;
    return S_OK;
}

static void UMESHU_STDCALL ctx_draw_indexed_instanced(
    UmeshuID3D11DeviceContext* s, UINT idxPerInst, UINT instCount, UINT startIdx, INT baseVtx, UINT startInst)
{
    umeshu_d3d11_ctx_draw_instanced_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.count_per_instance = idxPerInst;
    p.instance_count = instCount;
    p.start_location = startIdx;
    p.base_vertex_location = baseVtx;
    p.start_instance_location = startInst;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_draw_instanced(
    UmeshuID3D11DeviceContext* s, UINT vtxPerInst, UINT instCount, UINT startVtx, UINT startInst)
{
    umeshu_d3d11_ctx_draw_instanced_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.count_per_instance = vtxPerInst;
    p.instance_count = instCount;
    p.start_location = startVtx;
    p.start_instance_location = startInst;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_set_shader_common(
    UmeshuID3D11DeviceContext* s, uint32_t opcode, void* sh, uint32_t expected_kind)
{
    umeshu_d3d11_ctx_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(sh, expected_kind);
    umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_vs_set_srvs(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void* const* v) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SRVS, st, n, v, UMESHU_DXMT_KIND_D3D11_SRV);
}
static void UMESHU_STDCALL ctx_vs_set_samplers(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void* const* smp) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_VS_SET_SAMPLERS, st, n, smp, UMESHU_DXMT_KIND_D3D11_SAMPLER_STATE);
}
static void UMESHU_STDCALL ctx_gs_set_cb(UmeshuID3D11DeviceContext* s, UINT st, UINT n, UmeshuID3D11Buffer* const* b) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_GS_SET_CBUFFERS, st, n, (void* const*)b, UMESHU_DXMT_KIND_D3D11_BUFFER);
}
static void UMESHU_STDCALL ctx_gs_set_shader(UmeshuID3D11DeviceContext* s, void* sh, void* const* ci, UINT nci) {
    (void)ci; (void)nci; ctx_set_shader_common(s, UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SHADER, sh, UMESHU_DXMT_KIND_D3D11_GEOM_SHADER);
}
static void UMESHU_STDCALL ctx_gs_set_srvs(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void* const* v) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SRVS, st, n, v, UMESHU_DXMT_KIND_D3D11_SRV);
}
static void UMESHU_STDCALL ctx_gs_set_samplers(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void* const* smp) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_GS_SET_SAMPLERS, st, n, smp, UMESHU_DXMT_KIND_D3D11_SAMPLER_STATE);
}
static void UMESHU_STDCALL ctx_hs_set_srvs(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void* const* v) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SRVS, st, n, v, UMESHU_DXMT_KIND_D3D11_SRV);
}
static void UMESHU_STDCALL ctx_hs_set_shader(UmeshuID3D11DeviceContext* s, void* sh, void* const* ci, UINT nci) {
    (void)ci; (void)nci; ctx_set_shader_common(s, UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SHADER, sh, UMESHU_DXMT_KIND_D3D11_HULL_SHADER);
}
static void UMESHU_STDCALL ctx_hs_set_samplers(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void* const* smp) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_HS_SET_SAMPLERS, st, n, smp, UMESHU_DXMT_KIND_D3D11_SAMPLER_STATE);
}
static void UMESHU_STDCALL ctx_hs_set_cb(UmeshuID3D11DeviceContext* s, UINT st, UINT n, UmeshuID3D11Buffer* const* b) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_HS_SET_CBUFFERS, st, n, (void* const*)b, UMESHU_DXMT_KIND_D3D11_BUFFER);
}
static void UMESHU_STDCALL ctx_ds_set_srvs(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void* const* v) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SRVS, st, n, v, UMESHU_DXMT_KIND_D3D11_SRV);
}
static void UMESHU_STDCALL ctx_ds_set_shader(UmeshuID3D11DeviceContext* s, void* sh, void* const* ci, UINT nci) {
    (void)ci; (void)nci; ctx_set_shader_common(s, UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SHADER, sh, UMESHU_DXMT_KIND_D3D11_DOMAIN_SHADER);
}
static void UMESHU_STDCALL ctx_ds_set_samplers(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void* const* smp) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_DS_SET_SAMPLERS, st, n, smp, UMESHU_DXMT_KIND_D3D11_SAMPLER_STATE);
}
static void UMESHU_STDCALL ctx_ds_set_cb(UmeshuID3D11DeviceContext* s, UINT st, UINT n, UmeshuID3D11Buffer* const* b) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_DS_SET_CBUFFERS, st, n, (void* const*)b, UMESHU_DXMT_KIND_D3D11_BUFFER);
}
static void UMESHU_STDCALL ctx_cs_set_srvs(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void* const* v) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SRVS, st, n, v, UMESHU_DXMT_KIND_D3D11_SRV);
}
static void UMESHU_STDCALL ctx_cs_set_uavs(
    UmeshuID3D11DeviceContext* s, UINT startSlot, UINT numUAVs, void* const* ppUAVs, const UINT* pInitialCounts)
{
    umeshu_d3d11_ctx_set_uavs_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.start_slot = startSlot;
    p.count = numUAVs > 8u ? 8u : numUAVs;
    for (uint32_t i = 0; i < p.count; i++) {
        p.handles[i] = ppUAVs ? umeshu_proxy_get_handle(ppUAVs[i], UMESHU_DXMT_KIND_D3D11_UAV) : UMESHU_DXMT_HANDLE_INVALID;
        p.initial_counts[i] = pInitialCounts ? pInitialCounts[i] : 0xFFFFFFFFu;
    }
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_CS_SET_UAVS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_cs_set_shader(UmeshuID3D11DeviceContext* s, void* sh, void* const* ci, UINT nci) {
    (void)ci; (void)nci; ctx_set_shader_common(s, UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SHADER, sh, UMESHU_DXMT_KIND_D3D11_COMPUTE_SHADER);
}
static void UMESHU_STDCALL ctx_cs_set_samplers(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void* const* smp) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_CS_SET_SAMPLERS, st, n, smp, UMESHU_DXMT_KIND_D3D11_SAMPLER_STATE);
}
static void UMESHU_STDCALL ctx_cs_set_cb(UmeshuID3D11DeviceContext* s, UINT st, UINT n, UmeshuID3D11Buffer* const* b) {
    ctx_set_slots_common(s, UMESHU_DXMT_OP_D3D11_CTX_CS_SET_CBUFFERS, st, n, (void* const*)b, UMESHU_DXMT_KIND_D3D11_BUFFER);
}
static void UMESHU_STDCALL ctx_om_set_rtvs_uavs(
    UmeshuID3D11DeviceContext* s, UINT numRTVs, UmeshuID3D11RenderTargetView* const* ppRTVs,
    UmeshuID3D11DepthStencilView* pDSV, UINT uavStartSlot, UINT numUAVs,
    void* const* ppUAVs, const UINT* pUAVInitialCounts)
{
    ProxyD3d11Object* ctx_obj = (ProxyD3d11Object*)s;
    if (numRTVs != 0xFFFFFFFFu) {
        ctx_state_set_rtvs_and_dsv(ctx_obj->ctx_state, numRTVs, ppRTVs, pDSV);
    }
    if (numUAVs != 0xFFFFFFFFu) {
        ctx_state_set_uavs(ctx_obj->ctx_state, uavStartSlot, numUAVs, ppUAVs);
    }
    umeshu_d3d11_ctx_om_set_rtvs_uavs_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ctx_obj->base.handle;
    p.num_rtvs = (numRTVs == 0xFFFFFFFFu) ? 0xFFFFFFFFu : (numRTVs > 8u ? 8u : numRTVs);
    p.uav_start_slot = uavStartSlot;
    p.num_uavs = (numUAVs == 0xFFFFFFFFu) ? 0xFFFFFFFFu : (numUAVs > 8u ? 8u : numUAVs);
    if (p.num_rtvs != 0xFFFFFFFFu) {
        for (uint32_t i = 0; i < p.num_rtvs; i++) {
            p.rtvs[i] = ppRTVs ? umeshu_proxy_get_handle(ppRTVs[i], UMESHU_DXMT_KIND_D3D11_RTV) : UMESHU_DXMT_HANDLE_INVALID;
        }
    }
    p.dsv = umeshu_proxy_get_handle(pDSV, UMESHU_DXMT_KIND_D3D11_DSV);
    if (p.num_uavs != 0xFFFFFFFFu) {
        for (uint32_t i = 0; i < p.num_uavs; i++) {
            p.uavs[i] = ppUAVs ? umeshu_proxy_get_handle(ppUAVs[i], UMESHU_DXMT_KIND_D3D11_UAV) : UMESHU_DXMT_HANDLE_INVALID;
            p.uav_initial_counts[i] = pUAVInitialCounts ? pUAVInitialCounts[i] : 0xFFFFFFFFu;
        }
    }
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_OM_SET_RTVS_AND_UAVS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_dispatch(UmeshuID3D11DeviceContext* s, UINT x, UINT y, UINT z) {
    umeshu_d3d11_ctx_dispatch_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.group_x = x; p.group_y = y; p.group_z = z;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_DISPATCH, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_indirect_common(
    UmeshuID3D11DeviceContext* s, uint32_t opcode, UmeshuID3D11Buffer* buf, UINT off)
{
    umeshu_d3d11_ctx_indirect_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.buffer = umeshu_proxy_get_handle(buf, UMESHU_DXMT_KIND_D3D11_BUFFER);
    p.aligned_byte_offset = off;
    umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_draw_idx_inst_ind(UmeshuID3D11DeviceContext* s, UmeshuID3D11Buffer* b, UINT o) {
    ctx_indirect_common(s, UMESHU_DXMT_OP_D3D11_CTX_DRAW_INDEXED_INSTANCED_INDIRECT, b, o);
}
static void UMESHU_STDCALL ctx_draw_inst_ind(UmeshuID3D11DeviceContext* s, UmeshuID3D11Buffer* b, UINT o) {
    ctx_indirect_common(s, UMESHU_DXMT_OP_D3D11_CTX_DRAW_INSTANCED_INDIRECT, b, o);
}
static void UMESHU_STDCALL ctx_dispatch_ind(UmeshuID3D11DeviceContext* s, UmeshuID3D11Buffer* b, UINT o) {
    ctx_indirect_common(s, UMESHU_DXMT_OP_D3D11_CTX_DISPATCH_INDIRECT, b, o);
}
static void UMESHU_STDCALL ctx_clear_uav_uint(UmeshuID3D11DeviceContext* s, void* uav, const UINT vals[4]) {
    if (!uav || !vals) return;
    umeshu_d3d11_ctx_clear_uav_uint_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.uav = umeshu_proxy_get_handle(uav, UMESHU_DXMT_KIND_D3D11_UAV);
    memcpy(p.values, vals, sizeof(p.values));
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_CLEAR_UAV_UINT, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_clear_uav_float(UmeshuID3D11DeviceContext* s, void* uav, const FLOAT vals[4]) {
    if (!uav || !vals) return;
    umeshu_d3d11_ctx_clear_rtv_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.rtv = umeshu_proxy_get_handle(uav, UMESHU_DXMT_KIND_D3D11_UAV);
    memcpy(p.color, vals, sizeof(p.color));
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_CLEAR_UAV_FLOAT, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_generate_mips(UmeshuID3D11DeviceContext* s, UmeshuID3D11ShaderResourceView* srv) {
    if (!srv) return;
    umeshu_d3d11_ctx_set_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.object = umeshu_proxy_get_handle(srv, UMESHU_DXMT_KIND_D3D11_SRV);
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_GENERATE_MIPS, &p, (uint32_t)sizeof(p));
}
static void UMESHU_STDCALL ctx_set_min_lod(UmeshuID3D11DeviceContext* s, UmeshuID3D11Resource* res, FLOAT minLod) {
    if (!res) return;
    umeshu_d3d11_ctx_min_lod_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.resource = umeshu_proxy_get_handle(res, UMESHU_DXMT_KIND_NONE);
    p.min_lod = minLod;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_SET_RESOURCE_MIN_LOD, &p, (uint32_t)sizeof(p));
}
static FLOAT UMESHU_STDCALL ctx_get_min_lod(UmeshuID3D11DeviceContext* s, UmeshuID3D11Resource* res) {
    (void)s; (void)res;
    return 0.0f;
}
static void UMESHU_STDCALL ctx_resolve_subresource(
    UmeshuID3D11DeviceContext* s, UmeshuID3D11Resource* dst, UINT dstSub,
    UmeshuID3D11Resource* src, UINT srcSub, UINT format)
{
    umeshu_d3d11_ctx_resolve_params_t p;
    memset(&p, 0, sizeof(p));
    p.context = ((ProxyD3d11Object*)s)->base.handle;
    p.dst_resource = umeshu_proxy_get_handle(dst, UMESHU_DXMT_KIND_NONE);
    p.src_resource = umeshu_proxy_get_handle(src, UMESHU_DXMT_KIND_NONE);
    p.dst_subresource = dstSub;
    p.src_subresource = srcSub;
    p.format = format;
    umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_RESOLVE_SUBRESOURCE, &p, (uint32_t)sizeof(p));
}

static void UMESHU_STDCALL ctx_noop_pred(UmeshuID3D11DeviceContext* s, void* a, BOOL b) { (void)s;(void)a;(void)b; }
static void UMESHU_STDCALL ctx_noop_so(UmeshuID3D11DeviceContext* s, UINT a, UmeshuID3D11Buffer* const* b, const UINT* c) { (void)s;(void)a;(void)b;(void)c; }
static void UMESHU_STDCALL ctx_noop_auto(UmeshuID3D11DeviceContext* s) { (void)s; }
static void UMESHU_STDCALL ctx_noop_csc(UmeshuID3D11DeviceContext* s, UmeshuID3D11Buffer* a, UINT b, void* c) { (void)s;(void)a;(void)b;(void)c; }

/* Safe non-NULL getters for slots 64..101 (exact stdcall stack-cleanup arities for x86!) */
static void UMESHU_STDCALL ctx_get_slots3(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void** out) {
    (void)s; (void)st; if (out && n) memset(out, 0, n * sizeof(void*));
}
static void UMESHU_STDCALL ctx_get_shader3(UmeshuID3D11DeviceContext* s, void** sh, void** ci, UINT* nci) {
    (void)s; if (sh) *sh = NULL; if (ci && nci && *nci) memset(ci, 0, (*nci) * sizeof(void*)); if (nci) *nci = 0;
}
static void UMESHU_STDCALL ctx_get_1ptr(UmeshuID3D11DeviceContext* s, void** out) {
    (void)s; if (out) *out = NULL;
}
static void UMESHU_STDCALL ctx_get_vbs(UmeshuID3D11DeviceContext* s, UINT st, UINT n, void** vbs, UINT* str, UINT* off) {
    (void)s; (void)st;
    if (vbs && n) memset(vbs, 0, n * sizeof(void*));
    if (str && n) memset(str, 0, n * sizeof(UINT));
    if (off && n) memset(off, 0, n * sizeof(UINT));
}
static void UMESHU_STDCALL ctx_get_ib(UmeshuID3D11DeviceContext* s, void** ib, UINT* fmt, UINT* off) {
    (void)s; if (ib) *ib = NULL; if (fmt) *fmt = 0; if (off) *off = 0;
}
static void UMESHU_STDCALL ctx_get_u32(UmeshuID3D11DeviceContext* s, UINT* out) {
    (void)s; if (out) *out = 0;
}
static void UMESHU_STDCALL ctx_get_pred(UmeshuID3D11DeviceContext* s, void** pred, BOOL* val) {
    (void)s; if (pred) *pred = NULL; if (val) *val = FALSE;
}
static void UMESHU_STDCALL ctx_get_om_rtvs(UmeshuID3D11DeviceContext* s, UINT n, void** rtvs, void** dsv) {
    ProxyD3d11ContextState* st = ((ProxyD3d11Object*)s)->ctx_state;
    if (rtvs && n) {
        for (UINT i = 0; i < n; i++) {
            UmeshuID3D11RenderTargetView* v = (st && i < 8u) ? st->rtvs[i] : NULL;
            if (v) v->lpVtbl->AddRef(v);
            rtvs[i] = v;
        }
    }
    if (dsv) {
        UmeshuID3D11DepthStencilView* d = st ? st->dsv : NULL;
        if (d) d->lpVtbl->AddRef(d);
        *dsv = d;
    }
}
static void UMESHU_STDCALL ctx_get_om_rtvs_uavs(
    UmeshuID3D11DeviceContext* s, UINT nRtv, void** rtvs, void** dsv, UINT uavSt, UINT nUav, void** uavs)
{
    ctx_get_om_rtvs(s, nRtv, rtvs, dsv);
    ProxyD3d11ContextState* st = ((ProxyD3d11Object*)s)->ctx_state;
    if (uavs && nUav) {
        for (UINT i = 0; i < nUav; i++) {
            UINT slot = uavSt + i;
            UmeshuID3D11UnorderedAccessView* u = (st && slot < 8u) ? st->uavs[slot] : NULL;
            if (u) u->lpVtbl->AddRef(u);
            uavs[i] = u;
        }
    }
}
static void UMESHU_STDCALL ctx_get_rs_viewports(UmeshuID3D11DeviceContext* s, UINT* pNum, UMESHU_D3D11_VIEWPORT* pVps) {
    if (!pNum) return;
    ProxyD3d11ContextState* st = ((ProxyD3d11Object*)s)->ctx_state;
    UINT avail = st ? st->num_viewports : 0u;
    if (!pVps) {
        *pNum = avail;
        return;
    }
    UINT copy = (*pNum < avail) ? *pNum : avail;
    if (copy > 0u) memcpy(pVps, st->viewports, copy * sizeof(UMESHU_D3D11_VIEWPORT));
    if (*pNum > copy) memset(pVps + copy, 0, (*pNum - copy) * sizeof(UMESHU_D3D11_VIEWPORT));
    *pNum = copy;
}
static void UMESHU_STDCALL ctx_get_rs_scissors(UmeshuID3D11DeviceContext* s, UINT* pNum, RECT* pRects) {
    if (!pNum) return;
    ProxyD3d11ContextState* st = ((ProxyD3d11Object*)s)->ctx_state;
    UINT avail = st ? st->num_scissors : 0u;
    if (!pRects) {
        *pNum = avail;
        return;
    }
    UINT copy = (*pNum < avail) ? *pNum : avail;
    if (copy > 0u) memcpy(pRects, st->scissors, copy * sizeof(RECT));
    if (*pNum > copy) memset(pRects + copy, 0, (*pNum - copy) * sizeof(RECT));
    *pNum = copy;
}
static void UMESHU_STDCALL ctx_get_om_blend(UmeshuID3D11DeviceContext* s, void** st, FLOAT fac[4], UINT* mask) {
    (void)s; if (st) *st = NULL; if (fac) { fac[0]=1.f; fac[1]=1.f; fac[2]=1.f; fac[3]=1.f; } if (mask) *mask = 0xFFFFFFFFu;
}
static void UMESHU_STDCALL ctx_get_om_depth(UmeshuID3D11DeviceContext* s, void** st, UINT* ref) {
    (void)s; if (st) *st = NULL; if (ref) *ref = 0;
}
static void UMESHU_STDCALL ctx_get_so_targets(UmeshuID3D11DeviceContext* s, UINT n, void** out) {
    (void)s; if (out && n) memset(out, 0, n * sizeof(void*));
}

static void UMESHU_STDCALL ctx_copy_region1(UmeshuID3D11DeviceContext* s, UmeshuID3D11Resource* dst,
    UINT sub, UINT x, UINT y, UINT z, UmeshuID3D11Resource* src, UINT src_sub, const UMESHU_D3D11_BOX* box, UINT flags) {
    (void)flags;
    ctx_copy_region(s, dst, sub, x, y, z, src, src_sub, box);
}
static void UMESHU_STDCALL ctx_update1(UmeshuID3D11DeviceContext* s, UmeshuID3D11Resource* dst, UINT sub,
    const UMESHU_D3D11_BOX* box, const void* data, UINT row, UINT depth, UINT flags) {
    (void)flags;
    ctx_update_subresource(s, dst, sub, box, data, row, depth);
}
static void UMESHU_STDCALL ctx_discard_resource(UmeshuID3D11DeviceContext* s, UmeshuID3D11Resource* r) {
    (void)s; (void)r;
}
static void UMESHU_STDCALL ctx_discard_view(UmeshuID3D11DeviceContext* s, void* v) { (void)s; (void)v; }
static void UMESHU_STDCALL ctx_discard_view1(UmeshuID3D11DeviceContext* s, void* v, const RECT* r, UINT n) {
    (void)s; (void)v; (void)r; (void)n;
}
static void UMESHU_STDCALL ctx_clear_view(UmeshuID3D11DeviceContext* s, void* v, const FLOAT* color, const RECT* r, UINT n) {
    (void)r;
    if (!n && umeshu_proxy_get_handle(v, UMESHU_DXMT_KIND_D3D11_RTV)) ctx_clear_rtv(s, v, color);
}
#define DEFINE_SET_CB1(stage) \
    static void UMESHU_STDCALL ctx_##stage##_set_cb1(UmeshuID3D11DeviceContext* s, UINT slot, UINT n, \
        UmeshuID3D11Buffer* const* buffers, const UINT* first, const UINT* count) { \
        if (!first && !count) ctx_##stage##_set_cb(s, slot, n, buffers); \
    }
DEFINE_SET_CB1(vs)
DEFINE_SET_CB1(hs)
DEFINE_SET_CB1(ds)
DEFINE_SET_CB1(gs)
DEFINE_SET_CB1(ps)
DEFINE_SET_CB1(cs)
#undef DEFINE_SET_CB1
static void UMESHU_STDCALL ctx_get_cb1(UmeshuID3D11DeviceContext* s, UINT slot, UINT n,
    UmeshuID3D11Buffer** buffers, UINT* first, UINT* count) {
    ctx_get_slots3(s, slot, n, (void**)buffers);
    if (first) memset(first, 0, n * sizeof(*first));
    if (count) memset(count, 0, n * sizeof(*count));
}

static void UMESHU_STDCALL ctx_swap_state(UmeshuID3D11DeviceContext* self, UmeshuID3DDeviceContextState* state,
                                         UmeshuID3DDeviceContextState** previous) {
    ProxyD3d11Object* ctx = (ProxyD3d11Object*)self;
    umeshu_d3d11_swap_state_params_t p = {0};
    if (previous) *previous = NULL;
    p.context = ctx->base.handle;
    p.state = umeshu_proxy_get_handle(state, UMESHU_DXMT_KIND_D3D11_CONTEXT_STATE);
    ProxyD3d11Object* next = (ProxyD3d11Object*)state;
    if (!p.state || ctx->context_type || next->base.owner_device != ctx->base.owner_device) return;
    // The first swap captures the original state. Later swaps can transfer
    // the context's reference to the same state object back to the caller.
    ProxyD3d11Object* old = ctx->active_state;
    p.want_previous = previous && !old;
    if (p.want_previous) {
        old = alloc_d3d11_obj(&g_child_vtbl, UMESHU_DXMT_KIND_D3D11_CONTEXT_STATE, 0, ctx->base.owner_device);
        if (!old) return;
    }
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CTX_SWAP_STATE, &p, sizeof(p)))) {
        if (p.want_previous) common_release(old);
        return;
    }
    if (p.want_previous) old->base.handle = p.previous;
    common_addref(next);
    ctx->active_state = next;
    if (old) {
        ProxyD3d11ContextState* empty = old->ctx_state;
        old->ctx_state = ctx->ctx_state;
        ctx->ctx_state = empty;
        if (previous && old->base.handle) *previous = (UmeshuID3DDeviceContextState*)old;
        else common_release(old);
    } else {
        ctx_state_clear_bound(ctx->ctx_state);
    }
    ProxyD3d11ContextState* empty = ctx->ctx_state;
    ctx->ctx_state = next->ctx_state;
    next->ctx_state = empty;
}

static const UmeshuID3D11DeviceContext1Vtbl g_context_vtbl = {
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DeviceContext*, UmeshuRefIID, void**))child_qi,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11DeviceContext*))common_addref,
    (ULONG   (UMESHU_STDCALL *)(UmeshuID3D11DeviceContext*))common_release,
    (void    (UMESHU_STDCALL *)(UmeshuID3D11DeviceContext*, UmeshuID3D11Device**))child_get_device,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DeviceContext*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DeviceContext*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11DeviceContext*, UmeshuRefIID, const void*))child_set_privi,
    ctx_vs_set_cb, ctx_ps_set_srvs, ctx_ps_set_shader, ctx_ps_set_samplers, ctx_vs_set_shader,
    ctx_draw_indexed, ctx_draw, ctx_map, ctx_unmap, ctx_ps_set_cb,
    ctx_ia_set_layout, ctx_ia_set_vbs, ctx_ia_set_ib, ctx_draw_indexed_instanced, ctx_draw_instanced,
    ctx_gs_set_cb, ctx_gs_set_shader, ctx_ia_set_topology, ctx_vs_set_srvs, ctx_vs_set_samplers,
    ctx_begin, ctx_end, ctx_get_data, ctx_noop_pred, ctx_gs_set_srvs,
    ctx_gs_set_samplers, ctx_om_set_rtvs, ctx_om_set_rtvs_uavs, ctx_om_set_blend, ctx_om_set_depth,
    ctx_noop_so, ctx_noop_auto, ctx_draw_idx_inst_ind, ctx_draw_inst_ind, ctx_dispatch,
    ctx_dispatch_ind, ctx_rs_set_state, ctx_rs_set_viewports, ctx_rs_set_scissors, ctx_copy_region,
    ctx_copy_resource, ctx_update_subresource, ctx_noop_csc, ctx_clear_rtv, ctx_clear_uav_uint,
    ctx_clear_uav_float, ctx_clear_dsv, ctx_generate_mips, ctx_set_min_lod, ctx_get_min_lod,
    ctx_resolve_subresource,
    ctx_exec_cmdlist, ctx_hs_set_srvs, ctx_hs_set_shader, ctx_hs_set_samplers, ctx_hs_set_cb,
    ctx_ds_set_srvs, ctx_ds_set_shader, ctx_ds_set_samplers, ctx_ds_set_cb, ctx_cs_set_srvs,
    ctx_cs_set_uavs, ctx_cs_set_shader, ctx_cs_set_samplers, ctx_cs_set_cb,
    /* Slots 64..101 (38 getters in exact ID3D11DeviceContext vtable order):
     * 64: VSGetConstantBuffers     65: PSGetShaderResources    66: PSGetShader
     * 67: PSGetSamplers            68: VSGetShader             69: PSGetConstantBuffers
     * 70: IAGetInputLayout         71: IAGetVertexBuffers      72: IAGetIndexBuffer
     * 73: GSGetConstantBuffers     74: GSGetShader             75: IAGetPrimitiveTopology
     * 76: VSGetShaderResources     77: VSGetSamplers           78: GetPredication
     * 79: GSGetShaderResources     80: GSGetSamplers           81: OMGetRenderTargets
     * 82: OMGetRenderTargetsAndUAVs 83: OMGetBlendState        84: OMGetDepthStencilState
     * 85: SOGetTargets             86: RSGetState              87: RSGetViewports
     * 88: RSGetScissorRects        89: HSGetShaderResources    90: HSGetShader
     * 91: HSGetSamplers            92: HSGetConstantBuffers    93: DSGetShaderResources
     * 94: DSGetShader              95: DSGetSamplers           96: DSGetConstantBuffers
     * 97: CSGetShaderResources     98: CSGetUnorderedAccessViews 99: CSGetShader
     * 100: CSGetSamplers           101: CSGetConstantBuffers
     */
    {
        (void*)ctx_get_slots3, (void*)ctx_get_slots3, (void*)ctx_get_shader3,
        (void*)ctx_get_slots3, (void*)ctx_get_shader3, (void*)ctx_get_slots3,
        (void*)ctx_get_1ptr,   (void*)ctx_get_vbs,     (void*)ctx_get_ib,
        (void*)ctx_get_slots3, (void*)ctx_get_shader3, (void*)ctx_get_u32,
        (void*)ctx_get_slots3, (void*)ctx_get_slots3,  (void*)ctx_get_pred,
        (void*)ctx_get_slots3, (void*)ctx_get_slots3,  (void*)ctx_get_om_rtvs,
        (void*)ctx_get_om_rtvs_uavs, (void*)ctx_get_om_blend, (void*)ctx_get_om_depth,
        (void*)ctx_get_so_targets, (void*)ctx_get_1ptr, (void*)ctx_get_rs_viewports,
        (void*)ctx_get_rs_scissors, (void*)ctx_get_slots3, (void*)ctx_get_shader3,
        (void*)ctx_get_slots3, (void*)ctx_get_slots3,  (void*)ctx_get_slots3,
        (void*)ctx_get_shader3, (void*)ctx_get_slots3, (void*)ctx_get_slots3,
        (void*)ctx_get_slots3, (void*)ctx_get_slots3,  (void*)ctx_get_shader3,
        (void*)ctx_get_slots3, (void*)ctx_get_slots3,
    },
    ctx_clear_state, ctx_flush, ctx_get_type, ctx_get_flags, ctx_finish_cmdlist,
    ctx_copy_region1, ctx_update1, ctx_discard_resource, ctx_discard_view,
    ctx_vs_set_cb1, ctx_hs_set_cb1, ctx_ds_set_cb1, ctx_gs_set_cb1, ctx_ps_set_cb1, ctx_cs_set_cb1,
    ctx_get_cb1, ctx_get_cb1, ctx_get_cb1, ctx_get_cb1, ctx_get_cb1, ctx_get_cb1,
    ctx_swap_state, ctx_clear_view, ctx_discard_view1,
};

/* ---------- IDXGIDevice / IDXGIDevice1 tear-off on ID3D11Device ---------- */

static inline ProxyD3d11Object* dxgidev_to_obj(UmeshuIDXGIDevice1* self) {
    return (ProxyD3d11Object*)((char*)self - offsetof(ProxyD3d11Object, dxgi_device_vtbl));
}
static inline ProxyD3d11Object* mt_to_obj(UmeshuID3D11Multithread* self) {
    return (ProxyD3d11Object*)((char*)self - offsetof(ProxyD3d11Object, multithread_vtbl));
}

static HRESULT UMESHU_STDCALL dev_qi(UmeshuID3D11Device* self, UmeshuRefIID riid, void** ppv);

static HRESULT UMESHU_STDCALL dxgidev_qi(UmeshuIDXGIDevice1* self, UmeshuRefIID riid, void** ppv) {
    return dev_qi((UmeshuID3D11Device*)dxgidev_to_obj(self), riid, ppv);
}
static ULONG UMESHU_STDCALL dxgidev_addref(UmeshuIDXGIDevice1* self) {
    return common_addref(dxgidev_to_obj(self));
}
static ULONG UMESHU_STDCALL dxgidev_release(UmeshuIDXGIDevice1* self) {
    return common_release(dxgidev_to_obj(self));
}
static HRESULT UMESHU_STDCALL dxgidev_set_priv(UmeshuIDXGIDevice1* s, UmeshuRefIID n, UINT sz, const void* d) { (void)s;(void)n;(void)sz;(void)d; return S_OK; }
static HRESULT UMESHU_STDCALL dxgidev_set_privi(UmeshuIDXGIDevice1* s, UmeshuRefIID n, const void* u) { (void)s;(void)n;(void)u; return S_OK; }
static HRESULT UMESHU_STDCALL dxgidev_get_priv(UmeshuIDXGIDevice1* s, UmeshuRefIID n, UINT* sz, void* d) { (void)s;(void)n;(void)sz;(void)d; return DXGI_ERROR_NOT_FOUND; }

static HRESULT UMESHU_STDCALL dxgidev_get_adapter(UmeshuIDXGIDevice1* self, UmeshuIDXGIAdapter1** ppAdapter) {
    if (!ppAdapter) return E_POINTER;
    *ppAdapter = NULL;
    ProxyD3d11Object* o = dxgidev_to_obj(self);
    umeshu_dxgi_get_parent_params_t p;
    memset(&p, 0, sizeof(p));
    p.child = o->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_GET_ADAPTER, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_parent) return hr;
    *ppAdapter = wrap_adapter_cross_dll(p.out_parent);
    if (!*ppAdapter) {
        release_raw_handle(p.out_parent);
        return E_OUTOFMEMORY;
    }
    return S_OK;
}
static HRESULT UMESHU_STDCALL dxgidev_get_parent(UmeshuIDXGIDevice1* self, UmeshuRefIID riid, void** ppParent) {
    if (!ppParent) return E_POINTER;
    *ppParent = NULL;
    UmeshuIDXGIAdapter1* adapter = NULL;
    HRESULT hr = dxgidev_get_adapter(self, &adapter);
    if (FAILED(hr) || !adapter) return hr;
    hr = adapter->lpVtbl->QueryInterface(adapter, riid, ppParent);
    adapter->lpVtbl->Release(adapter);
    return hr;
}
static HRESULT UMESHU_STDCALL dxgidev_create_surface(UmeshuIDXGIDevice1* s, const void* d, UINT n, UINT u, const void* sr, void** o) {
    (void)s;(void)d;(void)n;(void)u;(void)sr; if (o) *o = NULL; return E_NOTIMPL;
}
static HRESULT UMESHU_STDCALL dxgidev_query_residency(UmeshuIDXGIDevice1* s, void* const* res, UINT* status, UINT n) {
    (void)s;(void)res;
    if (status) { for (UINT i = 0; i < n; i++) status[i] = 1u; /* DXGI_RESIDENCY_FULLY_RESIDENT */ }
    return S_OK;
}
static HRESULT UMESHU_STDCALL dxgidev_set_prio(UmeshuIDXGIDevice1* self, INT prio) {
    dxgidev_to_obj(self)->gpu_thread_priority = prio;
    return S_OK;
}
static HRESULT UMESHU_STDCALL dxgidev_get_prio(UmeshuIDXGIDevice1* self, INT* prio) {
    if (!prio) return E_POINTER;
    *prio = dxgidev_to_obj(self)->gpu_thread_priority;
    return S_OK;
}
static HRESULT UMESHU_STDCALL dxgidev_set_latency(UmeshuIDXGIDevice1* self, UINT maxLatency) {
    dxgidev_to_obj(self)->max_frame_latency = maxLatency ? maxLatency : 3u;
    return S_OK;
}
static HRESULT UMESHU_STDCALL dxgidev_get_latency(UmeshuIDXGIDevice1* self, UINT* maxLatency) {
    if (!maxLatency) return E_POINTER;
    *maxLatency = dxgidev_to_obj(self)->max_frame_latency;
    return S_OK;
}

static const UmeshuIDXGIDevice1Vtbl g_dxgi_device_vtbl = {
    dxgidev_qi, dxgidev_addref, dxgidev_release,
    dxgidev_set_priv, dxgidev_set_privi, dxgidev_get_priv, dxgidev_get_parent,
    dxgidev_get_adapter, dxgidev_create_surface, dxgidev_query_residency,
    dxgidev_set_prio, dxgidev_get_prio, dxgidev_set_latency, dxgidev_get_latency,
};

/* ---------- ID3D11Multithread tear-off on ID3D11Device / Context ---------- */

static HRESULT UMESHU_STDCALL mt_qi(UmeshuID3D11Multithread* self, UmeshuRefIID riid, void** ppv) {
    ProxyD3d11Object* o = mt_to_obj(self);
    if (o->base.kind == UMESHU_DXMT_KIND_D3D11_DEVICE) {
        return dev_qi((UmeshuID3D11Device*)o, riid, ppv);
    }
    return child_qi(o, riid, ppv);
}
static ULONG UMESHU_STDCALL mt_addref(UmeshuID3D11Multithread* self) {
    return common_addref(mt_to_obj(self));
}
static ULONG UMESHU_STDCALL mt_release(UmeshuID3D11Multithread* self) {
    return common_release(mt_to_obj(self));
}
static void UMESHU_STDCALL mt_enter(UmeshuID3D11Multithread* self) { (void)self; }
static void UMESHU_STDCALL mt_leave(UmeshuID3D11Multithread* self) { (void)self; }
static BOOL UMESHU_STDCALL mt_set_protected(UmeshuID3D11Multithread* self, BOOL protect) {
    ProxyD3d11Object* o = mt_to_obj(self);
    BOOL prev = o->mt_protected;
    o->mt_protected = protect ? TRUE : FALSE;
    return prev;
}
static BOOL UMESHU_STDCALL mt_get_protected(UmeshuID3D11Multithread* self) {
    return mt_to_obj(self)->mt_protected;
}

static const UmeshuID3D11MultithreadVtbl g_multithread_vtbl = {
    mt_qi, mt_addref, mt_release,
    mt_enter, mt_leave, mt_set_protected, mt_get_protected,
};

/* IDXGISurface and IDXGIResource share the texture's controlling IUnknown. */
static ProxyD3d11Object* surface_object(UmeshuIDXGISurface1* s) {
    return (ProxyD3d11Object*)((char*)s - offsetof(ProxyD3d11Object, surface_vtbl));
}
static HRESULT UMESHU_STDCALL surface_qi(UmeshuIDXGISurface1* s, UmeshuRefIID iid, void** out) {
    return child_qi(surface_object(s), iid, out);
}
static ULONG UMESHU_STDCALL surface_addref(UmeshuIDXGISurface1* s) { return common_addref(surface_object(s)); }
static ULONG UMESHU_STDCALL surface_release(UmeshuIDXGISurface1* s) { return common_release(surface_object(s)); }
static HRESULT UMESHU_STDCALL surface_set_priv(UmeshuIDXGISurface1* s, UmeshuRefIID g, UINT n, const void* v) {
    return child_set_priv(surface_object(s), g, n, v);
}
static HRESULT UMESHU_STDCALL surface_set_privi(UmeshuIDXGISurface1* s, UmeshuRefIID g, const void* v) {
    return child_set_privi(surface_object(s), g, v);
}
static HRESULT UMESHU_STDCALL surface_get_priv(UmeshuIDXGISurface1* s, UmeshuRefIID g, UINT* n, void* v) {
    return child_get_priv(surface_object(s), g, n, v);
}
static HRESULT surface_owner(UmeshuIDXGISurface1* s, UmeshuRefIID iid, void** out, uint32_t opcode) {
    if (!out) return E_POINTER;
    *out = NULL;
    ProxyD3d11Object* obj = surface_object(s);
    UmeshuID3D11Device* dev = obj->base.owner_device;
    if (!dev) return E_NOINTERFACE;
    umeshu_dxgi_surface_info_params_t p = {0};
    p.texture = obj->base.handle;
    p.device = umeshu_proxy_get_handle(dev, UMESHU_DXMT_KIND_D3D11_DEVICE);
    HRESULT hr = umeshu_proxy_call(opcode, &p, sizeof(p));
    return FAILED(hr) ? hr : dev->lpVtbl->QueryInterface(dev, iid, out);
}
static HRESULT UMESHU_STDCALL surface_get_device(UmeshuIDXGISurface1* s, UmeshuRefIID iid, void** out) {
    return surface_owner(s, iid, out, UMESHU_DXMT_OP_DXGI_SURFACE_GET_DEVICE);
}
static HRESULT UMESHU_STDCALL surface_get_parent(UmeshuIDXGISurface1* s, UmeshuRefIID iid, void** out) {
    return surface_owner(s, iid, out, UMESHU_DXMT_OP_DXGI_SURFACE_GET_PARENT);
}
static HRESULT UMESHU_STDCALL surface_desc(UmeshuIDXGISurface1* s, UMESHU_DXGI_SURFACE_DESC* out) {
    if (!out) return DXGI_ERROR_INVALID_CALL;
    umeshu_dxgi_surface_info_params_t p = {0};
    p.texture = surface_object(s)->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_DXGI_SURFACE_GET_DESC, &p, sizeof(p));
    if (SUCCEEDED(hr))
        *out = (UMESHU_DXGI_SURFACE_DESC){p.width, p.height, p.format, {p.sample_count, p.sample_quality}};
    return hr;
}
static HRESULT UMESHU_STDCALL surface_map(UmeshuIDXGISurface1* s, UMESHU_DXGI_MAPPED_RECT* out, UINT flags) {
    if (!out) return E_POINTER;
    memset(out, 0, sizeof(*out));
    ProxyD3d11Object* o = surface_object(s);
    UmeshuID3D11Device* dev = o->base.owner_device;
    UINT type;
    switch (flags) {
        case UMESHU_DXGI_MAP_READ: type = UMESHU_D3D11_MAP_READ; break;
        case UMESHU_DXGI_MAP_WRITE: type = UMESHU_D3D11_MAP_WRITE; break;
        case UMESHU_DXGI_MAP_READ | UMESHU_DXGI_MAP_WRITE: type = UMESHU_D3D11_MAP_READ_WRITE; break;
        case UMESHU_DXGI_MAP_WRITE | UMESHU_DXGI_MAP_DISCARD: type = UMESHU_D3D11_MAP_WRITE_DISCARD; break;
        default: return DXGI_ERROR_INVALID_CALL;
    }
    if (!dev || o->surface_map_context) return DXGI_ERROR_INVALID_CALL;
    UmeshuID3D11DeviceContext* ctx = NULL;
    dev->lpVtbl->GetImmediateContext(dev, &ctx);
    if (!ctx) return E_FAIL;
    UMESHU_D3D11_MAPPED_SUBRESOURCE mapped;
    HRESULT hr = map_resource(UMESHU_DXMT_OP_DXGI_SURFACE_MAP, ctx, (UmeshuID3D11Resource*)o, 0, type, flags, &mapped);
    if (FAILED(hr)) {
        ctx->lpVtbl->Release(ctx);
        return hr;
    }
    o->surface_map_context = ctx;
    out->Pitch = (INT)mapped.RowPitch;
    out->pBits = mapped.pData;
    return S_OK;
}
static HRESULT UMESHU_STDCALL surface_unmap(UmeshuIDXGISurface1* s) {
    ProxyD3d11Object* o = surface_object(s);
    UmeshuID3D11DeviceContext* ctx = o->surface_map_context;
    if (!ctx) return DXGI_ERROR_INVALID_CALL;
    umeshu_d3d11_ctx_unmap_params_t p = {0};
    p.context = ((ProxyD3d11Object*)ctx)->base.handle;
    p.resource = o->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_DXGI_SURFACE_UNMAP, &p, sizeof(p));
    umeshu_bounce_unlock(p.resource, 0);
    o->surface_map_context = NULL;
    ctx->lpVtbl->Release(ctx);
    return hr;
}
static HRESULT UMESHU_STDCALL surface_get_dc(UmeshuIDXGISurface1* s, BOOL discard, HDC* out) {
    if (!out) return E_POINTER;
    *out = NULL;
    UmeshuProxyBase* base = &surface_object(s)->base;
    if (base->dc.hdc || surface_object(s)->surface_map_context) return DXGI_ERROR_INVALID_CALL;
    UMESHU_DXGI_SURFACE_DESC desc;
    HRESULT hr = surface_desc(s, &desc);
    if (FAILED(hr)) return hr;
    hr = umeshu_dc_create(&base->dc, desc.Width, desc.Height);
    if (FAILED(hr)) return hr;
    umeshu_dxgi_surface_dib_params_t p = {0};
    p.dc.texture = base->handle;
    p.dc.discard = !!discard;
    p.dib = base->dc.dib;
    hr = umeshu_proxy_call(UMESHU_DXMT_OP_DXGI_SURFACE_GET_DC, &p, sizeof(p));
    if (FAILED(hr)) umeshu_dc_destroy(&base->dc);
    else {
        base->dc.token = p.dc.out_dc;
        *out = base->dc.hdc;
    }
    return hr;
}
static HRESULT UMESHU_STDCALL surface_release_dc(UmeshuIDXGISurface1* s, RECT* dirty) {
    UmeshuProxyBase* base = &surface_object(s)->base;
    if (!base->dc.hdc) return DXGI_ERROR_INVALID_CALL;
    umeshu_dc_flush();
    umeshu_dxgi_surface_dib_params_t p = {0};
    p.dc.texture = base->handle;
    p.dc.out_dc = base->dc.token;
    p.dib = base->dc.dib;
    if (dirty) {
        p.dc.has_dirty_rect = 1;
        memcpy(p.dc.dirty_rect, dirty, sizeof(p.dc.dirty_rect));
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_DXGI_SURFACE_RELEASE_DC, &p, sizeof(p));
    if (SUCCEEDED(hr)) umeshu_dc_destroy(&base->dc);
    return hr;
}
static const UmeshuIDXGISurface1Vtbl g_surface_vtbl = {
    surface_qi, surface_addref, surface_release, surface_set_priv, surface_set_privi, surface_get_priv,
    surface_get_parent, surface_get_device, surface_desc, surface_map, surface_unmap, surface_get_dc, surface_release_dc,
};

/* ---------- IDXGIResource tear-off on Buffer / Texture1D / Texture2D / Texture3D ---------- */

static ProxyD3d11Object* dxgires_to_obj(UmeshuIDXGIResource* self) {
    return (ProxyD3d11Object*)((char*)self - offsetof(ProxyD3d11Object, dxgi_resource_vtbl));
}
static HRESULT UMESHU_STDCALL dxgires_qi(UmeshuIDXGIResource* self, UmeshuRefIID riid, void** ppv) {
    return child_qi(dxgires_to_obj(self), riid, ppv);
}
static ULONG UMESHU_STDCALL dxgires_addref(UmeshuIDXGIResource* self) {
    return common_addref(dxgires_to_obj(self));
}
static ULONG UMESHU_STDCALL dxgires_release(UmeshuIDXGIResource* self) {
    return common_release(dxgires_to_obj(self));
}
static HRESULT UMESHU_STDCALL dxgires_set_priv(UmeshuIDXGIResource* s, UmeshuRefIID g, UINT sz, const void* d) {
    (void)s; (void)g; (void)sz; (void)d; return S_OK;
}
static HRESULT UMESHU_STDCALL dxgires_set_privi(UmeshuIDXGIResource* s, UmeshuRefIID g, const void* d) {
    (void)s; (void)g; (void)d; return S_OK;
}
static HRESULT UMESHU_STDCALL dxgires_get_priv(UmeshuIDXGIResource* s, UmeshuRefIID g, UINT* sz, void* d) {
    (void)s; (void)g; (void)sz; (void)d; return DXGI_ERROR_NOT_FOUND;
}
static HRESULT UMESHU_STDCALL dxgires_get_device(UmeshuIDXGIResource* self, UmeshuRefIID riid, void** ppDevice) {
    if (!ppDevice) return E_POINTER;
    *ppDevice = NULL;
    UmeshuID3D11Device* dev = (UmeshuID3D11Device*)dxgires_to_obj(self)->base.owner_device;
    if (!dev) return E_NOINTERFACE;
    return dev->lpVtbl->QueryInterface(dev, riid, ppDevice);
}
static HRESULT UMESHU_STDCALL dxgires_get_parent(UmeshuIDXGIResource* self, UmeshuRefIID riid, void** ppParent) {
    return dxgires_get_device(self, riid, ppParent);
}
static HRESULT UMESHU_STDCALL dxgires_get_shared_handle(UmeshuIDXGIResource* self, HANDLE* pSharedHandle) {
    if (!pSharedHandle) return E_INVALIDARG;
    *pSharedHandle = NULL;
    ProxyD3d11Object* o = dxgires_to_obj(self);
    umeshu_d3d11_resource_shared_handle_params_t p;
    memset(&p, 0, sizeof(p));
    p.resource = o->base.handle;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_RESOURCE_GET_SHARED_HANDLE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || p.out_shared_handle == 0) return FAILED(hr) ? hr : E_FAIL;
    *pSharedHandle = (HANDLE)(uintptr_t)p.out_shared_handle;
    return S_OK;
}
static HRESULT UMESHU_STDCALL dxgires_get_usage(UmeshuIDXGIResource* self, UINT* pUsage) {
    if (!pUsage) return E_INVALIDARG;
    ProxyD3d11Object* o = dxgires_to_obj(self);
    UINT bind = 0, usage = 0;
    switch (o->base.kind) {
        case UMESHU_DXMT_KIND_D3D11_BUFFER:
            bind = o->buf_desc.BindFlags; usage = o->buf_desc.Usage; break;
        case UMESHU_DXMT_KIND_D3D11_TEXTURE1D:
            bind = o->tex1d_desc.BindFlags; usage = o->tex1d_desc.Usage; break;
        case UMESHU_DXMT_KIND_D3D11_TEXTURE2D: {
            UMESHU_D3D11_TEXTURE2D_DESC td;
            tex2d_get_desc((UmeshuID3D11Texture2D*)o, &td);
            bind = td.BindFlags; usage = td.Usage;
            break;
        }
        case UMESHU_DXMT_KIND_D3D11_TEXTURE3D:
            bind = o->tex3d_desc.BindFlags; usage = o->tex3d_desc.Usage; break;
        default:
            break;
    }
    UINT dxgi_usage = 0;
    if (bind & UMESHU_D3D11_BIND_SHADER_RESOURCE) dxgi_usage |= UMESHU_DXGI_USAGE_SHADER_INPUT;
    if (bind & UMESHU_D3D11_BIND_RENDER_TARGET)   dxgi_usage |= UMESHU_DXGI_USAGE_RENDER_TARGET_OUTPUT;
    if (bind & UMESHU_D3D11_BIND_UNORDERED_ACCESS) dxgi_usage |= UMESHU_DXGI_USAGE_UNORDERED_ACCESS;
    if (usage == UMESHU_D3D11_USAGE_DYNAMIC) dxgi_usage |= UMESHU_DXGI_CPU_ACCESS_DYNAMIC;
    else if (usage == UMESHU_D3D11_USAGE_STAGING) dxgi_usage |= UMESHU_DXGI_CPU_ACCESS_READ_WRITE;
    *pUsage = dxgi_usage;
    return S_OK;
}
static HRESULT UMESHU_STDCALL dxgires_set_evict(UmeshuIDXGIResource* self, UINT prio) {
    dxgires_to_obj(self)->eviction_priority = prio;
    return S_OK;
}
static HRESULT UMESHU_STDCALL dxgires_get_evict(UmeshuIDXGIResource* self, UINT* pPrio) {
    if (!pPrio) return E_INVALIDARG;
    *pPrio = dxgires_to_obj(self)->eviction_priority;
    return S_OK;
}

static const UmeshuIDXGIResourceVtbl g_dxgi_resource_vtbl = {
    dxgires_qi, dxgires_addref, dxgires_release,
    dxgires_set_priv, dxgires_set_privi, dxgires_get_priv, dxgires_get_parent,
    dxgires_get_device, dxgires_get_shared_handle, dxgires_get_usage,
    dxgires_set_evict, dxgires_get_evict,
};

/* ---------- ID3D11Device ---------- */

static HRESULT UMESHU_STDCALL dev_qi(UmeshuID3D11Device* self, UmeshuRefIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    ProxyD3d11Object* o = (ProxyD3d11Object*)self;
    UmeshuIUnknown* outer = o->base.owner_device;
    if (outer && umeshu_guid_eq(riid, &UMESHU_IID_IUnknown))
        return outer->lpVtbl->QueryInterface(outer, riid, ppv);
    if (umeshu_guid_eq(riid, &UMESHU_IID_IUnknown) ||
        umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Device) ||
        umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Device1)) {
        if (o->base.kind != UMESHU_DXMT_KIND_D3D11_DEVICE) return E_NOINTERFACE;
        *ppv = self;
        common_addref(self);
        return S_OK;
    }
    if (umeshu_guid_eq(riid, &UMESHU_IID_IDXGIObject) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIDevice) ||
        umeshu_guid_eq(riid, &UMESHU_IID_IDXGIDevice1)) {
        *ppv = &o->dxgi_device_vtbl;
        common_addref(o);
        return S_OK;
    }
    if (umeshu_guid_eq(riid, &UMESHU_IID_ID3D11Multithread)) {
        *ppv = &o->multithread_vtbl;
        common_addref(o);
        return S_OK;
    }
    return outer ? outer->lpVtbl->QueryInterface(outer, riid, ppv) : E_NOINTERFACE;
}

static HRESULT UMESHU_STDCALL dev_create_buffer(
    UmeshuID3D11Device* self, const UMESHU_D3D11_BUFFER_DESC* pDesc,
    const UMESHU_D3D11_SUBRESOURCE_DATA* pInit, UmeshuID3D11Buffer** ppBuf)
{
    if (!pDesc) return E_INVALIDARG;
    if (ppBuf) *ppBuf = NULL;
    umeshu_d3d11_create_buffer_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.desc.byte_width = pDesc->ByteWidth;
    p.desc.usage = pDesc->Usage;
    p.desc.bind_flags = pDesc->BindFlags;
    p.desc.cpu_access_flags = pDesc->CPUAccessFlags;
    p.desc.misc_flags = pDesc->MiscFlags;
    p.desc.structure_byte_stride = pDesc->StructureByteStride;
    if (pInit) {
        p.has_initial_data = 1;
        p.initial_data.sys_mem_ptr = (uint64_t)(uintptr_t)pInit->pSysMem;
        p.initial_data.sys_mem_pitch = pInit->SysMemPitch;
        p.initial_data.sys_mem_slice_pitch = pInit->SysMemSlicePitch;
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_BUFFER, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_buffer) return hr;
    if (!ppBuf) { release_raw_handle(p.out_buffer); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_buffer_vtbl, UMESHU_DXMT_KIND_D3D11_BUFFER, p.out_buffer, self);
    if (!o) { release_raw_handle(p.out_buffer); return E_OUTOFMEMORY; }
    o->buf_desc = *pDesc;
    *ppBuf = (UmeshuID3D11Buffer*)o;
    return S_OK;
}

static uint32_t calc_full_mip_count(uint32_t w, uint32_t h, uint32_t d) {
    uint32_t m = w > h ? w : h;
    if (d > m) m = d;
    uint32_t c = 1u;
    while (m > 1u) {
        m >>= 1u;
        c++;
    }
    return c;
}

static HRESULT UMESHU_STDCALL dev_create_tex1d(
    UmeshuID3D11Device* self, const void* pDescRaw,
    const UMESHU_D3D11_SUBRESOURCE_DATA* pInit, void** ppTex)
{
    const UMESHU_D3D11_TEXTURE1D_DESC* pDesc = (const UMESHU_D3D11_TEXTURE1D_DESC*)pDescRaw;
    if (!pDesc) return E_INVALIDARG;
    if (ppTex) *ppTex = NULL;
    umeshu_d3d11_create_texture1d_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.desc.width = pDesc->Width;
    p.desc.mip_levels = pDesc->MipLevels;
    p.desc.array_size = pDesc->ArraySize;
    p.desc.format = pDesc->Format;
    p.desc.usage = pDesc->Usage;
    p.desc.bind_flags = pDesc->BindFlags;
    p.desc.cpu_access_flags = pDesc->CPUAccessFlags;
    p.desc.misc_flags = pDesc->MiscFlags;

    umeshu_d3d11_subresource_data_t init_stack[16];
    umeshu_d3d11_subresource_data_t* init_buf = NULL;
    if (pInit) {
        uint32_t mips = pDesc->MipLevels ? pDesc->MipLevels : calc_full_mip_count(pDesc->Width, 1u, 1u);
        uint32_t arr = pDesc->ArraySize ? pDesc->ArraySize : 1u;
        uint32_t total = mips * arr;
        init_buf = (total <= 16u) ? init_stack : (umeshu_d3d11_subresource_data_t*)calloc(total, sizeof(*init_buf));
        if (!init_buf) return E_OUTOFMEMORY;
        for (uint32_t i = 0; i < total; i++) {
            init_buf[i].sys_mem_ptr = (uint64_t)(uintptr_t)pInit[i].pSysMem;
            init_buf[i].sys_mem_pitch = pInit[i].SysMemPitch;
            init_buf[i].sys_mem_slice_pitch = pInit[i].SysMemSlicePitch;
        }
        p.initial_data_count = total;
        p.initial_data_ptr = (uint64_t)(uintptr_t)init_buf;
    }

    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE1D, &p, (uint32_t)sizeof(p));
    if (init_buf && init_buf != init_stack) free(init_buf);
    if (FAILED(hr) || !p.out_texture) return hr;
    if (!ppTex) { release_raw_handle(p.out_texture); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_texture1d_vtbl, UMESHU_DXMT_KIND_D3D11_TEXTURE1D, p.out_texture, self);
    if (!o) { release_raw_handle(p.out_texture); return E_OUTOFMEMORY; }
    o->tex1d_desc = *pDesc;
    *ppTex = (UmeshuID3D11Texture1D*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_tex2d(
    UmeshuID3D11Device* self, const UMESHU_D3D11_TEXTURE2D_DESC* pDesc,
    const UMESHU_D3D11_SUBRESOURCE_DATA* pInit, UmeshuID3D11Texture2D** ppTex)
{
    if (!pDesc) return E_INVALIDARG;
    if (ppTex) *ppTex = NULL;
    umeshu_d3d11_create_texture2d_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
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
        uint32_t mips = pDesc->MipLevels ? pDesc->MipLevels : calc_full_mip_count(pDesc->Width, pDesc->Height, 1u);
        uint32_t arr = pDesc->ArraySize ? pDesc->ArraySize : 1u;
        uint32_t total = mips * arr;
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

    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE2D, &p, (uint32_t)sizeof(p));
    if (init_buf && init_buf != init_stack) free(init_buf);
    if (FAILED(hr) || !p.out_texture) return hr;
    if (!ppTex) { release_raw_handle(p.out_texture); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_texture2d_vtbl, UMESHU_DXMT_KIND_D3D11_TEXTURE2D, p.out_texture, self);
    if (!o) { release_raw_handle(p.out_texture); return E_OUTOFMEMORY; }
    o->tex2d_desc = *pDesc;
    *ppTex = (UmeshuID3D11Texture2D*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_tex3d(
    UmeshuID3D11Device* self, const void* pDescRaw,
    const UMESHU_D3D11_SUBRESOURCE_DATA* pInit, void** ppTex)
{
    const UMESHU_D3D11_TEXTURE3D_DESC* pDesc = (const UMESHU_D3D11_TEXTURE3D_DESC*)pDescRaw;
    if (!pDesc) return E_INVALIDARG;
    if (ppTex) *ppTex = NULL;
    umeshu_d3d11_create_texture3d_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.desc.width = pDesc->Width;
    p.desc.height = pDesc->Height;
    p.desc.depth = pDesc->Depth;
    p.desc.mip_levels = pDesc->MipLevels;
    p.desc.format = pDesc->Format;
    p.desc.usage = pDesc->Usage;
    p.desc.bind_flags = pDesc->BindFlags;
    p.desc.cpu_access_flags = pDesc->CPUAccessFlags;
    p.desc.misc_flags = pDesc->MiscFlags;

    umeshu_d3d11_subresource_data_t init_stack[16];
    umeshu_d3d11_subresource_data_t* init_buf = NULL;
    if (pInit) {
        uint32_t mips = pDesc->MipLevels ? pDesc->MipLevels : calc_full_mip_count(pDesc->Width, pDesc->Height, pDesc->Depth);
        init_buf = (mips <= 16u) ? init_stack : (umeshu_d3d11_subresource_data_t*)calloc(mips, sizeof(*init_buf));
        if (!init_buf) return E_OUTOFMEMORY;
        for (uint32_t i = 0; i < mips; i++) {
            init_buf[i].sys_mem_ptr = (uint64_t)(uintptr_t)pInit[i].pSysMem;
            init_buf[i].sys_mem_pitch = pInit[i].SysMemPitch;
            init_buf[i].sys_mem_slice_pitch = pInit[i].SysMemSlicePitch;
        }
        p.initial_data_count = mips;
        p.initial_data_ptr = (uint64_t)(uintptr_t)init_buf;
    }

    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_TEXTURE3D, &p, (uint32_t)sizeof(p));
    if (init_buf && init_buf != init_stack) free(init_buf);
    if (FAILED(hr) || !p.out_texture) return hr;
    if (!ppTex) { release_raw_handle(p.out_texture); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_texture3d_vtbl, UMESHU_DXMT_KIND_D3D11_TEXTURE3D, p.out_texture, self);
    if (!o) { release_raw_handle(p.out_texture); return E_OUTOFMEMORY; }
    o->tex3d_desc = *pDesc;
    *ppTex = (UmeshuID3D11Texture3D*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_srv(
    UmeshuID3D11Device* self, UmeshuID3D11Resource* res,
    const UMESHU_D3D11_SHADER_RESOURCE_VIEW_DESC* desc, UmeshuID3D11ShaderResourceView** ppSRV)
{
    if (!res) return E_INVALIDARG;
    if (ppSRV) *ppSRV = NULL;
    umeshu_d3d11_create_srv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.resource = umeshu_proxy_get_handle(res, UMESHU_DXMT_KIND_NONE);
    if (desc) {
        p.has_desc = 1;
        p.desc.format = desc->Format;
        p.desc.view_dimension = desc->ViewDimension;
        p.desc.param0 = desc->Param0; p.desc.param1 = desc->Param1;
        p.desc.param2 = desc->Param2; p.desc.param3 = desc->Param3;
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_SRV, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_srv) return hr;
    if (!ppSRV) { release_raw_handle(p.out_srv); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_srv_vtbl, UMESHU_DXMT_KIND_D3D11_SRV, p.out_srv, self);
    if (!o) { release_raw_handle(p.out_srv); return E_OUTOFMEMORY; }
    if (desc) o->srv_desc = *desc;
    o->owner_resource = res;
    res->lpVtbl->AddRef(res);
    *ppSRV = (UmeshuID3D11ShaderResourceView*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_uav(
    UmeshuID3D11Device* self, UmeshuID3D11Resource* res, const void* descRaw, void** ppUAV)
{
    const UMESHU_D3D11_UNORDERED_ACCESS_VIEW_DESC* desc = (const UMESHU_D3D11_UNORDERED_ACCESS_VIEW_DESC*)descRaw;
    if (!res) return E_INVALIDARG;
    if (ppUAV) *ppUAV = NULL;
    umeshu_d3d11_create_uav_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.resource = umeshu_proxy_get_handle(res, UMESHU_DXMT_KIND_NONE);
    if (desc) {
        p.has_desc = 1;
        p.desc.format = desc->Format;
        p.desc.view_dimension = desc->ViewDimension;
        p.desc.param0 = desc->Param0;
        p.desc.param1 = desc->Param1;
        p.desc.param2 = desc->Param2;
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_UAV, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_uav) return hr;
    if (!ppUAV) { release_raw_handle(p.out_uav); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_uav_vtbl, UMESHU_DXMT_KIND_D3D11_UAV, p.out_uav, self);
    if (!o) { release_raw_handle(p.out_uav); return E_OUTOFMEMORY; }
    if (desc) o->uav_desc = *desc;
    o->owner_resource = res;
    res->lpVtbl->AddRef(res);
    *ppUAV = (UmeshuID3D11UnorderedAccessView*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_rtv(
    UmeshuID3D11Device* self, UmeshuID3D11Resource* res,
    const UMESHU_D3D11_RENDER_TARGET_VIEW_DESC* desc, UmeshuID3D11RenderTargetView** ppRTV)
{
    if (!res) return E_INVALIDARG;
    if (ppRTV) *ppRTV = NULL;
    umeshu_d3d11_create_rtv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.resource = umeshu_proxy_get_handle(res, UMESHU_DXMT_KIND_NONE);
    if (desc) {
        p.has_desc = 1;
        p.desc.format = desc->Format;
        p.desc.view_dimension = desc->ViewDimension;
        p.desc.param0 = desc->Param0; p.desc.param1 = desc->Param1; p.desc.param2 = desc->Param2;
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RTV, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_rtv) return hr;
    if (!ppRTV) { release_raw_handle(p.out_rtv); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_rtv_vtbl, UMESHU_DXMT_KIND_D3D11_RTV, p.out_rtv, self);
    if (!o) { release_raw_handle(p.out_rtv); return E_OUTOFMEMORY; }
    if (desc) o->rtv_desc = *desc;
    o->owner_resource = res;
    res->lpVtbl->AddRef(res);
    *ppRTV = (UmeshuID3D11RenderTargetView*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_dsv(
    UmeshuID3D11Device* self, UmeshuID3D11Resource* res,
    const UMESHU_D3D11_DEPTH_STENCIL_VIEW_DESC* desc, UmeshuID3D11DepthStencilView** ppDSV)
{
    if (!res) return E_INVALIDARG;
    if (ppDSV) *ppDSV = NULL;
    umeshu_d3d11_create_dsv_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.resource = umeshu_proxy_get_handle(res, UMESHU_DXMT_KIND_NONE);
    if (desc) {
        p.has_desc = 1;
        p.desc.format = desc->Format;
        p.desc.view_dimension = desc->ViewDimension;
        p.desc.flags = desc->Flags;
        p.desc.param0 = desc->Param0; p.desc.param1 = desc->Param1; p.desc.param2 = desc->Param2;
    }
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DSV, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_dsv) return hr;
    if (!ppDSV) { release_raw_handle(p.out_dsv); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_dsv_vtbl, UMESHU_DXMT_KIND_D3D11_DSV, p.out_dsv, self);
    if (!o) { release_raw_handle(p.out_dsv); return E_OUTOFMEMORY; }
    if (desc) o->dsv_desc = *desc;
    o->owner_resource = res;
    res->lpVtbl->AddRef(res);
    *ppDSV = (UmeshuID3D11DepthStencilView*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_input_layout(
    UmeshuID3D11Device* self, const UMESHU_D3D11_INPUT_ELEMENT_DESC* pElems, UINT numElems,
    const void* bytecode, SIZE_T len, UmeshuID3D11InputLayout** ppLayout)
{
    if (!pElems || numElems == 0 || !bytecode || len == 0) return E_INVALIDARG;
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
    umeshu_d3d11_create_input_layout_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.elements_ptr = (uint64_t)(uintptr_t)arr;
    p.bytecode_ptr = (uint64_t)(uintptr_t)bytecode;
    p.bytecode_length = (uint64_t)len;
    p.num_elements = numElems;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_INPUT_LAYOUT, &p, (uint32_t)sizeof(p));
    free(arr);
    if (FAILED(hr) || !p.out_layout) return hr;
    if (!ppLayout) { release_raw_handle(p.out_layout); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_child_vtbl, UMESHU_DXMT_KIND_D3D11_INPUT_LAYOUT, p.out_layout, self);
    if (!o) { release_raw_handle(p.out_layout); return E_OUTOFMEMORY; }
    *ppLayout = (UmeshuID3D11InputLayout*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_vs(
    UmeshuID3D11Device* self, const void* bytecode, SIZE_T len, void* linkage, UmeshuID3D11VertexShader** ppVS)
{
    (void)linkage;
    if (!bytecode || len == 0) return E_INVALIDARG;
    if (ppVS) *ppVS = NULL;
    umeshu_d3d11_create_shader_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.bytecode_ptr = (uint64_t)(uintptr_t)bytecode;
    p.bytecode_length = (uint64_t)len;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_VS, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_shader) return hr;
    if (!ppVS) { release_raw_handle(p.out_shader); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_child_vtbl, UMESHU_DXMT_KIND_D3D11_VERTEX_SHADER, p.out_shader, self);
    if (!o) { release_raw_handle(p.out_shader); return E_OUTOFMEMORY; }
    *ppVS = (UmeshuID3D11VertexShader*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_ps(
    UmeshuID3D11Device* self, const void* bytecode, SIZE_T len, void* linkage, UmeshuID3D11PixelShader** ppPS)
{
    (void)linkage;
    if (!bytecode || len == 0) return E_INVALIDARG;
    if (ppPS) *ppPS = NULL;
    umeshu_d3d11_create_shader_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.bytecode_ptr = (uint64_t)(uintptr_t)bytecode;
    p.bytecode_length = (uint64_t)len;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_PS, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_shader) return hr;
    if (!ppPS) { release_raw_handle(p.out_shader); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_child_vtbl, UMESHU_DXMT_KIND_D3D11_PIXEL_SHADER, p.out_shader, self);
    if (!o) { release_raw_handle(p.out_shader); return E_OUTOFMEMORY; }
    *ppPS = (UmeshuID3D11PixelShader*)o;
    return S_OK;
}

static HRESULT dev_create_shader_common(
    UmeshuID3D11Device* self, uint32_t opcode, uint32_t kind,
    const void* bytecode, SIZE_T len, void** ppShader)
{
    if (!bytecode || len == 0) return E_INVALIDARG;
    if (ppShader) *ppShader = NULL;
    umeshu_d3d11_create_shader_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.bytecode_ptr = (uint64_t)(uintptr_t)bytecode;
    p.bytecode_length = (uint64_t)len;
    HRESULT hr = umeshu_proxy_call(opcode, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_shader) return hr;
    if (!ppShader) { release_raw_handle(p.out_shader); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_child_vtbl, kind, p.out_shader, self);
    if (!o) { release_raw_handle(p.out_shader); return E_OUTOFMEMORY; }
    *ppShader = o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_gs(UmeshuID3D11Device* s, const void* b, SIZE_T l, void* c, void** o) {
    (void)c; return dev_create_shader_common(s, UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_GS, UMESHU_DXMT_KIND_D3D11_GEOM_SHADER, b, l, o);
}
static HRESULT UMESHU_STDCALL dev_create_hs(UmeshuID3D11Device* s, const void* b, SIZE_T l, void* c, void** o) {
    (void)c; return dev_create_shader_common(s, UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_HS, UMESHU_DXMT_KIND_D3D11_HULL_SHADER, b, l, o);
}
static HRESULT UMESHU_STDCALL dev_create_ds(UmeshuID3D11Device* s, const void* b, SIZE_T l, void* c, void** o) {
    (void)c; return dev_create_shader_common(s, UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DS, UMESHU_DXMT_KIND_D3D11_DOMAIN_SHADER, b, l, o);
}
static HRESULT UMESHU_STDCALL dev_create_cs(UmeshuID3D11Device* s, const void* b, SIZE_T l, void* c, void** o) {
    (void)c; return dev_create_shader_common(s, UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_CS, UMESHU_DXMT_KIND_D3D11_COMPUTE_SHADER, b, l, o);
}
static HRESULT UMESHU_STDCALL dev_create_gs_so_stub(UmeshuID3D11Device* s, const void* b, SIZE_T l, const void* d, UINT ne, const UINT* st, UINT ns, UINT rs, void* c, void** o) {
    (void)s;(void)b;(void)l;(void)d;(void)ne;(void)st;(void)ns;(void)rs;(void)c; if (o) *o = NULL; return E_NOTIMPL;
}
static HRESULT UMESHU_STDCALL dev_create_linkage_stub(UmeshuID3D11Device* s, void** o) { (void)s; if (o) *o = NULL; return E_NOTIMPL; }

static HRESULT UMESHU_STDCALL dev_create_blend(UmeshuID3D11Device* self, const UMESHU_D3D11_BLEND_DESC* desc, UmeshuID3D11BlendState** ppState) {
    if (!desc) return E_INVALIDARG;
    if (ppState) *ppState = NULL;
    umeshu_d3d11_create_blend_state_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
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
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_BLEND_STATE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_state) return hr;
    if (!ppState) { release_raw_handle(p.out_state); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_blend_vtbl, UMESHU_DXMT_KIND_D3D11_BLEND_STATE, p.out_state, self);
    if (!o) { release_raw_handle(p.out_state); return E_OUTOFMEMORY; }
    o->blend_desc = *desc;
    *ppState = (UmeshuID3D11BlendState*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_depth(UmeshuID3D11Device* self, const UMESHU_D3D11_DEPTH_STENCIL_DESC* desc, UmeshuID3D11DepthStencilState** ppState) {
    if (!desc) return E_INVALIDARG;
    if (ppState) *ppState = NULL;
    umeshu_d3d11_create_depth_state_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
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
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DEPTH_STATE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_state) return hr;
    if (!ppState) { release_raw_handle(p.out_state); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_depth_vtbl, UMESHU_DXMT_KIND_D3D11_DEPTH_STATE, p.out_state, self);
    if (!o) { release_raw_handle(p.out_state); return E_OUTOFMEMORY; }
    o->depth_desc = *desc;
    *ppState = (UmeshuID3D11DepthStencilState*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_raster(UmeshuID3D11Device* self, const UMESHU_D3D11_RASTERIZER_DESC* desc, UmeshuID3D11RasterizerState** ppState) {
    if (!desc) return E_INVALIDARG;
    if (ppState) *ppState = NULL;
    umeshu_d3d11_create_raster_state_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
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
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RASTER_STATE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_state) return hr;
    if (!ppState) { release_raw_handle(p.out_state); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_raster_vtbl, UMESHU_DXMT_KIND_D3D11_RASTER_STATE, p.out_state, self);
    if (!o) { release_raw_handle(p.out_state); return E_OUTOFMEMORY; }
    o->raster_desc = *desc;
    *ppState = (UmeshuID3D11RasterizerState*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_sampler(UmeshuID3D11Device* self, const UMESHU_D3D11_SAMPLER_DESC* desc, UmeshuID3D11SamplerState** ppState) {
    if (!desc) return E_INVALIDARG;
    if (ppState) *ppState = NULL;
    umeshu_d3d11_create_sampler_state_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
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
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_SAMPLER_STATE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_state) return hr;
    if (!ppState) { release_raw_handle(p.out_state); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_sampler_vtbl, UMESHU_DXMT_KIND_D3D11_SAMPLER_STATE, p.out_state, self);
    if (!o) { release_raw_handle(p.out_state); return E_OUTOFMEMORY; }
    o->sampler_desc = *desc;
    *ppState = (UmeshuID3D11SamplerState*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_query(UmeshuID3D11Device* self, const UMESHU_D3D11_QUERY_DESC* desc, UmeshuID3D11Query** ppQuery) {
    if (!desc) return E_INVALIDARG;
    if (ppQuery) *ppQuery = NULL;
    umeshu_d3d11_create_query_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.desc.query_type = desc->Query;
    p.desc.misc_flags = desc->MiscFlags;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_QUERY, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_query) return hr;
    if (!ppQuery) { release_raw_handle(p.out_query); return S_FALSE; }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_query_vtbl, UMESHU_DXMT_KIND_D3D11_QUERY, p.out_query, self);
    if (!o) { release_raw_handle(p.out_query); return E_OUTOFMEMORY; }
    o->query_desc = *desc;
    *ppQuery = (UmeshuID3D11Query*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_create_pred_stub(UmeshuID3D11Device* s, const UMESHU_D3D11_QUERY_DESC* d, void** o) { (void)s;(void)d; if (o) *o = NULL; return E_NOTIMPL; }
static HRESULT UMESHU_STDCALL dev_create_ctr_stub(UmeshuID3D11Device* s, const void* d, void** o) { (void)s;(void)d; if (o) *o = NULL; return E_NOTIMPL; }

static HRESULT UMESHU_STDCALL dev_create_deferred(UmeshuID3D11Device* self, UINT flags, UmeshuID3D11DeviceContext** ppCtx) {
    if (!ppCtx) return E_POINTER;
    *ppCtx = NULL;
    umeshu_d3d11_device_context_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.context_flags = flags;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_DEF_CONTEXT, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_context) return hr;
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_context_vtbl, UMESHU_DXMT_KIND_D3D11_CONTEXT, p.out_context, self);
    if (!o) { release_raw_handle(p.out_context); return E_OUTOFMEMORY; }
    o->context_type = 1u; /* D3D11_DEVICE_CONTEXT_DEFERRED */
    o->flags = flags;
    *ppCtx = (UmeshuID3D11DeviceContext*)o;
    return S_OK;
}

static HRESULT UMESHU_STDCALL dev_open_shared(
    UmeshuID3D11Device* self, HANDLE hResource, UmeshuRefIID riid, void** ppResource)
{
    if (!ppResource) return E_POINTER;
    *ppResource = NULL;
    if (!hResource || !riid) return E_INVALIDARG;

    umeshu_d3d11_device_open_shared_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.shared_handle = (uint64_t)(uintptr_t)hResource;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_OPEN_SHARED_RESOURCE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_resource) return hr;

    const void* vtbl = NULL;
    switch (p.out_resource_kind) {
        case UMESHU_DXMT_KIND_D3D11_BUFFER:    vtbl = &g_buffer_vtbl;    break;
        case UMESHU_DXMT_KIND_D3D11_TEXTURE1D: vtbl = &g_texture1d_vtbl; break;
        case UMESHU_DXMT_KIND_D3D11_TEXTURE2D: vtbl = &g_texture2d_vtbl; break;
        case UMESHU_DXMT_KIND_D3D11_TEXTURE3D: vtbl = &g_texture3d_vtbl; break;
        default:
            release_raw_handle(p.out_resource);
            return E_FAIL;
    }

    ProxyD3d11Object* o = alloc_d3d11_obj(vtbl, p.out_resource_kind, p.out_resource, self);
    if (!o) {
        release_raw_handle(p.out_resource);
        return E_OUTOFMEMORY;
    }
    if (p.out_resource_kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D) {
        UMESHU_D3D11_TEXTURE2D_DESC td;
        tex2d_get_desc((UmeshuID3D11Texture2D*)o, &td);
    } else if (p.out_resource_kind == UMESHU_DXMT_KIND_D3D11_BUFFER) {
        umeshu_d3d11_resource_info_params_t info;
        memset(&info, 0, sizeof(info));
        info.resource = p.out_resource;
        if (SUCCEEDED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_RESOURCE_GET_INFO, &info, (uint32_t)sizeof(info)))) {
            o->buf_desc.ByteWidth = info.buffer_desc.byte_width;
            o->buf_desc.Usage = info.buffer_desc.usage;
            o->buf_desc.BindFlags = info.buffer_desc.bind_flags;
            o->buf_desc.CPUAccessFlags = info.buffer_desc.cpu_access_flags;
            o->buf_desc.MiscFlags = info.buffer_desc.misc_flags;
            o->buf_desc.StructureByteStride = info.buffer_desc.structure_byte_stride;
        }
    }

    hr = child_qi(o, riid, ppResource);
    common_release(o);
    return hr;
}

static HRESULT UMESHU_STDCALL dev_check_format(UmeshuID3D11Device* self, UINT fmt, UINT* support) {
    if (!support) return E_POINTER;
    umeshu_d3d11_device_query_u32_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.input_value = fmt;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_FORMAT_SUPPORT, &p, (uint32_t)sizeof(p));
    *support = p.output_value;
    return hr;
}
static HRESULT UMESHU_STDCALL dev_check_msaa(UmeshuID3D11Device* self, UINT fmt, UINT sc, UINT* q) {
    if (!q) return E_POINTER;
    umeshu_d3d11_device_ms_quality_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.format = fmt;
    p.sample_count = sc;
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_MS_QUALITY, &p, (uint32_t)sizeof(p));
    *q = p.out_quality_levels;
    return hr;
}
static void    UMESHU_STDCALL dev_check_ctr_info(UmeshuID3D11Device* s, void* i) { (void)s; if (i) memset(i, 0, 12); }
static HRESULT UMESHU_STDCALL dev_check_ctr(UmeshuID3D11Device* s, const void* a, void* b, void* c, char* d, UINT* e, char* f, UINT* g, char* h, UINT* i) { (void)s;(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g;(void)h;(void)i; return E_NOTIMPL; }
static HRESULT UMESHU_STDCALL dev_check_feat(UmeshuID3D11Device* self, UINT feature, void* data, UINT sz) {
    if (!data || sz == 0) return E_INVALIDARG;
    umeshu_d3d11_device_check_feature_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.feature = feature;
    p.data_size = sz;
    p.data_ptr = (uint64_t)(uintptr_t)data;
    return umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CHECK_FEATURE_SUPPORT, &p, (uint32_t)sizeof(p));
}

static UINT UMESHU_STDCALL dev_get_feature_level(UmeshuID3D11Device* self) {
    return ((ProxyD3d11Object*)self)->feature_level;
}
static UINT UMESHU_STDCALL dev_get_creation_flags(UmeshuID3D11Device* self) {
    return ((ProxyD3d11Object*)self)->flags;
}
static HRESULT UMESHU_STDCALL dev_get_removed_reason(UmeshuID3D11Device* s) { (void)s; return S_OK; }

static void UMESHU_STDCALL dev_get_imm_context(UmeshuID3D11Device* self, UmeshuID3D11DeviceContext** ppCtx) {
    if (!ppCtx) return;
    *ppCtx = NULL;
    umeshu_d3d11_device_context_out_params_t p;
    memset(&p, 0, sizeof(p));
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    if (FAILED(umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_GET_IMM_CONTEXT, &p, (uint32_t)sizeof(p))) || !p.out_context) {
        return;
    }
    ProxyD3d11Object* o = alloc_d3d11_obj(&g_context_vtbl, UMESHU_DXMT_KIND_D3D11_CONTEXT, p.out_context, self);
    if (!o) { release_raw_handle(p.out_context); return; }
    o->context_type = 0u; /* D3D11_DEVICE_CONTEXT_IMMEDIATE */
    *ppCtx = (UmeshuID3D11DeviceContext*)o;
}

static HRESULT UMESHU_STDCALL dev_set_exc_mode(UmeshuID3D11Device* s, UINT f) { (void)s;(void)f; return S_OK; }
static UINT    UMESHU_STDCALL dev_get_exc_mode(UmeshuID3D11Device* s) { (void)s; return 0; }

static HRESULT UMESHU_STDCALL dev_create_state1_stub(UmeshuID3D11Device1* s, const void* desc, void** out) {
    (void)s; (void)desc;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static HRESULT UMESHU_STDCALL dev_open_by_name(UmeshuID3D11Device1* s, const WCHAR* name, DWORD access,
                                               UmeshuRefIID iid, void** out) {
    (void)s; (void)name; (void)access; (void)iid;
    if (out) *out = NULL;
    return E_NOTIMPL;
}
static HRESULT UMESHU_STDCALL dev_create_context_state(UmeshuID3D11Device1* self, UINT flags,
    const UINT* levels, UINT count, UINT sdk, UmeshuRefIID iid, UINT* chosen, UmeshuID3DDeviceContextState** out) {
    if (!out) return E_POINTER;
    *out = NULL;
    if (!levels || !count || count > 8 || !iid) return E_INVALIDARG;
    umeshu_d3d11_create_context_state_params_t p = {0};
    p.device = ((ProxyD3d11Object*)self)->base.handle;
    p.flags = flags;
    p.sdk_version = sdk;
    p.count = count;
    memcpy(p.levels, levels, count * sizeof(*levels));
    memcpy(p.emulated_iid, iid, sizeof(p.emulated_iid));
    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_CONTEXT_STATE, &p, sizeof(p));
    if (FAILED(hr) || !p.out_state) return FAILED(hr) ? hr : E_FAIL;
    ProxyD3d11Object* obj = alloc_d3d11_obj(&g_child_vtbl, UMESHU_DXMT_KIND_D3D11_CONTEXT_STATE, p.out_state, self);
    if (!obj) { release_raw_handle(p.out_state); return E_OUTOFMEMORY; }
    if (chosen) *chosen = p.chosen_level;
    *out = (UmeshuID3DDeviceContextState*)obj;
    return S_OK;
}

static const UmeshuID3D11Device1Vtbl g_device_vtbl = {
    dev_qi,
    (ULONG (UMESHU_STDCALL *)(UmeshuID3D11Device*))common_addref,
    (ULONG (UMESHU_STDCALL *)(UmeshuID3D11Device*))common_release,
    dev_create_buffer, dev_create_tex1d, dev_create_tex2d, dev_create_tex3d,
    dev_create_srv, dev_create_uav, dev_create_rtv, dev_create_dsv,
    dev_create_input_layout, dev_create_vs, dev_create_gs, dev_create_gs_so_stub,
    dev_create_ps, dev_create_hs, dev_create_ds, dev_create_cs,
    dev_create_linkage_stub, dev_create_blend, dev_create_depth, dev_create_raster,
    dev_create_sampler, dev_create_query, dev_create_pred_stub, dev_create_ctr_stub,
    dev_create_deferred, dev_open_shared, dev_check_format, dev_check_msaa,
    dev_check_ctr_info, dev_check_ctr, dev_check_feat,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Device*, UmeshuRefIID, UINT*, void*))child_get_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Device*, UmeshuRefIID, UINT, const void*))child_set_priv,
    (HRESULT (UMESHU_STDCALL *)(UmeshuID3D11Device*, UmeshuRefIID, const void*))child_set_privi,
    dev_get_feature_level, dev_get_creation_flags, dev_get_removed_reason,
    dev_get_imm_context, dev_set_exc_mode, dev_get_exc_mode,
    dev_get_imm_context, dev_create_deferred, dev_create_state1_stub, dev_create_state1_stub,
    dev_create_context_state, dev_open_shared, dev_open_by_name,
};

/* The D3D10 proxy owns this inner interface. All public references
 * delegate to its controlling IUnknown, including the DXGI tear-off. */
UMESHU_DLL_EXPORT UmeshuID3D11Device* umeshu_wrap_d3d11_device(
    UmeshuIUnknown* outer, umeshu_dxmt_handle_t handle, UINT flags, UINT level) {
    ProxyD3d11Object* obj = alloc_d3d11_obj(&g_device_vtbl, umeshu_dxmt_handle_kind(handle), handle, NULL);
    if (!obj) return NULL;
    obj->base.owner_device = outer;
    obj->flags = flags;
    obj->feature_level = level;
    return (UmeshuID3D11Device*)obj;
}

/* ---------- DLL entry points ---------- */

static HRESULT create_device_internal(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    const UINT* pFeatureLevels,
    UINT featureLevels,
    UINT sdkVersion,
    const UMESHU_DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
    UmeshuIDXGISwapChain** ppSwapChain,
    UmeshuID3D11Device** ppDevice,
    UINT* pFeatureLevel,
    UmeshuID3D11DeviceContext** ppImmediateContext)
{
    (void)software;
    if (ppDevice) *ppDevice = NULL;
    if (ppImmediateContext) *ppImmediateContext = NULL;
    if (ppSwapChain) *ppSwapChain = NULL;
    if (pFeatureLevel) *pFeatureLevel = 0;

    if (ppSwapChain && !pSwapChainDesc) return E_INVALIDARG;

    umeshu_d3d11_create_device_params_t p;
    memset(&p, 0, sizeof(p));
    p.adapter = umeshu_proxy_get_handle(pAdapter, UMESHU_DXMT_KIND_DXGI_ADAPTER);
    p.driver_type = driverType;
    p.flags = flags;
    p.sdk_version = sdkVersion;
    if (pFeatureLevels && featureLevels > 0) {
        p.feature_level_count = featureLevels > 8u ? 8u : featureLevels;
        for (uint32_t i = 0; i < p.feature_level_count; i++) {
            p.feature_levels[i] = pFeatureLevels[i];
        }
    }
    if (ppSwapChain && pSwapChainDesc) {
        p.create_swapchain = 1;
        p.swapchain_desc.buffer_desc.width = pSwapChainDesc->BufferDesc.Width;
        p.swapchain_desc.buffer_desc.height = pSwapChainDesc->BufferDesc.Height;
        p.swapchain_desc.buffer_desc.refresh_rate.numerator = pSwapChainDesc->BufferDesc.RefreshRate.Numerator;
        p.swapchain_desc.buffer_desc.refresh_rate.denominator = pSwapChainDesc->BufferDesc.RefreshRate.Denominator;
        p.swapchain_desc.buffer_desc.format = pSwapChainDesc->BufferDesc.Format;
        p.swapchain_desc.buffer_desc.scanline_ordering = pSwapChainDesc->BufferDesc.ScanlineOrdering;
        p.swapchain_desc.buffer_desc.scaling = pSwapChainDesc->BufferDesc.Scaling;
        p.swapchain_desc.sample_desc.count = pSwapChainDesc->SampleDesc.Count;
        p.swapchain_desc.sample_desc.quality = pSwapChainDesc->SampleDesc.Quality;
        p.swapchain_desc.buffer_usage = pSwapChainDesc->BufferUsage;
        p.swapchain_desc.buffer_count = pSwapChainDesc->BufferCount;
        p.swapchain_desc.output_window = (uint64_t)(uintptr_t)pSwapChainDesc->OutputWindow;
        p.swapchain_desc.windowed = pSwapChainDesc->Windowed ? 1u : 0u;
        p.swapchain_desc.swap_effect = pSwapChainDesc->SwapEffect;
        p.swapchain_desc.flags = pSwapChainDesc->Flags;
        umeshu_query_hwnd_size(pSwapChainDesc->OutputWindow, &p.swapchain_desc.client_width, &p.swapchain_desc.client_height);
        if (p.swapchain_desc.client_width == 0) p.swapchain_desc.client_width = pSwapChainDesc->BufferDesc.Width;
        if (p.swapchain_desc.client_height == 0) p.swapchain_desc.client_height = pSwapChainDesc->BufferDesc.Height;
    }

    HRESULT hr = umeshu_proxy_call(UMESHU_DXMT_OP_D3D11_CREATE_DEVICE, &p, (uint32_t)sizeof(p));
    if (FAILED(hr) || !p.out_device) return hr;

    if (pFeatureLevel) *pFeatureLevel = p.out_feature_level;

    ProxyD3d11Object* dev = NULL;
    if (ppDevice || ppImmediateContext || ppSwapChain) {
        dev = alloc_d3d11_obj(&g_device_vtbl, UMESHU_DXMT_KIND_D3D11_DEVICE, p.out_device, NULL);
        if (!dev) {
            release_raw_handle(p.out_swapchain);
            release_raw_handle(p.out_context);
            release_raw_handle(p.out_device);
            return E_OUTOFMEMORY;
        }
        dev->flags = flags;
        dev->feature_level = p.out_feature_level;
        if (ppDevice) *ppDevice = (UmeshuID3D11Device*)dev;
    } else {
        release_raw_handle(p.out_device);
    }

    if (ppImmediateContext && p.out_context) {
        ProxyD3d11Object* ctx = alloc_d3d11_obj(
            &g_context_vtbl, UMESHU_DXMT_KIND_D3D11_CONTEXT, p.out_context, (UmeshuID3D11Device*)dev);
        if (!ctx) {
            release_raw_handle(p.out_context);
            release_raw_handle(p.out_swapchain);
            if (dev) ((UmeshuID3D11Device*)dev)->lpVtbl->Release((UmeshuID3D11Device*)dev);
            if (ppDevice) *ppDevice = NULL;
            return E_OUTOFMEMORY;
        }
        ctx->context_type = 0u;
        *ppImmediateContext = (UmeshuID3D11DeviceContext*)ctx;
    } else if (p.out_context) {
        release_raw_handle(p.out_context);
    }

    if (ppSwapChain && p.out_swapchain) {
        *ppSwapChain = wrap_swapchain_cross_dll(p.out_swapchain, (UmeshuID3D11Device*)dev);
        if (!*ppSwapChain) {
            release_raw_handle(p.out_swapchain);
            if (ppImmediateContext && *ppImmediateContext) {
                (*ppImmediateContext)->lpVtbl->Release(*ppImmediateContext);
                *ppImmediateContext = NULL;
            }
            if (dev) ((UmeshuID3D11Device*)dev)->lpVtbl->Release((UmeshuID3D11Device*)dev);
            if (ppDevice) *ppDevice = NULL;
            return E_OUTOFMEMORY;
        }
    } else if (p.out_swapchain) {
        release_raw_handle(p.out_swapchain);
    }

    if (!ppDevice && dev) common_release(dev);
    return S_OK;
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL D3D11CoreCreateDevice(
    UmeshuIDXGIFactory1* factory, UmeshuIDXGIAdapter1* adapter, UINT flags,
    const UINT* levels, UINT level_count, UmeshuID3D11Device** device)
{
    if (!factory || !adapter || !device) return E_INVALIDARG;
    return create_device_internal(adapter, UMESHU_D3D_DRIVER_TYPE_UNKNOWN, NULL, flags,
        levels, level_count, UMESHU_D3D11_SDK_VERSION, NULL, NULL, device, NULL, NULL);
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL D3D11CreateDevice(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    const UINT* pFeatureLevels,
    UINT featureLevels,
    UINT sdkVersion,
    UmeshuID3D11Device** ppDevice,
    UINT* pFeatureLevel,
    UmeshuID3D11DeviceContext** ppImmediateContext)
{
    return create_device_internal(
        pAdapter, driverType, software, flags, pFeatureLevels, featureLevels, sdkVersion,
        NULL, NULL, ppDevice, pFeatureLevel, ppImmediateContext);
}

UMESHU_DLL_EXPORT HRESULT UMESHU_STDCALL D3D11CreateDeviceAndSwapChain(
    UmeshuIDXGIAdapter1* pAdapter,
    UINT driverType,
    HMODULE software,
    UINT flags,
    const UINT* pFeatureLevels,
    UINT featureLevels,
    UINT sdkVersion,
    const UMESHU_DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
    UmeshuIDXGISwapChain** ppSwapChain,
    UmeshuID3D11Device** ppDevice,
    UINT* pFeatureLevel,
    UmeshuID3D11DeviceContext** ppImmediateContext)
{
    return create_device_internal(
        pAdapter, driverType, software, flags, pFeatureLevels, featureLevels, sdkVersion,
        pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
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
