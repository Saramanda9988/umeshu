#ifndef UMESHU_D3D_DEVICE_CACHE_H
#define UMESHU_D3D_DEVICE_CACHE_H

#include "proxy_common.h"
#include <string.h>

#if !defined(_WIN32) || defined(UMESHU_DXMT_HOST_TEST)
#include <pthread.h>
#endif

/* Device calls and GetSwapChain(i) share an implicit head. Additional
 * swapchains have no device index and use their own opaque handle. */
typedef struct D3DChainKey {
    umeshu_dxmt_handle_t additional;
    uint32_t head;
} D3DChainKey;

typedef struct D3DBackBuffer {
    UmeshuProxyBase* proxy;
    struct D3DBackBuffer* next;
    D3DChainKey chain;
    uint32_t index, type;
} D3DBackBuffer;

typedef struct D3DScalar {
    uint32_t value;
    int valid;
} D3DScalar;

typedef struct D3DDeviceCache {
#if defined(_WIN32) && !defined(UMESHU_DXMT_HOST_TEST)
    SRWLOCK lock;
#else
    pthread_mutex_t lock;
#endif
    D3DBackBuffer* buffers; /* Weak list, nodes embedded in live surfaces. */
    uint64_t buffer_epoch;
    uint64_t state_epoch;
    unsigned pending, recording;
    struct {
        D3DScalar render[256];
        D3DScalar stage[8][36];
        D3DScalar sampler[16][16];
        D3DScalar vertex; /* D3D9 FVF or D3D8 vertex shader handle */
    } state;
} D3DDeviceCache;

/* Protect the proxy bookkeeping even if the application omitted
 * D3DCREATE_MULTITHREADED. Never enter the backend with this lock held. */
#if defined(_WIN32) && !defined(UMESHU_DXMT_HOST_TEST)
static inline int cache_init(D3DDeviceCache* c) { InitializeSRWLock(&c->lock); return 1; }
static inline void cache_lock(D3DDeviceCache* c) { AcquireSRWLockExclusive(&c->lock); }
static inline void cache_unlock(D3DDeviceCache* c) { ReleaseSRWLockExclusive(&c->lock); }
static inline void cache_destroy(D3DDeviceCache* c) { (void)c; }
#else
static inline int cache_init(D3DDeviceCache* c) { return pthread_mutex_init(&c->lock, NULL) == 0; }
static inline void cache_lock(D3DDeviceCache* c) { pthread_mutex_lock(&c->lock); }
static inline void cache_unlock(D3DDeviceCache* c) { pthread_mutex_unlock(&c->lock); }
static inline void cache_destroy(D3DDeviceCache* c) { pthread_mutex_destroy(&c->lock); }
#endif

static inline UmeshuProxyBase* find_buffer_locked(D3DDeviceCache* c, D3DChainKey chain,
                                                 uint32_t index, uint32_t type) {
    for (D3DBackBuffer* b = c->buffers; b; b = b->next) {
        if (b->chain.additional == chain.additional && b->chain.head == chain.head &&
            b->index == index && b->type == type) {
            umeshu_proxy_inc_ref(&b->proxy->refcount);
            return b->proxy;
        }
    }
    return NULL;
}

static inline UmeshuProxyBase* lookup_buffer(D3DDeviceCache* c, D3DChainKey chain,
                                            uint32_t index, uint32_t type, uint64_t* epoch) {
    cache_lock(c);
    *epoch = c->buffer_epoch;
    UmeshuProxyBase* hit = find_buffer_locked(c, chain, index, type);
    cache_unlock(c);
    return hit;
}

/* A competing miss may already have published a proxy. Return that winner
 * with a reference; the caller drops the redundant handle outside the lock.
 * A miss spanning Reset may still be returned, but must never be published. */
static inline UmeshuProxyBase* publish_buffer(D3DDeviceCache* c, D3DBackBuffer* node,
                                             UmeshuProxyBase* proxy, D3DChainKey chain,
                                             uint32_t index, uint32_t type, uint64_t epoch) {
    *node = (D3DBackBuffer){proxy, NULL, chain, index, type};
    cache_lock(c);
    UmeshuProxyBase* hit = NULL;
    if (epoch == c->buffer_epoch) {
        hit = find_buffer_locked(c, chain, index, type);
        if (!hit) {
            node->next = c->buffers;
            c->buffers = node;
        }
    }
    cache_unlock(c);
    return hit;
}

