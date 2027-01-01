#pragma once

/*
 * Thread-safe, generation-tagged opaque handle table for ARM64 DXMT objects.
 *
 * Never exposes 64-bit host C++ pointers to 32-bit x86 guest code.
 * Every slot stores a refcounted object pointer + kind tag + monotonic
 * generation counter so stale / double-released handles fail deterministically.
 */

#include "umeshu_dxmt_abi.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace umeshu::guest::d3d8 { class Locks; }
namespace umeshu::guest::d3d10 { class Maps; }

namespace umeshu::dxmt_native {

struct BackendObject {
    uint32_t kind = UMESHU_DXMT_KIND_NONE;
    void*    ptr  = nullptr;
    std::function<void(void*)> deleter;

    std::shared_ptr<umeshu::guest::d3d8::Locks> d3d8_locks;
    std::shared_ptr<umeshu::guest::d3d10::Maps> d3d10_maps;

    ~BackendObject() {
        d3d8_locks.reset();
        d3d10_maps.reset();
        if (ptr && deleter) {
            deleter(ptr);
            ptr = nullptr;
        }
    }
};

struct HandleStats {
    uint64_t created_total   = 0;
    uint64_t destroyed_total = 0;
    uint64_t live_handles    = 0;
};

class HandleTable {
public:
    HandleTable() {
        // Reserve slot 0 as the invalid sentinel.
        m_slots.emplace_back();
    }

    ~HandleTable() {
        clear();
    }

    umeshu_dxmt_handle_t insert(uint32_t kind, void* ptr, std::function<void(void*)> deleter) {
        if (!ptr || kind == UMESHU_DXMT_KIND_NONE) {
            return UMESHU_DXMT_HANDLE_INVALID;
        }
        auto obj = std::make_shared<BackendObject>();
        obj->kind = kind;
        obj->ptr = ptr;
        obj->deleter = std::move(deleter);

        std::lock_guard<std::mutex> lock(m_mutex);
        uint32_t idx = 0;
        if (!m_free_slots.empty()) {
            idx = m_free_slots.back();
            m_free_slots.pop_back();
        } else {
            if (m_slots.size() >= 0x00FFFFFFu) {
                return UMESHU_DXMT_HANDLE_INVALID;
            }
            idx = static_cast<uint32_t>(m_slots.size());
            m_slots.emplace_back();
        }

        Slot& slot = m_slots[idx];
        slot.generation = nextGenerationLocked();
        slot.kind = kind;
        slot.refcount = 1;
        slot.object = std::move(obj);

        m_created_total++;
        m_live_handles++;
        return umeshu_dxmt_make_handle(idx, kind, slot.generation);
    }

    // Lookup returns a shared_ptr keeping the object alive while in use on this
    // thread even if another thread concurrently calls release().
    std::shared_ptr<BackendObject> lookup(umeshu_dxmt_handle_t handle, uint32_t expected_kind = UMESHU_DXMT_KIND_NONE) const {
        if (handle == UMESHU_DXMT_HANDLE_INVALID) {
            return nullptr;
        }
        const uint32_t idx  = umeshu_dxmt_handle_slot(handle);
        const uint32_t kind = umeshu_dxmt_handle_kind(handle);
        const uint32_t gen  = umeshu_dxmt_handle_gen(handle);

        if (expected_kind != UMESHU_DXMT_KIND_NONE && kind != expected_kind) {
            return nullptr;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        if (idx == 0 || idx >= m_slots.size()) {
            return nullptr;
        }
        const Slot& slot = m_slots[idx];
        if (!slot.object || slot.generation != gen || slot.kind != kind) {
            return nullptr;
        }
        return slot.object;
    }

    uint32_t addRef(umeshu_dxmt_handle_t handle) {
        if (handle == UMESHU_DXMT_HANDLE_INVALID) {
            return 0;
        }
        const uint32_t idx  = umeshu_dxmt_handle_slot(handle);
        const uint32_t kind = umeshu_dxmt_handle_kind(handle);
        const uint32_t gen  = umeshu_dxmt_handle_gen(handle);

        std::lock_guard<std::mutex> lock(m_mutex);
        if (idx == 0 || idx >= m_slots.size()) {
            return 0;
        }
        Slot& slot = m_slots[idx];
        if (!slot.object || slot.generation != gen || slot.kind != kind) {
            return 0;
        }
        return ++slot.refcount;
    }

    // Decrements refcount and destroys the object outside the table lock when 0.
    bool release(umeshu_dxmt_handle_t handle, uint32_t* out_new_refcount) {
        if (out_new_refcount) {
            *out_new_refcount = 0;
        }
        if (handle == UMESHU_DXMT_HANDLE_INVALID) {
            return false;
        }
        const uint32_t idx  = umeshu_dxmt_handle_slot(handle);
        const uint32_t kind = umeshu_dxmt_handle_kind(handle);
        const uint32_t gen  = umeshu_dxmt_handle_gen(handle);

        std::shared_ptr<BackendObject> doomed;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (idx == 0 || idx >= m_slots.size()) {
                return false;
            }
            Slot& slot = m_slots[idx];
            if (!slot.object || slot.generation != gen || slot.kind != kind) {
                return false;
            }
            if (slot.refcount > 1) {
                slot.refcount--;
                if (out_new_refcount) {
                    *out_new_refcount = slot.refcount;
                }
                return true;
            }
            slot.refcount = 0;
            slot.kind = UMESHU_DXMT_KIND_NONE;
            slot.generation = nextGenerationLocked();
            doomed = std::move(slot.object);
            m_free_slots.push_back(idx);
            m_destroyed_total++;
            if (m_live_handles > 0) {
                m_live_handles--;
            }
        }
        // Destroy doomed object outside m_mutex to avoid re-entrant deadlocks.
        doomed.reset();
        return true;
    }

    HandleStats stats() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return HandleStats{ m_created_total, m_destroyed_total, m_live_handles };
    }

    void clear() {
        std::vector<std::shared_ptr<BackendObject>> doomed;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            // Destroy in reverse insertion order so dependent views/contexts
            // tear down before devices/factories.
            for (size_t i = m_slots.size(); i > 1; --i) {
                Slot& slot = m_slots[i - 1];
                if (slot.object) {
                    doomed.push_back(std::move(slot.object));
                    slot.refcount = 0;
                    slot.kind = UMESHU_DXMT_KIND_NONE;
                    m_destroyed_total++;
                }
            }
            m_live_handles = 0;
            m_free_slots.clear();
            m_slots.resize(1);
        }
        doomed.clear();
    }

private:
    struct Slot {
        uint32_t generation = 0;
        uint32_t kind       = UMESHU_DXMT_KIND_NONE;
        uint32_t refcount   = 0;
        std::shared_ptr<BackendObject> object;
    };

    uint32_t nextGenerationLocked() {
        m_next_gen++;
        if (m_next_gen == 0) {
            m_next_gen = 1;
        }
        return m_next_gen;
    }

    mutable std::mutex m_mutex;
    std::vector<Slot> m_slots;
    std::vector<uint32_t> m_free_slots;
    uint32_t m_next_gen = 0;
    uint64_t m_created_total = 0;
    uint64_t m_destroyed_total = 0;
    uint64_t m_live_handles = 0;
};

} // namespace umeshu::dxmt_native
