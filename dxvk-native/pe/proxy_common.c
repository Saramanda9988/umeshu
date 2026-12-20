#include "proxy_common.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <pthread.h>
#endif

#if defined(_WIN32) && !defined(UMESHU_DXVK_HOST_TEST)
typedef int32_t (__cdecl *pfn_bridge_call_t)(void* params);
static INIT_ONCE g_bridge_once = INIT_ONCE_STATIC_INIT;
static pfn_bridge_call_t g_bridge_call = NULL;

static BOOL CALLBACK load_bridge_once(PINIT_ONCE once, PVOID param, PVOID* ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    HMODULE mod = LoadLibraryA("dxvk_native.dll");
    if (mod) {
        g_bridge_call = (pfn_bridge_call_t)(void*)GetProcAddress(mod, "umeshu_dxvk_bridge_call");
    }
    return TRUE;
}
#endif

int32_t umeshu_proxy_call(uint32_t opcode, void* params, uint32_t struct_size) {
    if (!params || struct_size < sizeof(umeshu_dxvk_call_header_t)) {
        return E_INVALIDARG;
    }
    umeshu_dxvk_call_header_t* hdr = (umeshu_dxvk_call_header_t*)params;
    hdr->abi_version = UMESHU_DXVK_ABI_VERSION;
    hdr->opcode = opcode;
    hdr->struct_size = struct_size;
    hdr->hresult = E_FAIL;

#if defined(UMESHU_DXVK_HOST_TEST)
    return umeshu_dxvk_native_dispatch(params);
#elif defined(_WIN32)
    InitOnceExecuteOnce(&g_bridge_once, load_bridge_once, NULL, NULL);
    if (!g_bridge_call) {
        hdr->hresult = E_FAIL;
        return E_FAIL;
    }
    return g_bridge_call(params);
#else
    return umeshu_dxvk_native_dispatch(params);
#endif
}

int32_t umeshu_proxy_inc_ref(volatile int32_t* ref) {
#if defined(_WIN32)
    return (int32_t)InterlockedIncrement((volatile LONG*)ref);
#else
    return __atomic_add_fetch(ref, 1, __ATOMIC_ACQ_REL);
#endif
}

int32_t umeshu_proxy_dec_ref(volatile int32_t* ref) {
#if defined(_WIN32)
    return (int32_t)InterlockedDecrement((volatile LONG*)ref);
#else
    return __atomic_sub_fetch(ref, 1, __ATOMIC_ACQ_REL);
#endif
}

umeshu_dxvk_handle_t umeshu_proxy_get_handle(const void* com_obj, uint32_t expected_kind) {
    if (!com_obj) return UMESHU_DXVK_HANDLE_INVALID;
    const UmeshuProxyBase* base = (const UmeshuProxyBase*)com_obj;
    if (base->magic != UMESHU_PROXY_MAGIC) return UMESHU_DXVK_HANDLE_INVALID;
    if (expected_kind != UMESHU_DXVK_KIND_NONE && base->kind != expected_kind) {
        return UMESHU_DXVK_HANDLE_INVALID;
    }
    return base->handle;
}

ULONG umeshu_proxy_release_base(UmeshuProxyBase* base) {
    if (!base) return 0;
    int32_t rc = umeshu_proxy_dec_ref(&base->refcount);
    if (rc <= 0) {
        if (base->kind == UMESHU_DXVK_KIND_D3D11_BUFFER ||
            base->kind == UMESHU_DXVK_KIND_D3D11_TEXTURE2D ||
            base->kind == UMESHU_DXVK_KIND_D3D10_BUFFER ||
            base->kind == UMESHU_DXVK_KIND_D3D10_TEXTURE2D ||
            base->kind == UMESHU_DXVK_KIND_D3D9_VERTEX_BUFFER ||
            base->kind == UMESHU_DXVK_KIND_D3D9_INDEX_BUFFER ||
            base->kind == UMESHU_DXVK_KIND_D3D9_SURFACE ||
            base->kind == UMESHU_DXVK_KIND_D3D9_TEXTURE ||
            base->kind == UMESHU_DXVK_KIND_D3D8_VERTEX_BUFFER ||
            base->kind == UMESHU_DXVK_KIND_D3D8_INDEX_BUFFER ||
            base->kind == UMESHU_DXVK_KIND_D3D8_SURFACE ||
            base->kind == UMESHU_DXVK_KIND_D3D8_TEXTURE) {
            umeshu_bounce_release_for_resource(base->handle);
        }
        if (base->handle != UMESHU_DXVK_HANDLE_INVALID) {
            umeshu_dxvk_ref_params_t p;
            memset(&p, 0, sizeof(p));
            p.handle = base->handle;
            umeshu_proxy_call(UMESHU_DXVK_OP_RELEASE, &p, (uint32_t)sizeof(p));
            base->handle = UMESHU_DXVK_HANDLE_INVALID;
        }
        base->magic = 0;
        free(base);
        return 0;
    }
    return (ULONG)rc;
}

/*
 * Bounce buffer cache for Map/Unmap.
 * Keeps per-(resource, subresource) 32-bit-accessible guest staging memory so
 * repeated dynamic Map/Unmap calls reuse the same allocation without churn.
 */
#define UMESHU_BOUNCE_SLOTS 64

