#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "proxy_common.h"
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#elif defined(__linux__)
#include <sys/uio.h>
#include <unistd.h>
#endif

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <pthread.h>
#endif

#if defined(_WIN32) && !defined(UMESHU_DXMT_HOST_TEST)
typedef int32_t (__cdecl *pfn_bridge_call_t)(void* params);
static INIT_ONCE g_bridge_once = INIT_ONCE_STATIC_INIT;
static pfn_bridge_call_t g_bridge_call = NULL;

static BOOL CALLBACK load_bridge_once(PINIT_ONCE once, PVOID param, PVOID* ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    HMODULE mod = LoadLibraryA("dxmt_native.dll");
    if (mod) {
        g_bridge_call = (pfn_bridge_call_t)(void*)GetProcAddress(mod, "umeshu_dxmt_bridge_call");
    }
    return TRUE;
}
#endif

#ifdef UMESHU_DXMT_HOST_TEST
_Thread_local int32_t (*umeshu_test_dispatch)(void*);
#endif

_Static_assert(sizeof(RECT) == sizeof(umeshu_d3d11_rect_t), "RECT layout");
_Static_assert(sizeof(RGNDATAHEADER) == 32, "RGNDATA header");
_Static_assert(sizeof(UMESHU_DXGI_PRESENT_PARAMETERS) == 4 * sizeof(void*), "Present1 arguments");

/* Snapshot caller memory once. Never traverse a variable-sized RGNDATA payload. */
static int read_present_arg(void* out, const void* src, size_t size) {
    if (!src || (uintptr_t)src > UINTPTR_MAX - size) return 0;
#if defined(_WIN32)
    SIZE_T copied;
    return ReadProcessMemory(GetCurrentProcess(), src, out, size, &copied) && copied == size;
#elif defined(__APPLE__)
    mach_vm_size_t copied;
    return mach_vm_read_overwrite(mach_task_self(), (uintptr_t)src, size, (uintptr_t)out, &copied)
        == KERN_SUCCESS && copied == size;
#elif defined(__linux__)
    struct iovec local = {out, size}, remote = {(void*)src, size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)size;
#else
    memcpy(out, src, size);
    return 1;
#endif
}

static int valid_rect(const umeshu_d3d11_rect_t* r) {
    return r->left >= 0 && r->top >= 0 && r->left < r->right && r->top < r->bottom;
}

void umeshu_pack_dirty_region(umeshu_d3d_dirty_region_t* out, const RGNDATA* dirty) {
    RGNDATAHEADER h;
    if (!dirty || !read_present_arg(&h, dirty, sizeof(h)) || h.dwSize != sizeof(h) ||
        h.iType != 1 || !h.nCount || h.nCount > UINT32_MAX / sizeof(RECT) ||
        (h.nRgnSize && h.nRgnSize < h.nCount * sizeof(RECT))) return;
    umeshu_d3d11_rect_t bounds = {h.rcBound.left, h.rcBound.top, h.rcBound.right, h.rcBound.bottom};
    if (valid_rect(&bounds)) *out = (umeshu_d3d_dirty_region_t){1, 0, bounds};
}

HRESULT umeshu_pack_present1(umeshu_dxgi_swapchain_present_params_t* out, const void* params) {
    UMESHU_DXGI_PRESENT_PARAMETERS p;
    out->present1 = 1;
    if (!params) return S_OK;
    if (!read_present_arg(&p, params, sizeof(p)) || p.DirtyRectsCount > UMESHU_DXMT_MAX_DIRTY_RECTS ||
        !!p.pScrollRect != !!p.pScrollOffset) return E_INVALIDARG;
    if (p.DirtyRectsCount) {
        if (!read_present_arg(out->dirty, p.pDirtyRects, p.DirtyRectsCount * sizeof(RECT))) return E_INVALIDARG;
        for (UINT i = 0; i < p.DirtyRectsCount; ++i)
            if (!valid_rect(&out->dirty[i])) return E_INVALIDARG;
        out->dirty_count = p.DirtyRectsCount;
    }
    if (p.pScrollRect) {
        POINT offset;
        if (!read_present_arg(&out->scroll, p.pScrollRect, sizeof(RECT)) || !valid_rect(&out->scroll) ||
            !read_present_arg(&offset, p.pScrollOffset, sizeof(offset))) return E_INVALIDARG;
        out->has_scroll = 1;
        out->scroll_x = offset.x;
        out->scroll_y = offset.y;
    }
    return S_OK;
}

