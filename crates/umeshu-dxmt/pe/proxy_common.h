#ifndef UMESHU_DXMT_PROXY_COMMON_H
#define UMESHU_DXMT_PROXY_COMMON_H

/*
 * Shared internals for the x86 32-bit PE COM proxy DLLs (dxgi.dll, d3d11.dll)
 * and the host-side COM E2E test runner.
 *
 * Every COM proxy object begins with UmeshuProxyBase so generic handle
 * extraction, AddRef/Release, and cross-DLL object wrapping (e.g.
 * IDXGISwapChain::GetBuffer -> ID3D11Texture2D, D3D11CreateDeviceAndSwapChain
 * -> IDXGISwapChain) stay simple and safe.
 */

#include "umeshu_dxmt_abi.h"
#include "umeshu_dxmt_d3d11_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UMESHU_PROXY_MAGIC 0x554D4458u /* "UMDX" */

typedef struct UmeshuSurfaceDC {
    HDC hdc;
    void* bitmap;
    void* previous;
    umeshu_dxmt_dib_t dib;
    uint32_t token;
} UmeshuSurfaceDC;

HRESULT umeshu_dc_create(UmeshuSurfaceDC* dc, uint32_t width, uint32_t height);
void umeshu_dc_flush(void);
void umeshu_dc_destroy(UmeshuSurfaceDC* dc);

typedef struct UmeshuProxyBase {
    const void* lpVtbl;
    uint32_t magic;
    uint32_t kind;
    volatile int32_t refcount;
    umeshu_dxmt_handle_t handle;
    void* owner_device; /* optional cached proxy pointer (unowned or refcounted) */
    UmeshuSurfaceDC dc;
} UmeshuProxyBase;

#ifdef UMESHU_DXMT_HOST_TEST
/* Per-thread dispatch override for counting and fault injection in COM tests. */
extern _Thread_local int32_t (*umeshu_test_dispatch)(void*);
#endif

/* Initialize ABI call header and invoke the ARM64 Unix backend. */
int32_t umeshu_proxy_call(uint32_t opcode, void* params, uint32_t struct_size);

void umeshu_pack_dirty_region(umeshu_d3d_dirty_region_t* out, const RGNDATA* dirty);
HRESULT umeshu_pack_present1(umeshu_dxgi_swapchain_present_params_t* out, const void* params);

/* Generic atomic refcount helpers */
int32_t umeshu_proxy_inc_ref(volatile int32_t* ref);
int32_t umeshu_proxy_dec_ref(volatile int32_t* ref);

/* Extract opaque ARM64 backend handle from any Umeshu COM proxy pointer. */
umeshu_dxmt_handle_t umeshu_proxy_get_handle(const void* com_obj, uint32_t expected_kind);

/* Generic Release helper: decrements proxy refcount and releases backend handle on 0. */
ULONG umeshu_proxy_release_base(UmeshuProxyBase* base);

/* x86-accessible Map/Unmap bounce buffer pool (for >4GiB ARM64 mapped VAs). */
void* umeshu_bounce_acquire(umeshu_dxmt_handle_t resource, uint32_t subresource, size_t min_bytes, size_t* out_capacity);
void  umeshu_bounce_unlock(umeshu_dxmt_handle_t resource, uint32_t subresource);
void  umeshu_bounce_release_for_resource(umeshu_dxmt_handle_t resource);
int   umeshu_bounce_force_enabled(void);

/* Cross-module proxy wrap helpers (linked together in host tests or via GetProcAddress on Win32). */
UmeshuIDXGISwapChain* umeshu_wrap_dxgi_swapchain(umeshu_dxmt_handle_t handle, UmeshuID3D11Device* device);
UmeshuIDXGIAdapter1*  umeshu_wrap_dxgi_adapter(umeshu_dxmt_handle_t handle);
UmeshuID3D11Device* umeshu_wrap_d3d11_device(UmeshuIUnknown* outer, umeshu_dxmt_handle_t handle, UINT flags, UINT level);
UmeshuID3D11Texture2D* umeshu_wrap_d3d11_texture2d(umeshu_dxmt_handle_t handle, UmeshuID3D11Device* device);

/* Optional host-test cross-module texture wrapper hook for D3D10 (used by dxgi_proxy.c). */
typedef void* (*umeshu_d3d10_tex2d_wrap_fn_t)(umeshu_dxmt_handle_t handle, void* device);
void umeshu_register_d3d10_tex2d_wrapper(umeshu_d3d10_tex2d_wrap_fn_t fn);
umeshu_d3d10_tex2d_wrap_fn_t umeshu_get_d3d10_tex2d_wrapper(void);

/* Cached client rect query for an HWND (works on Win32 and returns fallback on host tests). */
void umeshu_query_hwnd_size(HWND hwnd, uint32_t* out_w, uint32_t* out_h);

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_DXMT_PROXY_COMMON_H */