typedef struct UmeshuBounceSlot {
    umeshu_dxvk_handle_t resource;
    uint32_t subresource;
    void*    ptr;
    size_t   capacity;
} UmeshuBounceSlot;

static UmeshuBounceSlot g_bounce_slots[UMESHU_BOUNCE_SLOTS];

#if defined(_WIN32)
static SRWLOCK g_bounce_lock = SRWLOCK_INIT;
static void bounce_lock(void) { AcquireSRWLockExclusive(&g_bounce_lock); }
static void bounce_unlock(void) { ReleaseSRWLockExclusive(&g_bounce_lock); }
static void* bounce_alloc(size_t bytes) {
    return VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}
static void bounce_free(void* ptr) {
    if (ptr) VirtualFree(ptr, 0, MEM_RELEASE);
}
#else
static pthread_mutex_t g_bounce_lock = PTHREAD_MUTEX_INITIALIZER;
static void bounce_lock(void) { pthread_mutex_lock(&g_bounce_lock); }
static void bounce_unlock(void) { pthread_mutex_unlock(&g_bounce_lock); }
static void* bounce_alloc(size_t bytes) { return calloc(1, bytes); }
static void bounce_free(void* ptr) { free(ptr); }
#endif

void* umeshu_bounce_acquire(
    umeshu_dxvk_handle_t resource,
    uint32_t subresource,
    size_t min_bytes,
    size_t* out_capacity)
{
    if (min_bytes == 0) min_bytes = 4096;
    size_t alloc_bytes = (min_bytes + 4095u) & ~(size_t)4095u;
    if (alloc_bytes < min_bytes) alloc_bytes = min_bytes;

    bounce_lock();
    int free_idx = -1;
    for (int i = 0; i < UMESHU_BOUNCE_SLOTS; i++) {
        if (g_bounce_slots[i].resource == resource &&
            g_bounce_slots[i].subresource == subresource &&
            g_bounce_slots[i].ptr != NULL) {
            if (g_bounce_slots[i].capacity < min_bytes) {
                void* next = bounce_alloc(alloc_bytes);
                if (!next) {
                    bounce_unlock();
                    return NULL;
                }
                bounce_free(g_bounce_slots[i].ptr);
                g_bounce_slots[i].ptr = next;
                g_bounce_slots[i].capacity = alloc_bytes;
            }
            void* p = g_bounce_slots[i].ptr;
            if (out_capacity) *out_capacity = g_bounce_slots[i].capacity;
            bounce_unlock();
            return p;
        }
        if (free_idx < 0 && g_bounce_slots[i].ptr == NULL) {
            free_idx = i;
        }
    }

    if (free_idx < 0) {
        free_idx = 0;
        bounce_free(g_bounce_slots[0].ptr);
        g_bounce_slots[0].ptr = NULL;
        g_bounce_slots[0].capacity = 0;
        g_bounce_slots[0].resource = UMESHU_DXVK_HANDLE_INVALID;
    }

    void* mem = bounce_alloc(alloc_bytes);
    if (!mem) {
        bounce_unlock();
        return NULL;
    }
    g_bounce_slots[free_idx].resource = resource;
    g_bounce_slots[free_idx].subresource = subresource;
    g_bounce_slots[free_idx].ptr = mem;
    g_bounce_slots[free_idx].capacity = alloc_bytes;
    if (out_capacity) *out_capacity = alloc_bytes;
    bounce_unlock();
    return mem;
}

void umeshu_bounce_release_for_resource(umeshu_dxvk_handle_t resource) {
    if (resource == UMESHU_DXVK_HANDLE_INVALID) return;
    bounce_lock();
    for (int i = 0; i < UMESHU_BOUNCE_SLOTS; i++) {
        if (g_bounce_slots[i].resource == resource && g_bounce_slots[i].ptr != NULL) {
            bounce_free(g_bounce_slots[i].ptr);
            g_bounce_slots[i].ptr = NULL;
            g_bounce_slots[i].capacity = 0;
            g_bounce_slots[i].resource = UMESHU_DXVK_HANDLE_INVALID;
            g_bounce_slots[i].subresource = 0;
        }
    }
    bounce_unlock();
}

int umeshu_bounce_force_enabled(void) {
    const char* v = getenv("UMESHU_DXVK_FORCE_BOUNCE");
    return (v && v[0] == '1') ? 1 : 0;
}

void umeshu_query_hwnd_size(HWND hwnd, uint32_t* out_w, uint32_t* out_h) {
    uint32_t w = 0, h = 0;
#if defined(_WIN32)
    if (hwnd) {
        RECT r;
        if (GetClientRect(hwnd, &r)) {
            if (r.right > r.left) w = (uint32_t)(r.right - r.left);
            if (r.bottom > r.top) h = (uint32_t)(r.bottom - r.top);
        }
    }
#else
    (void)hwnd;
#endif
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
}

static umeshu_d3d10_tex2d_wrap_fn_t g_d3d10_tex2d_wrapper = NULL;

void umeshu_register_d3d10_tex2d_wrapper(umeshu_d3d10_tex2d_wrap_fn_t fn) {
    g_d3d10_tex2d_wrapper = fn;
}

umeshu_d3d10_tex2d_wrap_fn_t umeshu_get_d3d10_tex2d_wrapper(void) {
    return g_d3d10_tex2d_wrapper;
}