int32_t umeshu_proxy_call(uint32_t opcode, void* params, uint32_t struct_size) {
    if (!params || struct_size < sizeof(umeshu_dxmt_call_header_t)) {
        return E_INVALIDARG;
    }
    umeshu_dxmt_call_header_t* hdr = (umeshu_dxmt_call_header_t*)params;
    hdr->abi_version = UMESHU_DXMT_ABI_VERSION;
    hdr->opcode = opcode;
    hdr->struct_size = struct_size;
    hdr->hresult = E_FAIL;

#if defined(UMESHU_DXMT_HOST_TEST)
    if (umeshu_test_dispatch) return umeshu_test_dispatch(params);
    return umeshu_dxmt_native_dispatch(params);
#elif defined(_WIN32)
    InitOnceExecuteOnce(&g_bridge_once, load_bridge_once, NULL, NULL);
    if (!g_bridge_call) {
        hdr->hresult = E_FAIL;
        return E_FAIL;
    }
    return g_bridge_call(params);
#else
    return umeshu_dxmt_native_dispatch(params);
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

umeshu_dxmt_handle_t umeshu_proxy_get_handle(const void* com_obj, uint32_t expected_kind) {
    if (!com_obj) return UMESHU_DXMT_HANDLE_INVALID;
    const UmeshuProxyBase* base = (const UmeshuProxyBase*)com_obj;
    if (base->magic != UMESHU_PROXY_MAGIC) return UMESHU_DXMT_HANDLE_INVALID;
    if (expected_kind != UMESHU_DXMT_KIND_NONE && base->kind != expected_kind) {
        return UMESHU_DXMT_HANDLE_INVALID;
    }
    return base->handle;
}

ULONG umeshu_proxy_release_base(UmeshuProxyBase* base) {
    if (!base) return 0;
    int32_t rc = umeshu_proxy_dec_ref(&base->refcount);
    if (rc <= 0) {
        if (base->kind == UMESHU_DXMT_KIND_D3D11_BUFFER ||
            base->kind == UMESHU_DXMT_KIND_D3D11_TEXTURE2D ||
            base->kind == UMESHU_DXMT_KIND_D3D10_BUFFER ||
            base->kind == UMESHU_DXMT_KIND_D3D10_TEXTURE2D ||
            base->kind == UMESHU_DXMT_KIND_D3D9_VERTEX_BUFFER ||
            base->kind == UMESHU_DXMT_KIND_D3D9_INDEX_BUFFER ||
            base->kind == UMESHU_DXMT_KIND_D3D9_SURFACE ||
            base->kind == UMESHU_DXMT_KIND_D3D9_TEXTURE ||
            base->kind == UMESHU_DXMT_KIND_D3D8_VERTEX_BUFFER ||
            base->kind == UMESHU_DXMT_KIND_D3D8_INDEX_BUFFER ||
            base->kind == UMESHU_DXMT_KIND_D3D8_SURFACE ||
            base->kind == UMESHU_DXMT_KIND_D3D8_TEXTURE) {
            umeshu_bounce_release_for_resource(base->handle);
        }
        if (base->handle != UMESHU_DXMT_HANDLE_INVALID) {
            umeshu_dxmt_ref_params_t p;
            memset(&p, 0, sizeof(p));
            p.handle = base->handle;
            umeshu_proxy_call(UMESHU_DXMT_OP_RELEASE, &p, (uint32_t)sizeof(p));
            base->handle = UMESHU_DXMT_HANDLE_INVALID;
        }
        umeshu_dc_destroy(&base->dc);
        base->magic = 0;
        free(base);
        return 0;
    }
    return (ULONG)rc;
}

/*
 * Bounce buffer cache for Map/Unmap and Lock/Unlock.
 *
 * Keeps per-(resource, subresource) 32-bit-accessible guest staging memory so
 * repeated dynamic Map/Unmap calls reuse the same allocation without churn.
 *
 * Active (currently locked) slots are pinned via active_locks > 0 and are NEVER
 * evicted; the slot array grows dynamically when a game holds >64 simultaneous
 * locks. Unlocked (idle) slots are trimmed in LRU order to bound 32-bit VA use.
 */
#define UMESHU_BOUNCE_INITIAL_SLOTS  64u
#define UMESHU_BOUNCE_IDLE_MAX_SLOTS 64u
/* Accommodate multi-frame 1080p BGRA video staging rings (e.g. 6 x 8 MiB = 48 MiB)
 * plus dynamic vertex/constant buffers without LRU thrashing on every video frame.
 * Active resources release their slots immediately on COM Release. */
#define UMESHU_BOUNCE_IDLE_MAX_BYTES ((size_t)(96u * 1024u * 1024u))

typedef struct UmeshuBounceSlot {
    umeshu_dxmt_handle_t resource;
    uint32_t subresource;
    void*    ptr;
    size_t   capacity;
    uint32_t active_locks;
    uint64_t last_used;
} UmeshuBounceSlot;

static UmeshuBounceSlot* g_bounce_slots = NULL;
static size_t g_bounce_slot_cap = 0;
static uint64_t g_bounce_tick = 0;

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

static int bounce_ensure_capacity_locked(size_t needed) {
    if (needed <= g_bounce_slot_cap) {
        return 1;
    }
    size_t new_cap = g_bounce_slot_cap ? (g_bounce_slot_cap * 2u) : UMESHU_BOUNCE_INITIAL_SLOTS;
    while (new_cap < needed) {
        if (new_cap > (SIZE_MAX / 2u)) {
            return 0;
        }
        new_cap *= 2u;
    }
    UmeshuBounceSlot* grown = (UmeshuBounceSlot*)realloc(g_bounce_slots, new_cap * sizeof(UmeshuBounceSlot));
    if (!grown) {
        return 0;
    }
    memset(grown + g_bounce_slot_cap, 0, (new_cap - g_bounce_slot_cap) * sizeof(UmeshuBounceSlot));
    g_bounce_slots = grown;
    g_bounce_slot_cap = new_cap;
    return 1;
}

static void bounce_clear_slot_locked(UmeshuBounceSlot* slot) {
    if (slot->ptr != NULL) {
        bounce_free(slot->ptr);
    }
    memset(slot, 0, sizeof(*slot));
}

static void bounce_trim_idle_locked(void) {
    for (;;) {
        size_t idle_slots = 0;
        size_t idle_bytes = 0;
        size_t oldest_idx = SIZE_MAX;
        uint64_t oldest_tick = UINT64_MAX;

        for (size_t i = 0; i < g_bounce_slot_cap; i++) {
            if (g_bounce_slots[i].ptr != NULL && g_bounce_slots[i].active_locks == 0) {
                idle_slots++;
                idle_bytes += g_bounce_slots[i].capacity;
                if (g_bounce_slots[i].last_used < oldest_tick) {
                    oldest_tick = g_bounce_slots[i].last_used;
                    oldest_idx = i;
                }
            }
        }

        if ((idle_slots <= UMESHU_BOUNCE_IDLE_MAX_SLOTS && idle_bytes <= UMESHU_BOUNCE_IDLE_MAX_BYTES) ||
            oldest_idx == SIZE_MAX) {
            break;
        }
        bounce_clear_slot_locked(&g_bounce_slots[oldest_idx]);
    }
}

void* umeshu_bounce_acquire(
    umeshu_dxmt_handle_t resource,
    uint32_t subresource,
    size_t min_bytes,
    size_t* out_capacity)
{
    if (min_bytes == 0) min_bytes = 4096;
    size_t alloc_bytes = (min_bytes + 4095u) & ~(size_t)4095u;
    if (alloc_bytes < min_bytes) alloc_bytes = min_bytes;

    bounce_lock();
    size_t free_idx = SIZE_MAX;
    size_t evict_idx = SIZE_MAX;
    uint64_t evict_tick = UINT64_MAX;

    for (size_t i = 0; i < g_bounce_slot_cap; i++) {
        UmeshuBounceSlot* slot = &g_bounce_slots[i];
        if (slot->ptr != NULL &&
            slot->resource == resource &&
            slot->subresource == subresource) {
            if (slot->capacity >= min_bytes) {
                slot->active_locks++;
                slot->last_used = ++g_bounce_tick;
                void* p = slot->ptr;
                if (out_capacity) *out_capacity = slot->capacity;
                bounce_unlock();
                return p;
            }
            if (slot->active_locks == 0) {
                void* next = bounce_alloc(alloc_bytes);
                if (!next) {
                    bounce_unlock();
                    return NULL;
                }
                bounce_free(slot->ptr);
                slot->ptr = next;
                slot->capacity = alloc_bytes;
                slot->active_locks = 1u;
                slot->last_used = ++g_bounce_tick;
                if (out_capacity) *out_capacity = alloc_bytes;
                bounce_unlock();
                return next;
            }
            /* Existing slot is still locked and smaller than requested: keep it intact
             * and fall through to allocate a separate slot. */
        }
        if (free_idx == SIZE_MAX && slot->ptr == NULL) {
            free_idx = i;
        } else if (slot->ptr != NULL && slot->active_locks == 0 && slot->last_used < evict_tick) {
            evict_tick = slot->last_used;
            evict_idx = i;
        }
    }

    size_t target_idx = free_idx;
    if (target_idx == SIZE_MAX) {
        if (evict_idx != SIZE_MAX) {
            bounce_clear_slot_locked(&g_bounce_slots[evict_idx]);
            target_idx = evict_idx;
        } else {
            const size_t prev_cap = g_bounce_slot_cap;
            if (!bounce_ensure_capacity_locked(prev_cap + 1u)) {
                bounce_unlock();
                return NULL;
            }
            target_idx = prev_cap;
        }
    }

    void* mem = bounce_alloc(alloc_bytes);
    if (!mem) {
        /* Try reclaiming idle bounce buffers to free 32-bit VA space and retry once. */
        for (size_t i = 0; i < g_bounce_slot_cap; i++) {
            if (g_bounce_slots[i].ptr != NULL && g_bounce_slots[i].active_locks == 0) {
                bounce_clear_slot_locked(&g_bounce_slots[i]);
            }
        }
        mem = bounce_alloc(alloc_bytes);
        if (!mem) {
            bounce_unlock();
            return NULL;
        }
    }

    g_bounce_slots[target_idx].resource = resource;
    g_bounce_slots[target_idx].subresource = subresource;
    g_bounce_slots[target_idx].ptr = mem;
    g_bounce_slots[target_idx].capacity = alloc_bytes;
    g_bounce_slots[target_idx].active_locks = 1u;
    g_bounce_slots[target_idx].last_used = ++g_bounce_tick;
    if (out_capacity) *out_capacity = alloc_bytes;
    bounce_unlock();
    return mem;
}

void umeshu_bounce_unlock(umeshu_dxmt_handle_t resource, uint32_t subresource) {
    if (resource == UMESHU_DXMT_HANDLE_INVALID) return;
    bounce_lock();
    for (size_t i = 0; i < g_bounce_slot_cap; i++) {
        UmeshuBounceSlot* slot = &g_bounce_slots[i];
        if (slot->ptr != NULL &&
            slot->resource == resource &&
            slot->subresource == subresource &&
            slot->active_locks > 0) {
            slot->active_locks--;
            slot->last_used = ++g_bounce_tick;
            break;
        }
    }
    bounce_trim_idle_locked();
    bounce_unlock();
}

void umeshu_bounce_release_for_resource(umeshu_dxmt_handle_t resource) {
    if (resource == UMESHU_DXMT_HANDLE_INVALID) return;
    bounce_lock();
    for (size_t i = 0; i < g_bounce_slot_cap; i++) {
        if (g_bounce_slots[i].resource == resource && g_bounce_slots[i].ptr != NULL) {
            bounce_clear_slot_locked(&g_bounce_slots[i]);
        }
    }
    bounce_unlock();
}

int umeshu_bounce_force_enabled(void) {
    const char* v = getenv("UMESHU_DXMT_FORCE_BOUNCE");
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

void umeshu_dc_destroy(UmeshuSurfaceDC* dc) {
#if defined(_WIN32)
    if (dc->previous) SelectObject(dc->hdc, dc->previous);
    if (dc->bitmap) DeleteObject(dc->bitmap);
    if (dc->hdc) DeleteDC(dc->hdc);
#else
    free(dc->hdc);
#endif
    memset(dc, 0, sizeof(*dc));
}

void umeshu_dc_flush(void) {
#if defined(_WIN32)
    GdiFlush();
#endif
}

HRESULT umeshu_dc_create(UmeshuSurfaceDC* dc, uint32_t width, uint32_t height) {
    if (!width || !height || width > 16384 || height > 16384 || dc->hdc)
        return DXGI_ERROR_INVALID_CALL;
    void* bits = NULL;
#if defined(_WIN32)
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = (LONG)width;
    info.bmiHeader.biHeight = -(LONG)height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    dc->hdc = CreateCompatibleDC(NULL);
    if (!dc->hdc) return E_OUTOFMEMORY;
    dc->bitmap = CreateDIBSection(dc->hdc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    if (dc->bitmap) dc->previous = SelectObject(dc->hdc, dc->bitmap);
    if (!dc->previous) {
        umeshu_dc_destroy(dc);
        return E_OUTOFMEMORY;
    }
#else
    /* Host COM tests use the guest bitmap itself as a writable DC. */
    dc->hdc = bits = calloc(width * height, 4);
    if (!bits) return E_OUTOFMEMORY;
#endif
    dc->dib = (umeshu_dxmt_dib_t){(uintptr_t)bits, width, height};
    return S_OK;
}