static inline void detach_buffers_locked(D3DDeviceCache* c, D3DBackBuffer* surface,
                                         umeshu_dxmt_handle_t additional) {
    D3DBackBuffer** link = &c->buffers;
    while (*link) {
        D3DBackBuffer* b = *link;
        if (surface ? b == surface : b->chain.additional == additional) {
            *link = b->next;
            if (surface) break;
        } else {
            link = &b->next;
        }
    }
}

static inline HRESULT clip_call(UmeshuProxyBase* dev, uint32_t opcode, uint32_t op, UINT index,
                                const void* input, void* output) {
    if (!input && !output) return UMESHU_D3DERR_INVALIDCALL;
    umeshu_d3d_clip_params_t p = {0};
    p.device = dev->handle;
    p.op = op;
    p.index = index;
    int plane = op == UMESHU_SET_CLIP_PLANE || op == UMESHU_GET_CLIP_PLANE;
    void* data = plane ? (void*)p.plane : (void*)p.status;
    size_t size = plane ? sizeof(p.plane) : sizeof(p.status);
    if (input) memcpy(data, input, size);
    HRESULT hr = umeshu_proxy_call(opcode, &p, sizeof(p));
    if (SUCCEEDED(hr) && output) memcpy(output, data, size);
    return hr;
}

static inline HRESULT color_call(UmeshuProxyBase* dev, uint32_t opcode, uint32_t op, UINT index,
                                 DWORD flags, const void* input, void* output) {
    umeshu_d3d_color_params_t p = {0};
    p.device = dev->handle;
    p.op = op;
    p.index = index;
    p.flags = flags;
    if (op == UMESHU_SET_PALETTE || op == UMESHU_SET_GAMMA) {
        if (!input) return UMESHU_D3DERR_INVALIDCALL;
        memcpy(&p.data, input, op == UMESHU_SET_GAMMA ? sizeof(p.data.gamma) : sizeof(p.data.palette));
    } else if (op != UMESHU_SET_CURRENT_PALETTE && !output) {
        return UMESHU_D3DERR_INVALIDCALL;
    }
    HRESULT hr = umeshu_proxy_call(opcode, &p, sizeof(p));
    if (SUCCEEDED(hr) && output) {
        if (op == UMESHU_GET_CURRENT_PALETTE) *(UINT*)output = p.index;
        else memcpy(output, &p.data, op == UMESHU_GET_GAMMA ? sizeof(p.data.gamma) : sizeof(p.data.palette));
    }
    return hr;
}

typedef enum D3DStateOp {
    D3D_SET_SCALAR, D3D_INVALIDATE_SCALAR, D3D_DELETE_VS,
    D3D_BEGIN_BLOCK, D3D_END_BLOCK, D3D_APPLY_BLOCK, D3D_RESET
} D3DStateOp;

static inline HRESULT state_call(D3DDeviceCache* c, D3DStateOp op, D3DScalar* slot,
                                 uint32_t value, uint32_t opcode, void* params, uint32_t size) {
    if (op == D3D_SET_SCALAR && !slot)
        return umeshu_proxy_call(opcode, params, size);

    cache_lock(c);
    int exclusive = !c->pending && !c->recording;
    if (exclusive && op == D3D_SET_SCALAR && slot->valid && slot->value == value) {
        cache_unlock(c);
        return S_OK;
    }
    ++c->pending;
    uint64_t epoch = ++c->state_epoch;
    cache_unlock(c);

    HRESULT hr = umeshu_proxy_call(opcode, params, size);

    cache_lock(c);
    --c->pending;
    if (SUCCEEDED(hr)) {
        switch (op) {
        case D3D_BEGIN_BLOCK:
            ++c->recording;
            break;
        case D3D_END_BLOCK:
            --c->recording;
            /* End does not apply the block. Start cold to cover setters
             * overlapping either recording boundary. */
            memset(&c->state, 0, sizeof(c->state));
            break;
        case D3D_RESET:
            ++c->buffer_epoch;
            c->buffers = NULL;
            /* fall through */
        case D3D_APPLY_BLOCK:
            memset(&c->state, 0, sizeof(c->state));
            break;
        case D3D_SET_SCALAR:
        case D3D_INVALIDATE_SCALAR:
        case D3D_DELETE_VS:
            if (c->recording) break;
            /* RPC completion order need not match backend execution order.
             * Neither overlapping setter may claim the final value. */
            if (exclusive && epoch == c->state_epoch && op == D3D_SET_SCALAR)
                *slot = (D3DScalar){value, 1};
            else if (op != D3D_DELETE_VS || slot->value == value)
                slot->valid = 0;
            break;
        }
    }
    cache_unlock(c);
    return hr;
}

#endif
