#include "host_vulkan_probe.hpp"
#include "umeshu_binder.hpp"
#include "umeshu_socket.h"
#include "host_vulkan_presenter.hpp"
#include "surface_geometry.hpp"
#include "umeshu_display.h"
#include "damage_regions.hpp"
#include "frame_policy.hpp"
#include "umeshu_host.h"
#include <dlfcn.h>
#include <new>
#include <algorithm>
#include <atomic>
#include <array>
#include <pthread.h>
#include <time.h>
#include <vector>
#include <climits>
#include <list>
#include <utility>
#include <cmath>
#include <android/data_space.h>
#include <android/hardware_buffer.h>
#include <android/hardware_buffer_jni.h>
#include <fcntl.h>
#include <android/log.h>
#include <android/sharedmem.h>
#include <android/surface_control.h>
#include <poll.h>
#include <memory>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unistd.h>

namespace {
constexpr size_t kMaxWindows = 128;
using umeshu_display::DamageRegions;
using umeshu_host::DeferredGdi;
using umeshu_host::same_primary;

struct Peer {
    explicit Peer(int socket) : fd(socket) {}
    struct Slot {
        int fd = -1;
        void *mapping = nullptr;
        size_t mapped_size = 0;
        AHardwareBuffer *ahb = nullptr;
        uint32_t generation = 0, width = 0, height = 0, stride_pixels = 0, ahb_format = 0;
        Slot() = default;
        Slot(const Slot &) = delete;
        Slot &operator=(const Slot &) = delete;
        ~Slot() { reset(); }
        void reset() {
            if (mapping && mapped_size) munmap(mapping, mapped_size);
            mapping = nullptr;
            mapped_size = 0;
            if (fd >= 0) close(fd);
            fd = -1;
            if (ahb) AHardwareBuffer_release(ahb);
            ahb = nullptr;
            generation = width = height = stride_pixels = ahb_format = 0;
        }
    };
    ~Peer() {
        umeshu_sock_reader_reset_fds(&reader);
        close(fd);
    }
    int fd;
    uint32_t pid = 0, role = 0;
    const int64_t handshake_deadline = umeshu_sock_deadline(3000);
    umeshu_sock_reader reader{};
    // Slot indices are local to a window, even within one Wine process.
    std::unordered_map<uint64_t, std::array<Slot, UMESHU_MAX_SWAPCHAIN_SLOTS>> slots;
    std::mutex receive_lock;
};

struct HostWindow {
    std::shared_ptr<Peer> owner;
    umeshu_window_geometry_payload geometry;
    bool popup = false, inferred = false;
    ASurfaceControl *layer = nullptr;
    int32_t buffer_width = 0, buffer_height = 0;

    HostWindow(std::shared_ptr<Peer> peer, const umeshu_window_geometry_payload &g)
        : owner(std::move(peer)), geometry(g) {}
    HostWindow(const HostWindow &) = delete;
    HostWindow &operator=(const HostWindow &) = delete;
    ~HostWindow() { detach(); }
    void detach() {
        if (!layer) return;
        if (auto *tx = ASurfaceTransaction_create()) {
            ASurfaceTransaction_setVisibility(tx, layer, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
            ASurfaceTransaction_reparent(tx, layer, nullptr);
            ASurfaceTransaction_apply(tx);
            ASurfaceTransaction_delete(tx);
        }
        ASurfaceControl_release(layer);
        layer = nullptr;
        buffer_width = buffer_height = 0;
    }
};

struct PendingPresent {
    bool active = false;
    umeshu_frame_present_payload frame{};
    bool full_dirty = false;

    void clear() {
        active = false;
        full_dirty = false;
    }

    void merge(const umeshu_frame_present_payload &f) {
        if (!active || frame.generation != f.generation ||
            frame.width != f.width || frame.height != f.height) {
            clear();
            active = true;
            frame = f;
            frame.dirty_count = 0;
        }
        // The newest slot holds the complete image, including all earlier damage.
        frame.window_id = f.window_id;
        frame.frame_digest = f.frame_digest;
        frame.slot_index = f.slot_index;
        frame.backend = f.backend;
        if (full_dirty) return;
        if (!umeshu_host::valid_damage(f.dirty_rects, f.dirty_count, f.width, f.height) ||
            f.dirty_count > UMESHU_MAX_DIRTY_RECTS - frame.dirty_count) {
            full_dirty = true;
            return;
        }
        std::copy_n(f.dirty_rects, f.dirty_count, frame.dirty_rects + frame.dirty_count);
        frame.dirty_count += f.dirty_count;
    }

    umeshu_frame_present_payload finalized() const {
        auto out = frame;
        if (full_dirty) out.dirty_count = 0;
        return out;
    }
};

struct Session {
    ~Session() {
        if (listener >= 0) close(listener);
        if (capture_fence >= 0) close(capture_fence);
#ifdef UMESHU_HAS_RUST_HOST
        umeshu_host_session_free(geometry);
#endif
    }
    std::mutex mutex;
    int listener = -1;
    std::string path;
    bool closed = false;
    std::shared_ptr<Peer> peer; // Legacy accept/poll API.
    std::vector<std::shared_ptr<Peer>> peers;
    std::shared_ptr<Peer> primary_peer;
    // Protected by mutex. A disconnected recipient can still have a pending key-up.
    struct HeldKey {
        std::weak_ptr<Peer> peer;
        uint64_t window_id = 0;
        bool awaiting_up = false;
    };
    std::array<HeldKey, 256> held_keys{};
    // Back to front. Structural changes take mutex then render_mutex. Layer state
    // uses render_mutex alone and input reads only geometry under mutex.
    std::list<HostWindow> windows;
    HostWindow *primary = nullptr;
    HostWindow *pointer_capture = nullptr;
    bool blocked_press = false;
    uint32_t logged_input_pid = 0;
    uint64_t logged_input_window = 0;
    HostWindow *window(const Peer &peer, uint64_t id) {
        // Geometry and WSI sockets differ. Resolve exact HWNDs before the
        // primary alias, without conflating launcher and game processes.
        for (auto &w : windows)
            if (w.owner->pid == peer.pid && w.geometry.window_id == id) return &w;
        if (primary && primary->owner->pid == peer.pid && same_primary(primary->geometry.window_id, id) &&
            (id == 1 || (peer.role == UMESHU_ROLE_VULKAN_WSI &&
                         (!primary_disabled() || (swapchain_pid == peer.pid && swapchain_window == id)))))
            return primary;
        return nullptr;
    }
    bool primary_disabled() const {
        return primary && (primary->geometry.reserved & UMESHU_WINDOW_FLAG_DISABLED);
    }
    std::thread loop_thread;
    bool loop_started = false, legacy_accepting = false;
    std::shared_ptr<Peer> legacy_handshake;
    int wake_pipe[2] = {-1, -1};
    uint32_t display_w = 1280, display_h = 720, max_refresh_mhz = 60000;
    uint32_t generation = 0;
    uint32_t lifecycle_cmd = UMESHU_LIFECYCLE_RESUME_FOREGROUND, lifecycle_epoch = 0;

    // When both locks are needed, take mutex before render_mutex. Geometry, window
    // and frame statistics below share render_mutex so touch and blits use the same rect.
    std::mutex render_mutex;
    ANativeWindow *host_window = nullptr;
    ASurfaceControl *root_surface = nullptr;
    ASurfaceControl *bg_surface = nullptr;
    ASurfaceControl *vk_surface = nullptr;
    int32_t bg_w = 0, bg_h = 0;
    AHardwareBuffer *vk_current_ahb = nullptr;
    bool capture_enabled = false;
    int capture_fence = -1;
    uint64_t content_frame = 0;
    std::unique_ptr<umeshu_host::HostVulkanPresenter> vk_presenter;
    std::shared_ptr<umeshu_host::OutputRelease> vk_current_release;
    static constexpr size_t kGdiAhbSlots = 4;
    struct GdiAhbSlot {
        AHardwareBuffer *ahb = nullptr;
        std::shared_ptr<umeshu_host::OutputRelease> release;
        DamageRegions debt;

        bool available() const { return !release || release->ready(); }

        void reset() {
            if (ahb) AHardwareBuffer_release(ahb);
            ahb = nullptr;
            release.reset();
            debt = {};
        }
    };
    std::array<GdiAhbSlot, kGdiAhbSlots> gdi_ahbs{};
    uint32_t gdi_ahb_w = 0, gdi_ahb_h = 0, gdi_generation = 0;
    int gdi_source = -1;
    uint64_t gdi_window = 0;
    size_t gdi_ahb_cursor = 0;
    uint32_t vk_upscaler_mode = UMESHU_DISPLAY_UPSCALER_OFF;
    bool vk_damage_overlay = false;
    bool vk_dedup_enabled = true, video_hint = false;
    DeferredGdi deferred;
    int swapchain_peer_fd = -1;
    uint32_t swapchain_pid = 0;
    uint64_t swapchain_window = 0;
    int64_t last_vk_present_ms = 0;
    int32_t vk_src_w = 0, vk_src_h = 0;
    bool vk_visible = false;
    bool vk_swapchain_active = false; // The child layer can also display filtered GDI frames.
    bool vk_geom_dirty = true;
    uint32_t surface_gen = 0, surface_producer = 0, surface_flags = 0;
    jint view_w = 0, view_h = 0, width = 0, height = 0;
    jint buf_w = 0, buf_h = 0;
    int32_t scaling_mode = 0;
    int32_t vp_rect[4]{};
    int32_t buf_vp[4]{};
    bool surface_active = false, needs_full_clear = true;
    unsigned cleared_buffers = 4; // Full redraws remaining after a queue or viewport change.
    uint64_t presented_frames = 0;
    uint32_t active_pid = 0, last_ack_state = 0;
    int32_t last_ack_status = 0;
    // Telemetry mirrors let the UI read statistics without taking render_mutex.
    std::atomic<int> render_tid{0};
    // Independent leaf lock. Sampling must never wait for the renderer's
    // session locks, GPU fences or SurfaceControl transactions.
    std::mutex timing_mutex;
    struct Timing {
        int64_t sequence = 0;
        int64_t peak_cpu = 0, non_cpu = 0, game_work = 0;
        int64_t started = 0, cpu_start = 0;
        clockid_t thread_clock = clockid_t(-1);
    } timing;
    std::atomic<uint64_t> stat_frames{0};
    std::atomic<uint64_t> stat_dedup_frames{0}, stat_inc_frames{0}, stat_full_frames{0};
    std::atomic<uint32_t> stat_dirty_tiles{0}, stat_total_tiles{0};
    std::atomic<bool> stat_presenter_active{false};
    std::atomic<int64_t> stat_width{0}, stat_height{0}, stat_pid{0}, stat_peers{0},
                         stat_gen{0}, stat_ack_state{0}, stat_ack_status{0};
#ifdef UMESHU_HAS_RUST_HOST
    UmeshuHostSession *geometry = nullptr;
#else
    jint left = 0, top = 0;
    double scale_x = 0, scale_y = 0;
#endif
};

int64_t clock_ns(clockid_t clock) {
    timespec now{};
    if (clock_gettime(clock, &now)) return 0;
    return int64_t(now.tv_sec) * 1000000000 + now.tv_nsec;
}

struct FrameWork {
    Session &session;
    explicit FrameWork(Session &s) : session(s) {
        std::lock_guard lock(s.timing_mutex);
        auto &t = s.timing;
        // CLOCK_THREAD_CPUTIME_ID in JNI would measure the sampling worker.
        if (t.thread_clock == clockid_t(-1) && pthread_getcpuclockid(pthread_self(), &t.thread_clock))
            t.thread_clock = clockid_t(-1);
        t.started = clock_ns(CLOCK_MONOTONIC);
        t.cpu_start = clock_ns(CLOCK_THREAD_CPUTIME_ID);
    }
    ~FrameWork() {
        const auto cpu = clock_ns(CLOCK_THREAD_CPUTIME_ID);
        const auto end = clock_ns(CLOCK_MONOTONIC);
        std::lock_guard lock(session.timing_mutex);
        auto &t = session.timing;
        const auto active = t.cpu_start ? std::max<int64_t>(0, cpu - t.cpu_start) : 0;
        // Keep the longest unsampled task and its off-CPU time together.
        if (active >= t.peak_cpu) {
            t.peak_cpu = active;
            t.non_cpu = std::max<int64_t>(0, end - t.started - active);
        }
        ++t.sequence;
        t.started = t.cpu_start = 0;
    }
};

int64_t client_offset(const Session &s, const HostWindow &window, bool horizontal) {
    auto origin = [horizontal](const HostWindow &w) -> int64_t {
        return horizontal ? w.geometry.client_x : w.geometry.client_y;
    };
    return origin(window) - (s.primary ? origin(*s.primary) : 0);
}

// Calls such as poll can outlive the Java owner's close. Pin their descriptors until they return.
std::mutex sessions_lock;
std::unordered_map<jlong, std::shared_ptr<Session>> sessions;
std::shared_ptr<Session> lookup(jlong handle) {
    std::lock_guard lock(sessions_lock);
    auto it = sessions.find(handle);
    return it == sessions.end() ? nullptr : it->second;
}

template<class P>
int send_to(const Peer &peer, uint16_t kind, const P &payload) {
    return umeshu_sock_send(peer.fd, kind, &payload, sizeof(payload));
}

bool peer_accepts_input(const Peer &peer) {
    return peer.role == UMESHU_ROLE_WINEANDROID_DRV ||
           peer.role == UMESHU_ROLE_EXTERNAL_RENDERER;
}

// Called with s.mutex held. Never route input to presentation-only peers (e.g. VULKAN_WSI).
std::shared_ptr<Peer> find_input_peer(const Session &s, uint32_t preferred_pid,
                                      const Peer *exclude = nullptr) {
    if (preferred_pid) {
        for (auto it = s.peers.rbegin(); it != s.peers.rend(); ++it) {
            if (it->get() != exclude && peer_accepts_input(**it) && (*it)->pid == preferred_pid) {
                return *it;
            }
        }
    }
    if (s.primary_peer && s.primary_peer.get() != exclude && peer_accepts_input(*s.primary_peer)) {
        return s.primary_peer;
    }
    for (auto it = s.peers.rbegin(); it != s.peers.rend(); ++it) {
        if (it->get() != exclude && (*it)->role == UMESHU_ROLE_WINEANDROID_DRV) return *it;
    }
    for (auto it = s.peers.rbegin(); it != s.peers.rend(); ++it) {
        if (it->get() != exclude && (*it)->role == UMESHU_ROLE_EXTERNAL_RENDERER) return *it;
    }
    return nullptr;
}

std::shared_ptr<Peer> resolve_input_target(Session &s, umeshu_input_event_payload &event, bool &blocked) {
    if (event.kind == UMESHU_INPUT_MOUSE_UP && std::exchange(s.blocked_press, false)) {
        blocked = true;
        return nullptr;
    }
    const bool pointer = event.kind <= UMESHU_INPUT_MOUSE_WHEEL;
    const uint32_t active_pid = uint32_t(s.stat_pid.load(std::memory_order_relaxed));
    const bool primary_matches_peer = s.primary && s.primary_peer &&
        s.primary->owner->pid == s.primary_peer->pid;
    if (pointer && primary_matches_peer) {
        const uint32_t cw = uint32_t(s.stat_width.load(std::memory_order_relaxed));
        const uint32_t ch = uint32_t(s.stat_height.load(std::memory_order_relaxed));
        const uint32_t pw = s.primary->geometry.width;
        const uint32_t ph = s.primary->geometry.height;
        if (cw > 0 && ch > 0 && pw > 0 && ph > 0 && (pw != cw || ph != ch)) {
            event.x = int32_t(std::clamp<int64_t>(
                (int64_t(event.x) * int64_t(pw) + int64_t(cw) / 2) / int64_t(cw), 0, int64_t(pw) - 1));
            event.y = int32_t(std::clamp<int64_t>(
                (int64_t(event.y) * int64_t(ph) + int64_t(ch) / 2) / int64_t(ch), 0, int64_t(ph) - 1));
        }
    }
    // Preserve an existing drag, but hit-test each new press and wheel.
    HostWindow *target = event.kind == UMESHU_INPUT_POINTER_MOVE || event.kind == UMESHU_INPUT_MOUSE_UP
        ? s.pointer_capture : nullptr;
    const bool disabled = s.primary_disabled();
    for (auto it = s.windows.rbegin(); !target && it != s.windows.rend(); ++it) {
        if (!it->popup) continue;
        const auto &g = it->geometry;
        const bool modal = g.reserved & UMESHU_WINDOW_FLAG_MODAL;
        const auto x = event.x - client_offset(s, *it, true);
        const auto y = event.y - client_offset(s, *it, false);
        const bool hit = x >= 0 && y >= 0 && x < g.width && y < g.height;
        if (!(g.reserved & UMESHU_WINDOW_FLAG_DISABLED) && (pointer ? hit : modal || disabled))
            target = &*it;
        if (modal || disabled) {
            blocked = !target;
            break;
        }
    }
    if (disabled && !target) blocked = true;
    if (event.kind == UMESHU_INPUT_MOUSE_DOWN) {
        s.pointer_capture = target;
        s.blocked_press = blocked;
    }
    if (event.kind == UMESHU_INPUT_MOUSE_UP) s.pointer_capture = nullptr;
    if (blocked) return nullptr;
    if (target) {
        event.window_id = target->geometry.window_id;
        if (pointer) {
            // Wine adds the target client origin when injecting mouse events.
            event.x = int32_t(std::clamp<int64_t>(event.x - client_offset(s, *target, true), INT_MIN, INT_MAX));
            event.y = int32_t(std::clamp<int64_t>(event.y - client_offset(s, *target, false), INT_MIN, INT_MAX));
        }
        return peer_accepts_input(*target->owner) ? target->owner : find_input_peer(s, target->owner->pid);
    }
    std::shared_ptr<Peer> peer;
    if (s.primary_peer && (!s.primary || s.primary->owner->pid == s.primary_peer->pid || s.primary_peer->pid == active_pid)) {
        peer = s.primary_peer;
    } else {
        peer = find_input_peer(s, active_pid);
    }
    if (primary_matches_peer && peer == s.primary_peer) {
        event.window_id = s.primary->geometry.window_id;
    } else {
        event.window_id = 1;
    }
    if (peer && (s.logged_input_pid != peer->pid || s.logged_input_window != event.window_id)) {
        s.logged_input_pid = peer->pid;
        s.logged_input_window = event.window_id;
        __android_log_print(ANDROID_LOG_INFO, "umeshu_host",
            "routing input to pid=%u role=%u win=%llu active_pid=%u primary_pid=%u content=%lldx%lld",
            peer->pid, peer->role, static_cast<unsigned long long>(event.window_id), active_pid,
            s.primary ? s.primary->owner->pid : 0u,
            static_cast<long long>(s.stat_width.load(std::memory_order_relaxed)),
            static_cast<long long>(s.stat_height.load(std::memory_order_relaxed)));
    }
    return peer;
}

// Called under s.mutex, including the send and any change to the recorded recipient.
int route_input(Session &s, umeshu_input_event_payload event) {
    const bool down = event.kind == UMESHU_INPUT_KEY_DOWN;
    auto *held = (down || event.kind == UMESHU_INPUT_KEY_UP) && event.code < s.held_keys.size()
        ? &s.held_keys[event.code] : nullptr;
    if (held && held->awaiting_up) {
        auto peer = held->peer.lock();
        const bool live = peer && std::find(s.peers.begin(), s.peers.end(), peer) != s.peers.end();
        if (live) event.window_id = held->window_id;
        if (!down) *held = {};
        if (live) return send_to(*peer, UMESHU_MSG_INPUT_EVENT, event);
        if (!down) return 0;
    }

    bool blocked = false;
    auto peer = resolve_input_target(s, event, blocked);
    if (blocked) return 0;
    if (!peer) return -ENOTCONN;
    int rc = send_to(*peer, UMESHU_MSG_INPUT_EVENT, event);
    if (!rc && down && held) *held = {peer, event.window_id, true};
    return rc;
}

// All writers use the session mutex, including initial state replay.
template<class P>
int broadcast(Session &s, uint16_t kind, const P &payload) {
    for (auto &peer : s.peers) {
        // A failed stream is shut down by umeshu_sock_send and removed by poll.
        send_to(*peer, kind, payload);
    }
    return 0;
}

template<class P>
int transmit(jlong handle, uint16_t kind, const P &payload, uint32_t delivered = 0) {
    auto s = lookup(handle);
    if (!s) return -EBADF;
    std::lock_guard lock(s->mutex);
    if (s->closed || (!s->loop_started && !s->peer)) return -ENOTCONN;
    if (delivered && delivered < s->generation) return -ESTALE;
    if (s->loop_started) {
        if constexpr (std::is_same_v<P, umeshu_lifecycle_cmd_payload>) {
            s->lifecycle_cmd = payload.command;
            s->lifecycle_epoch = payload.epoch;
        }
        if constexpr (std::is_same_v<P, umeshu_input_event_payload>) return route_input(*s, payload);
        if (delivered) s->generation = delivered;
        return broadcast(*s, kind, payload);
    }
    int rc = send_to(*s->peer, kind, payload);
    if (!rc && delivered) s->generation = delivered;
    return rc;
}

ARect to_arect(const umeshu_host::SurfaceRect &r) {
    return ARect{r.left, r.top, r.right, r.bottom};
}

// Legacy CPU ANativeWindow_lock fallback only. Keep the buffer at 1:1 physical view
// dimensions so the parent SurfaceView never acquires a non-1x buffer-to-view scale
// transform that would double-scale child ASurfaceControl layers.
void compute_buf_geometry(const Session &s, jint &target_w, jint &target_h, int32_t (&target_vp)[4]) {
    target_w = s.view_w;
    target_h = s.view_h;
    memcpy(target_vp, s.vp_rect, sizeof(target_vp));
}

bool sync_buffer_geometry(Session &s) {
    if (!s.host_window || s.view_w <= 0 || s.view_h <= 0) return true;
    jint target_w = 0, target_h = 0;
    int32_t target_vp[4]{};
    compute_buf_geometry(s, target_w, target_h, target_vp);
    if (target_w != s.buf_w || target_h != s.buf_h) {
        if (ANativeWindow_setBuffersGeometry(s.host_window, target_w, target_h, WINDOW_FORMAT_RGBA_8888) != 0) {
            return false;
        }
        s.buf_w = target_w;
        s.buf_h = target_h;
        memcpy(s.buf_vp, target_vp, sizeof(s.buf_vp));
        s.needs_full_clear = true;
        s.cleared_buffers = 4;
    } else if (memcmp(s.buf_vp, target_vp, sizeof(s.buf_vp)) != 0) {
        memcpy(s.buf_vp, target_vp, sizeof(s.buf_vp));
        s.needs_full_clear = true;
        s.cleared_buffers = 4;
    }
    return true;
}

void refresh_presenter_stats(Session &s) {
    const auto stats = s.vk_presenter ? s.vk_presenter->stats() : umeshu_display_stats{};
    s.stat_dedup_frames.store(stats.deduplicated_frames, std::memory_order_relaxed);
    s.stat_inc_frames.store(stats.incremental_frames, std::memory_order_relaxed);
    s.stat_full_frames.store(stats.full_frames, std::memory_order_relaxed);
    s.stat_dirty_tiles.store(stats.last_dirty_tiles, std::memory_order_relaxed);
    s.stat_total_tiles.store(stats.last_total_tiles, std::memory_order_relaxed);
    s.stat_presenter_active.store(s.vk_presenter && s.vk_presenter->available(), std::memory_order_relaxed);
}

void release_gdi_ahbs(Session &s) {
    for (auto &slot : s.gdi_ahbs) slot.reset();
    s.gdi_ahb_w = s.gdi_ahb_h = s.gdi_generation = 0;
    s.gdi_source = -1;
    s.gdi_window = 0;
    s.gdi_ahb_cursor = 0;
}

bool ensure_root_surfaces(Session &s, ASurfaceTransaction *tx) {
    if (!s.host_window || !tx) return false;
    if (!s.root_surface) {
        s.root_surface = ASurfaceControl_createFromWindow(s.host_window, "umeshu-root");
        if (!s.root_surface) {
            __android_log_print(ANDROID_LOG_ERROR, "umeshu_host",
                "ASurfaceControl_createFromWindow failed for root surface");
            return false;
        }
        ASurfaceTransaction_setVisibility(tx, s.root_surface, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
        ASurfaceTransaction_setZOrder(tx, s.root_surface, 0);
    }
    if (!s.bg_surface) {
        s.bg_surface = ASurfaceControl_create(s.root_surface, "umeshu-bg");
        if (!s.bg_surface) {
            __android_log_print(ANDROID_LOG_ERROR, "umeshu_host",
                "ASurfaceControl_create failed for background surface");
            return false;
        }
        ASurfaceTransaction_setZOrder(tx, s.bg_surface, 0);
        ASurfaceTransaction_setColor(tx, s.bg_surface, 0.0f, 0.0f, 0.0f, 1.0f, ADATASPACE_SRGB);
        ASurfaceTransaction_setBufferTransparency(tx, s.bg_surface, ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE);
        ASurfaceTransaction_setVisibility(tx, s.bg_surface, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
        s.bg_w = s.bg_h = 0;
    }
    if (s.view_w > 0 && s.view_h > 0 && (s.bg_w != s.view_w || s.bg_h != s.view_h)) {
        ARect full{0, 0, s.view_w, s.view_h};
        ASurfaceTransaction_setGeometry(tx, s.bg_surface, full, full, 0);
        s.bg_w = s.view_w;
        s.bg_h = s.view_h;
    }
    return true;
}

// Both producers use vk_surface. Forget the previous image but keep it visible
// until the new producer submits its first full frame.
void set_swapchain_owner(Session &s, const Peer *peer, uint64_t window_id) {
    release_gdi_ahbs(s);
    s.vk_swapchain_active = peer != nullptr;
    s.swapchain_peer_fd = peer ? peer->fd : -1;
    s.swapchain_pid = peer ? peer->pid : 0;
    s.swapchain_window = window_id;
    s.last_vk_present_ms = 0;
    s.vk_geom_dirty = true;
    s.needs_full_clear = true;
    s.cleared_buffers = 4;
    if (s.vk_presenter) s.vk_presenter->invalidate(true);
}

void release_vk_surface(Session &s) {
    if (s.capture_fence >= 0) close(s.capture_fence);
    s.capture_fence = -1;
    s.content_frame = 0;
    set_swapchain_owner(s, nullptr, 0);
    s.vk_current_release.reset();
    s.vk_src_w = s.vk_src_h = 0;
    s.stat_presenter_active.store(false, std::memory_order_relaxed);
    if (s.vk_surface) {
        if (ASurfaceTransaction *tx = ASurfaceTransaction_create()) {
            ASurfaceTransaction_setVisibility(tx, s.vk_surface, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
            ASurfaceTransaction_reparent(tx, s.vk_surface, nullptr);
            ASurfaceTransaction_apply(tx);
            ASurfaceTransaction_delete(tx);
        }
        ASurfaceControl_release(s.vk_surface);
        s.vk_surface = nullptr;
    }
    if (s.vk_current_ahb) {
        AHardwareBuffer_release(s.vk_current_ahb);
        s.vk_current_ahb = nullptr;
    }
    s.vk_visible = false;
}

void release_root_surfaces(Session &s) {
    if (s.bg_surface || s.root_surface) {
        if (ASurfaceTransaction *tx = ASurfaceTransaction_create()) {
            if (s.bg_surface) {
                ASurfaceTransaction_setVisibility(tx, s.bg_surface, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
                ASurfaceTransaction_reparent(tx, s.bg_surface, nullptr);
            }
            if (s.root_surface) {
                ASurfaceTransaction_setVisibility(tx, s.root_surface, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
                ASurfaceTransaction_reparent(tx, s.root_surface, nullptr);
            }
            ASurfaceTransaction_apply(tx);
            ASurfaceTransaction_delete(tx);
        }
    }
    if (s.bg_surface) {
        ASurfaceControl_release(s.bg_surface);
        s.bg_surface = nullptr;
    }
    if (s.root_surface) {
        ASurfaceControl_release(s.root_surface);
        s.root_surface = nullptr;
    }
    s.bg_w = s.bg_h = 0;
}

void layout_popup(const Session &s, const HostWindow &w, ASurfaceTransaction *tx, int z) {
    if (s.width <= 0 || s.height <= 0 || s.vp_rect[2] <= 0 || s.vp_rect[3] <= 0) {
        ASurfaceTransaction_setVisibility(tx, w.layer, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
        return;
    }
    const auto &g = w.geometry;
    auto project = [&](int axis, int64_t pos) {
        const double extent = s.primary ? (axis ? s.primary->geometry.height : s.primary->geometry.width)
                                        : (axis ? s.height : s.width);
        return int32_t(std::clamp(s.vp_rect[axis] + std::round(pos * double(s.vp_rect[axis + 2]) / extent),
                                  double(INT_MIN / 2), double(INT_MAX / 2)));
    };
    const auto x = client_offset(s, w, true), y = client_offset(s, w, false);
    const int32_t dl = project(0, x);
    const int32_t dt = project(1, y);
    const int32_t dr = project(0, x + g.width);
    const int32_t db = project(1, y + g.height);
    const int32_t popup_vp[4] = {dl, dt, dr - dl, db - dt};
    umeshu_host::SurfaceRect src{}, dst{};
    if (!umeshu_host::clip_surface_geometry(w.buffer_width, w.buffer_height, popup_vp, s.view_w, s.view_h, src, dst)) {
        ASurfaceTransaction_setVisibility(tx, w.layer, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
        return;
    }
    ASurfaceTransaction_setZOrder(tx, w.layer, z);
    ASurfaceTransaction_setGeometry(tx, w.layer, to_arect(src), to_arect(dst), 0);
    ASurfaceTransaction_setVisibility(tx, w.layer, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
}

void update_popup_layers(Session &s, ASurfaceTransaction *tx = nullptr) {
    const bool own_transaction = !tx;
    int z = 2; // Solid black bg at 0, content layer at 1, popups at >= 2.
    for (auto &w : s.windows) {
        if (!w.layer || !w.buffer_width) continue;
        if (!tx && !(tx = ASurfaceTransaction_create())) return;
        layout_popup(s, w, tx, z++);
    }
    if (tx && own_transaction) {
        ASurfaceTransaction_apply(tx);
        ASurfaceTransaction_delete(tx);
    }
}

void detach_popups(Session &s) {
    s.pointer_capture = nullptr;
    s.blocked_press = false;
    for (auto &w : s.windows) w.detach();
}

void update_vk_surface_geometry(Session &s) {
    const bool has_vk = s.vk_surface && s.vk_visible && s.width > 0 && s.height > 0 &&
                        s.vp_rect[2] > 0 && s.vp_rect[3] > 0;
    const bool has_bg = s.bg_surface && s.view_w > 0 && s.view_h > 0 &&
                        (s.bg_w != s.view_w || s.bg_h != s.view_h);
    if (!has_vk && !has_bg) {
        update_popup_layers(s);
        s.vk_geom_dirty = true;
        return;
    }
    if (ASurfaceTransaction *tx = ASurfaceTransaction_create()) {
        if (has_bg) {
            ARect full{0, 0, s.view_w, s.view_h};
            ASurfaceTransaction_setGeometry(tx, s.bg_surface, full, full, 0);
            s.bg_w = s.view_w;
            s.bg_h = s.view_h;
        }
        if (has_vk) {
            const int32_t src_w = s.vk_src_w > 0 ? s.vk_src_w : s.width;
            const int32_t src_h = s.vk_src_h > 0 ? s.vk_src_h : s.height;
            umeshu_host::SurfaceRect src{}, dst{};
            if (umeshu_host::clip_surface_geometry(src_w, src_h, s.vp_rect, s.view_w, s.view_h, src, dst)) {
                ASurfaceTransaction_setGeometry(tx, s.vk_surface, to_arect(src), to_arect(dst), 0);
                ASurfaceTransaction_setVisibility(tx, s.vk_surface, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
            } else {
                ASurfaceTransaction_setVisibility(tx, s.vk_surface, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
            }
            s.vk_geom_dirty = false;
        } else {
            s.vk_geom_dirty = true;
        }
        update_popup_layers(s, tx);
        ASurfaceTransaction_apply(tx);
        ASurfaceTransaction_delete(tx);
        return;
    }
    update_popup_layers(s);
    s.vk_geom_dirty = true;
}

bool set_view_size(Session &s, jint w, jint h) {
    if (s.view_w == w && s.view_h == h && !s.needs_full_clear && s.vp_rect[2] > 0 && s.vp_rect[3] > 0) return true;
    if (s.vk_presenter) s.vk_presenter->invalidate();
    s.view_w = w;
    s.view_h = h;
    s.needs_full_clear = true;
    s.cleared_buffers = 4;
#ifdef UMESHU_HAS_RUST_HOST
    if (!umeshu_host_session_set_view_size(s.geometry, std::max(0, w), std::max(0, h), s.vp_rect))
        return false;
#else
    if (w <= 0 || h <= 0 || s.width <= 0 || s.height <= 0) {
        s.scale_x = s.scale_y = 0;
        return false;
    }
    if (s.scaling_mode == 2) {
        s.scale_x = double(w) / s.width;
        s.scale_y = double(h) / s.height;
        s.vp_rect[0] = s.left = 0;
        s.vp_rect[1] = s.top = 0;
        s.vp_rect[2] = w;
        s.vp_rect[3] = h;
    } else if (s.scaling_mode == 1 && w >= s.width && h >= s.height) {
        jint factor = std::min(w / s.width, h / s.height);
        s.scale_x = s.scale_y = double(factor);
        s.vp_rect[2] = s.width * factor;
        s.vp_rect[3] = s.height * factor;
        s.vp_rect[0] = s.left = (w - s.vp_rect[2]) / 2;
        s.vp_rect[1] = s.top = (h - s.vp_rect[3]) / 2;
    } else {
        const double sx = double(w) / s.width, sy = double(h) / s.height;
        s.scale_x = s.scale_y = s.scaling_mode == 3 ? std::max(sx, sy) : std::min(sx, sy);
        s.vp_rect[2] = jint(std::clamp(std::round(s.width * s.scale_x), 1., double(INT_MAX)));
        s.vp_rect[3] = jint(std::clamp(std::round(s.height * s.scale_y), 1., double(INT_MAX)));
        s.vp_rect[0] = s.left = jint(std::floor((w - s.vp_rect[2]) / 2.));
        s.vp_rect[1] = s.top = jint(std::floor((h - s.vp_rect[3]) / 2.));
    }
#endif
    update_vk_surface_geometry(s);
    return true;
}

bool set_content_size(Session &s, uint32_t w, uint32_t h) {
    if (!w || !h || w > INT_MAX || h > INT_MAX) return false;
    if (uint32_t(s.width) == w && uint32_t(s.height) == h) return true;
#ifdef UMESHU_HAS_RUST_HOST
    if (!umeshu_host_session_set_content_size(s.geometry, w, h)) return false;
#endif
    if (s.vk_presenter) s.vk_presenter->invalidate(true);
    s.width = w;
    s.height = h;
    s.stat_width.store(w, std::memory_order_relaxed);
    s.stat_height.store(h, std::memory_order_relaxed);
    s.needs_full_clear = true;
    s.cleared_buffers = 4;
    s.vk_geom_dirty = true;
    if (s.view_w > 0 && s.view_h > 0) {
        if (!set_view_size(s, s.view_w, s.view_h)) return false;
        if (s.buf_w > 0 || s.buf_h > 0) sync_buffer_geometry(s);
    }
    return true;
}

void restore_primary_content_size(Session &s) {
    if (s.primary && s.primary->geometry.width > 0 && s.primary->geometry.height > 0) {
        set_content_size(s, s.primary->geometry.width, s.primary->geometry.height);
    }
}

void select_primary(Session &s, HostWindow *primary) {
    if (s.primary != primary) {
        s.deferred.fd = -1;
        release_gdi_ahbs(s);
        if (s.primary && !s.primary->popup) s.primary->detach();
        if (!s.vk_swapchain_active) {
            if (s.vk_presenter) s.vk_presenter->invalidate(true);
            s.needs_full_clear = true;
            s.cleared_buffers = 4;
        }
    }
    s.primary = primary;
    s.primary_peer.reset();
    if (primary) {
        const auto &peer = primary->owner;
        s.primary_peer = peer_accepts_input(*peer) ? peer : find_input_peer(s, peer->pid);
        if (!s.vk_swapchain_active) {
            set_content_size(s, primary->geometry.width, primary->geometry.height);
        }
    }
    s.active_pid = primary ? primary->owner->pid : 0;
    s.stat_pid.store(s.active_pid, std::memory_order_relaxed);
}

void clear_inferred_popups(Session &s) {
    s.windows.remove_if([&](HostWindow &w) {
        if (!w.inferred) return false;
        if (s.pointer_capture == &w) s.pointer_capture = nullptr;
        return true;
    });
}

void restore_primary(Session &s) {
    clear_inferred_popups(s);
    auto it = std::find_if(s.windows.rbegin(), s.windows.rend(), [](const auto &w) { return !w.popup; });
    select_primary(s, it == s.windows.rend() ? nullptr : &*it);
}

void remove_windows(Session &s, const Peer &owner, const uint64_t *id = nullptr) {
    bool primary_removed = false;
    s.windows.remove_if([&](HostWindow &w) {
        if (id ? (w.owner->pid != owner.pid || w.geometry.window_id != *id) : w.owner.get() != &owner)
            return false;
        if (s.pointer_capture == &w) s.pointer_capture = nullptr;
        if (s.primary == &w) {
            primary_removed = true;
            s.primary = nullptr;
        }
        return true;
    });
    if (primary_removed) {
        restore_primary(s);
        update_popup_layers(s);
    }
}

void window_geometry(Session &s, const std::shared_ptr<Peer> &peer, umeshu_window_geometry_payload g) {
    g.window_id = umeshu_host::window_id(g.window_id);
    auto it = std::find_if(s.windows.begin(), s.windows.end(), [&](const HostWindow &w) {
        return w.owner->pid == peer->pid && w.geometry.window_id == g.window_id;
    });
    const bool popup = g.state == UMESHU_WINDOW_VISIBLE_POPUP ||
        (g.reserved & (UMESHU_WINDOW_FLAG_POPUP | UMESHU_WINDOW_FLAG_MODAL)) ||
        (g.state != UMESHU_WINDOW_VISIBLE_PRIMARY && it != s.windows.end() && it->popup);
    const bool restore_after_swapchain = !popup && s.swapchain_pid == peer->pid &&
        same_primary(s.swapchain_window, g.window_id) &&
        (g.state == UMESHU_WINDOW_DESTROYED || (g.reserved & UMESHU_WINDOW_FLAG_SWAPCHAIN_INACTIVE));
    if (restore_after_swapchain) {
        if (g.state == UMESHU_WINDOW_DESTROYED && s.swapchain_window != g.window_id)
            for (auto &source : s.peers)
                if (source->pid == peer->pid) source->slots.erase(s.swapchain_window);
        set_swapchain_owner(s, nullptr, 0);
        if (s.primary) s.primary->detach();
    }
    if (g.state == UMESHU_WINDOW_DESTROYED) {
        remove_windows(s, *peer, &g.window_id);
        for (auto &source : s.peers) {
            if (source->pid != peer->pid) continue;
            source->slots.erase(g.window_id);
            if (s.deferred.fd == source->fd && s.deferred.frame.window_id == g.window_id) s.deferred.fd = -1;
        }
        if (restore_after_swapchain) restore_primary_content_size(s);
        return;
    }
    if (!g.width || !g.height || g.width > INT_MAX || g.height > INT_MAX) {
        if (restore_after_swapchain) restore_primary_content_size(s);
        return;
    }
    if (!popup && g.state != UMESHU_WINDOW_VISIBLE_PRIMARY && g.state != UMESHU_WINDOW_RESIZED) {
        if (restore_after_swapchain) restore_primary_content_size(s);
        return;
    }
    if (it == s.windows.end()) {
        if (s.windows.size() >= kMaxWindows) {
            if (restore_after_swapchain) restore_primary_content_size(s);
            return;
        }
        it = s.windows.emplace(it, peer, g);
    }
    if (s.primary == &*it && s.deferred.fd >= 0 &&
        (s.deferred.frame.width != g.width || s.deferred.frame.height != g.height))
        s.deferred.fd = -1;
    if (it->popup && g.state == UMESHU_WINDOW_RESIZED && !g.reserved)
        g.reserved = it->geometry.reserved & (UMESHU_WINDOW_FLAG_POPUP | UMESHU_WINDOW_FLAG_MODAL);
    if (peer_accepts_input(*peer)) it->owner = peer;
    it->geometry = g;
    it->popup = popup;
    it->inferred = false;
    if (popup) {
        if ((g.reserved & UMESHU_WINDOW_FLAG_MODAL) ||
            (s.pointer_capture == &*it && (g.reserved & UMESHU_WINDOW_FLAG_DISABLED)))
            s.pointer_capture = nullptr;
        s.windows.splice(s.windows.end(), s.windows, it);
        if (s.primary == &*it) restore_primary(s);
        else if (restore_after_swapchain) restore_primary_content_size(s);
    } else {
        if (!(g.reserved & UMESHU_WINDOW_FLAG_DISABLED)) it->detach();
        if (s.pointer_capture == &*it) s.pointer_capture = nullptr;
        // Keep primary candidates below all popups, in activation order.
        auto first_popup = std::find_if(s.windows.begin(), s.windows.end(), [](const auto &w) { return w.popup; });
        s.windows.splice(first_popup, s.windows, it);
        select_primary(s, &*it);
        if (!s.primary_disabled()) clear_inferred_popups(s);
    }
    update_popup_layers(s);
}

umeshu_surface_delivered_payload surface_delivery(const Session &s) {
    return {1, s.surface_gen, uint32_t(s.view_w), uint32_t(s.view_h), s.surface_producer,
            UMESHU_DELIVERY_SHARED_AHB_FALLBACK, s.surface_flags};
}

// For a 1:1 content rect the returned lock rectangle includes any BufferQueue copy-back damage.
bool frame_damage(const Session &s, const umeshu_frame_present_payload &f, ARect &rect) {
    if (s.needs_full_clear || s.buf_w <= 0 || s.buf_h <= 0 ||
        s.buf_vp[0] < 0 || s.buf_vp[1] < 0 ||
        uint32_t(s.buf_vp[2]) != f.width || uint32_t(s.buf_vp[3]) != f.height ||
        s.buf_vp[0] + s.buf_vp[2] > s.buf_w || s.buf_vp[1] + s.buf_vp[3] > s.buf_h ||
        !umeshu_host::valid_damage(f.dirty_rects, f.dirty_count, f.width, f.height)) return false;
    rect = {s.buf_w, s.buf_h, 0, 0};
    for (uint32_t i = 0; i < f.dirty_count; ++i) {
        const auto &d = f.dirty_rects[i];
        rect.left = std::min(rect.left, s.buf_vp[0] + int32_t(d.x));
        rect.top = std::min(rect.top, s.buf_vp[1] + int32_t(d.y));
        rect.right = std::max(rect.right, s.buf_vp[0] + int32_t(d.x + d.width));
        rect.bottom = std::max(rect.bottom, s.buf_vp[1] + int32_t(d.y + d.height));
    }
    return rect.left < rect.right && rect.top < rect.bottom;
}

void blit(const ANativeWindow_Buffer &buf, const int32_t (&vp)[4], const Peer::Slot &slot,
          const uint32_t *src, ARect area) {
    const int left = std::clamp(vp[0], 0, buf.width), top = std::clamp(vp[1], 0, buf.height);
    const int right = std::clamp(vp[0] + vp[2], left, buf.width);
    const int bottom = std::clamp(vp[1] + vp[3], top, buf.height);
    const int x0 = std::clamp(left, area.left, area.right), x1 = std::clamp(right, area.left, area.right);
    const bool scaled = uint32_t(vp[2]) != slot.width || uint32_t(vp[3]) != slot.height;
    std::vector<uint32_t> sx;
    if (scaled) {
        sx.resize(x1 - x0);
        for (int x = x0; x < x1; ++x) sx[x - x0] = uint64_t(x - vp[0]) * slot.width / vp[2];
    }
    constexpr uint32_t black = 0xff000000;
    for (int y = area.top; y < area.bottom; ++y) {
        auto *dst = static_cast<uint32_t *>(buf.bits) + size_t(y) * buf.stride;
        if (y < top || y >= bottom || x0 == x1) {
            std::fill(dst + area.left, dst + area.right, black);
            continue;
        }
        if (area.left < x0) std::fill(dst + area.left, dst + x0, black);
        if (x1 < area.right) std::fill(dst + x1, dst + area.right, black);
        const size_t sy = scaled ? uint64_t(y - vp[1]) * slot.height / vp[3] : y - vp[1];
        auto *row = src + sy * slot.stride_pixels;
        if (scaled) {
            for (int x = x0; x < x1; ++x) dst[x] = row[sx[x - x0]];
        } else {
            memcpy(dst + x0, row + (x0 - vp[0]), size_t(x1 - x0) * sizeof(*dst));
        }
    }
}

// The callback may run after detach. It holds no Session pointer or render lock.
struct PreviousOutput {
    ASurfaceControl *surface;
    std::shared_ptr<umeshu_host::OutputRelease> release;
};

void output_released(void *context, ASurfaceTransactionStats *stats) {
    std::unique_ptr<PreviousOutput> previous(static_cast<PreviousOutput *>(context));
    previous->release->fd.store(ASurfaceTransactionStats_getPreviousReleaseFenceFd(stats, previous->surface));
    ASurfaceControl_release(previous->surface);
}

bool submit_ahb(Session &s, AHardwareBuffer *ahb, int32_t w, int32_t h, int fence_fd,
                const umeshu_host::PresentOutcome &outcome, uint32_t slot_index) {
    ASurfaceTransaction *tx = ASurfaceTransaction_create();
    if (!tx) {
        if (fence_fd >= 0) close(fence_fd);
        if (s.vk_presenter) s.vk_presenter->invalidate(true);
        return false;
    }
    if (!ensure_root_surfaces(s, tx) || !s.vk_surface) {
        ASurfaceTransaction_delete(tx);
        if (fence_fd >= 0) close(fence_fd);
        return false;
    }
    umeshu_host::SurfaceRect src_rect{}, dst_rect{};
    const bool visible_geom = umeshu_host::clip_surface_geometry(
        w, h, s.vp_rect, s.view_w, s.view_h, src_rect, dst_rect);
    AHardwareBuffer_acquire(ahb);
    const bool configure_layer = !s.vk_visible || s.vk_geom_dirty || s.vk_src_w != w || s.vk_src_h != h;
    if (configure_layer) {
        ASurfaceTransaction_setZOrder(tx, s.vk_surface, 1);
        ASurfaceTransaction_setBufferTransparency(tx, s.vk_surface, ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE);
        if (visible_geom) {
            ASurfaceTransaction_setGeometry(tx, s.vk_surface, to_arect(src_rect), to_arect(dst_rect), 0);
            ASurfaceTransaction_setVisibility(tx, s.vk_surface, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
        } else {
            ASurfaceTransaction_setVisibility(tx, s.vk_surface, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
        }
    }
    if (s.capture_enabled) {
        if (s.capture_fence >= 0) close(s.capture_fence);
        s.capture_fence = fence_fd < 0 ? -1 : fcntl(fence_fd, F_DUPFD_CLOEXEC, 0);
        if (fence_fd >= 0 && s.capture_fence < 0) s.capture_fence = -2;
    }
    ASurfaceTransaction_setBuffer(tx, s.vk_surface, ahb, fence_fd); // Transfers fd ownership.
    if (!configure_layer && outcome.damage_count && outcome.damage_count <= outcome.damage.size()) {
        using SetDamage = void (*)(ASurfaceTransaction *, ASurfaceControl *, const ARect *, uint32_t);
        static const auto set_damage = reinterpret_cast<SetDamage>(
            dlsym(RTLD_DEFAULT, "ASurfaceTransaction_setDamageRegion"));
        ARect rects[UMESHU_DISPLAY_MAX_DAMAGE_RECTS];
        uint32_t count = 0;
        for (size_t i = 0; i < outcome.damage_count; ++i) {
            const auto &d = outcome.damage[i];
            if (!d.width || !d.height || d.x >= uint32_t(w) || d.y >= uint32_t(h) ||
                d.width > uint32_t(w) - d.x || d.height > uint32_t(h) - d.y) {
                count = 0;
                break;
            }
            rects[count++] = {int32_t(d.x), int32_t(d.y), int32_t(d.x + d.width), int32_t(d.y + d.height)};
        }
        // Leave the default full damage for any invalid region.
        if (set_damage && count) set_damage(tx, s.vk_surface, rects, count);
    }
    if (s.vk_current_release) {
        auto *previous = new (std::nothrow) PreviousOutput{s.vk_surface, s.vk_current_release};
        if (previous) {
            ASurfaceControl_acquire(s.vk_surface);
            ASurfaceTransaction_setOnComplete(tx, previous, output_released);
        }
    }
    ASurfaceTransaction_apply(tx);
    ASurfaceTransaction_delete(tx);
    if (s.vk_current_ahb) AHardwareBuffer_release(s.vk_current_ahb);
    s.vk_current_ahb = ahb;
    s.vk_current_release = outcome.release;
    s.vk_src_w = w;
    s.vk_src_h = h;
    if (!s.vk_visible) {
        __android_log_print(ANDROID_LOG_INFO, "umeshu_host",
            "presented first SurfaceControl AHB frame %dx%d src(%d,%d,%d,%d) -> dst(%d,%d,%d,%d) view=%dx%d mode=%d slot=%u",
            w, h, src_rect.left, src_rect.top, src_rect.right, src_rect.bottom,
            dst_rect.left, dst_rect.top, dst_rect.right, dst_rect.bottom,
            s.view_w, s.view_h, s.scaling_mode, slot_index);
    }
    s.vk_visible = true;
    s.vk_geom_dirty = false;
    s.content_frame = ++s.presented_frames;
    s.stat_frames.store(s.presented_frames, std::memory_order_relaxed);
    return true;
}

void sync_presenter_settings(Session &s) {
    s.vk_presenter->set_upscaler_mode(s.vk_upscaler_mode);
    s.vk_presenter->set_damage_overlay(s.vk_damage_overlay);
    s.vk_presenter->set_dedup_enabled(s.vk_dedup_enabled);
    s.vk_presenter->set_video_hint(s.video_hint);
}

void refresh_retained_frame(Session &s) {
    if (!s.vk_presenter) return;
    sync_presenter_settings(s);
    if (!s.vk_surface || !s.vk_visible || !s.vk_presenter->has_retained_input() ||
        s.vp_rect[2] <= 0 || s.vp_rect[3] <= 0) return;
    // Off publishes a 1x snapshot. Leave it visible until the next GDI
    // frame has actually been posted.
    const auto result = s.vk_presenter->reprocess_retained_frame();
    refresh_presenter_stats(s);
    if (result.action == umeshu_host::PresentAction::PresentOutputAhb)
        submit_ahb(s, result.output_ahb, result.output_w, result.output_h, result.release_fence_fd, result, 0);
}

bool prepare_content_surface(Session &s, bool init_presenter) {
    if (!s.root_surface || !s.bg_surface) {
        ASurfaceTransaction *tx = ASurfaceTransaction_create();
        if (!tx) return false;
        const bool ok = ensure_root_surfaces(s, tx);
        if (ok) ASurfaceTransaction_apply(tx);
        ASurfaceTransaction_delete(tx);
        if (!ok) return false;
    }
    if (!s.vk_surface) {
        s.vk_surface = ASurfaceControl_create(s.root_surface, "umeshu-content");
        if (!s.vk_surface) {
            __android_log_print(ANDROID_LOG_ERROR, "umeshu_host",
                "ASurfaceControl_create failed for content %dx%d", s.width, s.height);
            return false;
        }
        s.vk_geom_dirty = true;
    }
    if (init_presenter && !s.vk_presenter) {
        s.vk_presenter.reset(new (std::nothrow) umeshu_host::HostVulkanPresenter());
        if (s.vk_presenter) sync_presenter_settings(s);
    }
    if ((!s.vk_visible || s.needs_full_clear) && s.vk_presenter) s.vk_presenter->invalidate();
    return true;
}

bool prepare_vk_surface(Session &s) {
    return prepare_content_surface(s, true);
}

void clear_vk_background(Session &s) {
    // Solid black bg_surface at z=0 covers [0..view_w, 0..view_h] in hardware without
    // locking or mutating s.host_window's ANativeWindow buffers.
    s.needs_full_clear = false;
    s.cleared_buffers = 0;
}

AHardwareBuffer *allocate_cpu_buffer(Session &s, uint32_t width, uint32_t height) {
    AHardwareBuffer_Desc desc{};
    desc.width = width;
    desc.height = height;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
    if (s.vk_presenter && s.vk_presenter->available()) return s.vk_presenter->allocate_popup(desc);
    AHardwareBuffer *ahb = nullptr;
    int rc = AHardwareBuffer_allocate(&desc, &ahb);
    if (rc == ENOMEM || rc == -ENOMEM) rc = AHardwareBuffer_allocate(&desc, &ahb);
    return rc ? nullptr : ahb;
}

bool copy_regions(AHardwareBuffer *buffer, const Peer::Slot &slot, const DamageRegions &updates) {
    AHardwareBuffer_Desc desc{};
    AHardwareBuffer_describe(buffer, &desc);
    void *bits = nullptr;
    if (desc.stride < slot.width || desc.height < slot.height ||
        AHardwareBuffer_lock(buffer, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &bits)) return false;
    for (auto r : updates) {
        for (uint32_t y = r.y; y < r.y + r.height; ++y) {
            memcpy(static_cast<uint32_t *>(bits) + size_t(y) * desc.stride + r.x,
                   static_cast<const uint32_t *>(slot.mapping) + size_t(y) * slot.stride_pixels + r.x,
                   size_t(r.width) * sizeof(uint32_t));
        }
    }
    return AHardwareBuffer_unlock(buffer, nullptr) == 0;
}

bool present_gdi_via_ahb(Session &s, int source, const Peer::Slot &slot, const umeshu_frame_present_payload &f) {
    if (s.vp_rect[2] <= 0 || s.vp_rect[3] <= 0 || !prepare_content_surface(s, false)) return false;
    const bool reset = s.gdi_ahb_w != f.width || s.gdi_ahb_h != f.height || s.gdi_generation != f.generation ||
                       s.gdi_source != source || s.gdi_window != f.window_id;
    if (reset) {
        if (s.vk_presenter) s.vk_presenter->invalidate(true);
        release_gdi_ahbs(s);
        s.gdi_ahb_w = f.width;
        s.gdi_ahb_h = f.height;
        s.gdi_generation = f.generation;
        s.gdi_source = source;
        s.gdi_window = f.window_id;
    }

    size_t idx = s.gdi_ahb_cursor;
    size_t tried = 0;
    while (tried < s.gdi_ahbs.size() && !s.gdi_ahbs[idx].available()) {
        idx = (idx + 1) % s.gdi_ahbs.size();
        ++tried;
    }
    auto &output = s.gdi_ahbs[idx];
    // All slots busy. SurfaceFlinger retains its own reference. Drop our
    // reference, never write the old AHB and never grow the pool.
    if (tried == s.gdi_ahbs.size()) output.reset();
    const DamageRegions full({0, 0, f.width, f.height});
    if (!output.ahb) {
        output.ahb = allocate_cpu_buffer(s, f.width, f.height);
        if (!output.ahb) return false;
        output.debt = full;
    }
    DamageRegions damage;
    if (reset || s.needs_full_clear || !umeshu_host::valid_damage(f.dirty_rects, f.dirty_count, f.width, f.height)) {
        damage = full;
    } else {
        for (uint32_t i = 0; i < f.dirty_count; ++i) {
            const auto &r = f.dirty_rects[i];
            damage.include({r.x, r.y, r.width, r.height});
        }
    }
    auto copies = output.debt;
    copies.include(damage);
    if (!copy_regions(output.ahb, slot, copies)) return false;

    umeshu_host::PresentOutcome outcome{};
    outcome.release = std::make_shared<umeshu_host::OutputRelease>();
    outcome.damage_count = damage.size();
    std::copy(damage.begin(), damage.end(), outcome.damage.begin());
    if (!submit_ahb(s, output.ahb, int32_t(f.width), int32_t(f.height), -1, outcome, uint32_t(idx)))
        return false;
    output.release = outcome.release;
    output.debt = {};
    for (auto &other : s.gdi_ahbs)
        if (other.ahb && &other != &output) other.debt.include(damage);
    s.gdi_ahb_cursor = (idx + 1) % s.gdi_ahbs.size();
    clear_vk_background(s);
    return true;
}

// Each popup has its own child layer. SurfaceFlinger retains the submitted buffer
// until replacement, so closing a modal exposes the live Vulkan or GDI canvas.
void present_popup(Session &s, HostWindow &w, const Peer::Slot &slot, int &fence_fd) {
    if (!s.root_surface || !s.bg_surface) {
        ASurfaceTransaction *init_tx = ASurfaceTransaction_create();
        if (!init_tx) return;
        const bool ok = ensure_root_surfaces(s, init_tx);
        if (ok) ASurfaceTransaction_apply(init_tx);
        ASurfaceTransaction_delete(init_tx);
        if (!ok) return;
    }
    if (!w.layer) w.layer = ASurfaceControl_create(s.root_surface, "umeshu-popup");
    if (!w.layer) return;
    AHardwareBuffer *buffer = slot.ahb;
    std::unique_ptr<AHardwareBuffer, decltype(&AHardwareBuffer_release)> owned(nullptr, AHardwareBuffer_release);
    if (!buffer) {
        buffer = allocate_cpu_buffer(s, slot.width, slot.height);
        owned.reset(buffer);
        if (!buffer || !copy_regions(buffer, slot, DamageRegions({0, 0, slot.width, slot.height}))) return;
    }
    auto *tx = ASurfaceTransaction_create();
    if (!tx) return;
    w.buffer_width = int32_t(slot.width);
    w.buffer_height = int32_t(slot.height);
    ASurfaceTransaction_setBuffer(tx, w.layer, buffer, std::exchange(fence_fd, -1));
    // Protocol v2 carries per-pixel alpha but no layered/color-key flags.
    ASurfaceTransaction_setBufferTransparency(tx, w.layer, ASURFACE_TRANSACTION_TRANSPARENCY_TRANSLUCENT);
    update_popup_layers(s, tx);
    ASurfaceTransaction_apply(tx);
    ASurfaceTransaction_delete(tx);
    s.stat_frames.store(++s.presented_frames, std::memory_order_relaxed);
}

void present_shared_frame(Session &s, Peer &peer, const umeshu_frame_present_payload &f) {
    auto slots = peer.slots.find(f.window_id);
    if (slots == peer.slots.end()) return;
    const auto &slot = slots->second[f.slot_index];
    if (!slot.mapping || slot.fd < 0 || slot.generation != f.generation ||
        slot.width != f.width || slot.height != f.height ||
        slot.ahb_format != WINDOW_FORMAT_RGBA_8888) return;
    std::lock_guard lock(s.render_mutex);
    if (!s.host_window || !s.surface_active || s.surface_gen != f.generation) return;
    FrameWork work{s};
    auto *window = s.window(peer, f.window_id);
    if (window && window->popup) {
        int unused = -1;
        present_popup(s, *window, slot, unused);
        return;
    }
    if ((s.vk_upscaler_mode != UMESHU_DISPLAY_UPSCALER_OFF || s.vk_damage_overlay) &&
        s.vp_rect[2] > 0 && s.vp_rect[3] > 0 && (!s.vk_presenter || s.vk_presenter->available()) &&
        prepare_vk_surface(s) && s.vk_presenter) {
        // A filtered frame advances a different reference image.
        if (s.gdi_generation) release_gdi_ahbs(s);
        umeshu_display_rect rects[UMESHU_MAX_DIRTY_RECTS];
        const uint32_t count = umeshu_host::valid_damage(f.dirty_rects, f.dirty_count, f.width, f.height)
            ? f.dirty_count : 0;
        for (uint32_t i = 0; i < count; ++i) {
            const auto &d = f.dirty_rects[i];
            rects[i] = {d.x, d.y, d.width, d.height};
        }
        const auto result = s.vk_presenter->process_rgba_frame(static_cast<const uint8_t *>(slot.mapping),
            f.width, f.height, slot.stride_pixels, rects, count);
        refresh_presenter_stats(s);
        if (result.action == umeshu_host::PresentAction::Skip) return;
        if (result.action == umeshu_host::PresentAction::PresentOutputAhb) {
            clear_vk_background(s);
            if (submit_ahb(s, result.output_ahb, result.output_w, result.output_h, result.release_fence_fd,
                           result, f.slot_index)) return;
        }
    }
    if (present_gdi_via_ahb(s, peer.fd, slot, f)) return;
    release_gdi_ahbs(s);
    if (s.vk_presenter) s.vk_presenter->invalidate(true);
    // Fallback if SurfaceControl/AHB is unavailable: paint to the parent window at 1:1 view resolution.
    if (s.vk_surface) {
        s.needs_full_clear = true;
        s.cleared_buffers = 4;
    }
    if (!sync_buffer_geometry(s)) return;
    ARect area{};
    bool partial = frame_damage(s, f, area);
    ANativeWindow_Buffer buf{};
    if (ANativeWindow_lock(s.host_window, &buf, partial ? &area : nullptr) != 0) return;
    if (!partial) area = {0, 0, buf.width, buf.height};
    bool valid = buf.bits && buf.format == WINDOW_FORMAT_RGBA_8888 && buf.stride >= buf.width &&
        buf.width == s.buf_w && buf.height == s.buf_h &&
        area.left >= 0 && area.top >= 0 && area.right <= buf.width && area.bottom <= buf.height &&
        area.left < area.right && area.top < area.bottom && s.buf_vp[2] > 0 && s.buf_vp[3] > 0;
    if (valid) blit(buf, s.buf_vp, slot, static_cast<const uint32_t *>(slot.mapping), area);
    if (ANativeWindow_unlockAndPost(s.host_window) == 0 && valid) {
        if (s.vk_surface) release_vk_surface(s);
        if (s.root_surface || s.bg_surface) release_root_surfaces(s);
        s.content_frame = ++s.presented_frames;
        s.stat_frames.store(s.presented_frames, std::memory_order_relaxed);
        if (s.cleared_buffers && --s.cleared_buffers == 0) s.needs_full_clear = false;
    }
}

void present_ahb_frame(Session &s, Peer &peer, const Peer::Slot &slot, const umeshu_frame_present_payload &f, int acquire_fence_fd) {
    struct FenceGuard {
        int fd;
        ~FenceGuard() { if (fd >= 0) close(fd); }
    } fence{acquire_fence_fd};

    if (!slot.ahb || slot.generation != f.generation ||
        slot.width != f.width || slot.height != f.height) return;
    std::lock_guard lock(s.render_mutex);
    if (!s.host_window || !s.surface_active || s.surface_gen != f.generation) return;
    if (s.vp_rect[2] <= 0 || s.vp_rect[3] <= 0) return;
    FrameWork work{s};
    if (auto *window = s.window(peer, f.window_id); window && window->popup) {
        present_popup(s, *window, slot, fence.fd);
        return;
    }
    if (!prepare_vk_surface(s)) return;
    if (!s.vk_swapchain_active || s.swapchain_peer_fd != peer.fd || s.swapchain_window != f.window_id)
        set_swapchain_owner(s, &peer, f.window_id);
    clear_vk_background(s);
    umeshu_host::PresentOutcome outcome;
    if (s.vk_presenter && s.vk_presenter->available()) {
        outcome = s.vk_presenter->process_frame(f.slot_index, f.generation, slot.ahb,
                                                 slot.width, slot.height, fence.fd);
    }
    refresh_presenter_stats(s);
    using umeshu_host::PresentAction;
    if (outcome.action != PresentAction::FallbackPassthrough) fence.fd = -1;
    switch (outcome.action) {
    case PresentAction::Skip:
        break; // Deduplicated primary Present still claims the canvas.
    case PresentAction::PresentOutputAhb:
        if (!submit_ahb(s, outcome.output_ahb, outcome.output_w, outcome.output_h,
                        outcome.release_fence_fd, outcome, f.slot_index)) return;
        break;
    case PresentAction::PresentOriginal:
        if (!submit_ahb(s, slot.ahb, slot.width, slot.height, outcome.release_fence_fd, outcome, f.slot_index))
            return;
        break;
    case PresentAction::FallbackPassthrough:
        if (!submit_ahb(s, slot.ahb, slot.width, slot.height, std::exchange(fence.fd, -1), outcome, f.slot_index))
            return;
        break;
    }
    // A newer primary frame supersedes pending GDI even when the window
    // and producer are unchanged. Popups and failed submissions exit above.
    s.deferred.fd = -1;
    s.last_vk_present_ms = umeshu_sock_now_ms();
}

template<class T>
T read_payload(const Peer &peer) {
    T value;
    memcpy(&value, peer.reader.payload, sizeof(value));
    return value;
}

int admit_peer(Session &s, const std::shared_ptr<Peer> &peer) {
    if (peer->reader.header.kind != UMESHU_MSG_HANDSHAKE || peer->reader.fd_count) return -EPROTO;
    auto hello = read_payload<umeshu_handshake_payload>(*peer);
    if (!hello.pid || hello.pid > INT_MAX || hello.client_role < UMESHU_ROLE_WINEANDROID_DRV ||
        hello.client_role > UMESHU_ROLE_EXEC_PROBE) return -EPROTO;
    std::lock_guard lock(s.mutex);
    if (s.closed) return -ENOTCONN;
    umeshu_handshake_ack_payload ack{s.display_w, s.display_h, s.max_refresh_mhz, 0};
    int rc = send_to(*peer, UMESHU_MSG_HANDSHAKE_ACK, ack);
    if (rc) return rc;
    std::lock_guard render(s.render_mutex);
    if (s.surface_active && (rc = send_to(*peer, UMESHU_MSG_SURFACE_DELIVERED, surface_delivery(s)))) return rc;
    if (s.lifecycle_cmd && (rc = send_to(*peer, UMESHU_MSG_LIFECYCLE_CMD,
            umeshu_lifecycle_cmd_payload{s.lifecycle_cmd, s.lifecycle_epoch}))) return rc;
    peer->pid = hello.pid;
    peer->role = hello.client_role;
    s.peers.push_back(peer);
    s.stat_peers.store(int64_t(s.peers.size()), std::memory_order_relaxed);
    return 0;
}

// Both session locks held. Never resize the main canvas from a dialog buffer.
bool prepare_window_frame(Session &s, const std::shared_ptr<Peer> &peer, const umeshu_frame_present_payload &f) {
    const bool vulkan = f.backend == UMESHU_BACKEND_VULKAN_SWAPCHAIN;
    auto *window = s.window(*peer, f.window_id);
    if (window && window->popup) return true;
    if (s.primary_disabled() && !window) {
        // Some producers send a dialog before its geometry. Center it until
        // the first geometry packet, or remove it when the owner is enabled.
        if (s.windows.size() >= kMaxWindows) return false;
        auto center = [](int32_t origin, int32_t extent, uint32_t size) {
            return int32_t(std::clamp<int64_t>(int64_t(origin) + (extent - int32_t(size)) / 2, INT_MIN, INT_MAX));
        };
        const auto &g = s.primary->geometry;
        umeshu_window_geometry_payload dialog{f.window_id,
            center(g.client_x, s.width, f.width), center(g.client_y, s.height, f.height),
            f.width, f.height, UMESHU_WINDOW_VISIBLE_POPUP, UMESHU_WINDOW_FLAG_POPUP | UMESHU_WINDOW_FLAG_MODAL};
        auto &popup = s.windows.emplace_back(peer, dialog);
        popup.popup = popup.inferred = true;
        return true;
    }
    const bool same = s.swapchain_pid == peer->pid && same_primary(s.swapchain_window, f.window_id);
    if (!vulkan && same && DeferredGdi::remaining(s.last_vk_present_ms, umeshu_sock_now_ms())) {
        s.deferred.remember(peer->fd, f);
        return false;
    }
    if (!vulkan || !same) s.deferred.fd = -1;
    if (!vulkan && s.vk_swapchain_active) set_swapchain_owner(s, nullptr, 0);
    if (window && window != s.primary) select_primary(s, window);
    if (vulkan && !window && (!s.primary || s.primary->owner->pid != peer->pid)) {
        HostWindow *pid_window = nullptr;
        for (auto it = s.windows.rbegin(); it != s.windows.rend(); ++it) {
            if (!it->popup && it->owner->pid == peer->pid && peer_accepts_input(*it->owner)) {
                pid_window = &*it;
                break;
            }
        }
        if (pid_window) {
            select_primary(s, pid_window);
        } else if (auto input_peer = find_input_peer(s, peer->pid)) {
            s.primary_peer = std::move(input_peer);
        }
    } else if (!s.primary) {
        s.primary_peer = peer_accepts_input(*peer) ? peer : find_input_peer(s, peer->pid);
    }
    s.active_pid = peer->pid;
    s.stat_pid.store(s.active_pid, std::memory_order_relaxed);
    return set_content_size(s, f.width, f.height);
}

int handle_packet(Session &s, const std::shared_ptr<Peer> &peer, PendingPresent &pending) {
    auto &reader = peer->reader;
    if (!peer->pid) return admit_peer(s, peer);
    const bool fd_ok = reader.header.kind == UMESHU_MSG_BUFFER_REGISTER
        ? reader.fd_count == 1
        : reader.header.kind == UMESHU_MSG_FRAME_PRESENT
            ? (reader.fd_count == 0 || reader.fd_count == 1)
            : reader.fd_count == 0;
    if (!fd_ok) {
        umeshu_sock_reader_reset_fds(&reader);
        return -EPROTO;
    }
    auto flush = [&] {
        if (!pending.active) return;
        auto f = pending.finalized();
        pending.clear();
        present_shared_frame(s, *peer, f);
    };
    switch (reader.header.kind) {
    case UMESHU_MSG_BUFFER_REGISTER: {
        auto r = read_payload<umeshu_buffer_register_payload>(*peer);
        r.window_id = umeshu_host::window_id(r.window_id);
        const int fd = reader.fds[0];
        reader.fd_count = 0;
        if (r.generation < s.stat_gen.load() || r.slot_index >= UMESHU_MAX_SWAPCHAIN_SLOTS ||
            !r.width || !r.height || r.width > INT_MAX || r.height > INT_MAX || r.stride_pixels < r.width || !r.ahb_format) {
            close(fd);
            break;
        }
        if (pending.active && pending.frame.window_id == r.window_id &&
            pending.frame.slot_index == r.slot_index) flush();
        if (!peer->slots.count(r.window_id) && peer->slots.size() >= kMaxWindows) {
            close(fd);
            break;
        }
        struct stat st{};
        if (fstat(fd, &st) != 0) {
            close(fd);
            break;
        }
        {
            std::lock_guard render(s.render_mutex);
            s.deferred.cancel_slot(peer->fd, r);
        }
        auto &slot = peer->slots[r.window_id][r.slot_index];
        if (S_ISSOCK(st.st_mode)) {
            AHardwareBuffer *ahb = nullptr;
            int rc = AHardwareBuffer_recvHandleFromUnixSocket(fd, &ahb);
            close(fd);
            if (rc == 0 && ahb) {
                slot.reset();
                slot.ahb = ahb;
                slot.generation = r.generation;
                slot.width = r.width;
                slot.height = r.height;
                slot.stride_pixels = r.stride_pixels;
                slot.ahb_format = r.ahb_format;
            } else {
                __android_log_print(ANDROID_LOG_ERROR, "umeshu_host",
                    "AHardwareBuffer_recvHandleFromUnixSocket slot=%u failed: rc=%d ahb=%p",
                    r.slot_index, rc, static_cast<void *>(ahb));
            }
            break;
        }
        if (r.ahb_format != WINDOW_FORMAT_RGBA_8888 ||
            r.stride_pixels > SIZE_MAX / sizeof(uint32_t) / r.height) {
            close(fd);
            break;
        }
        const size_t size = size_t(r.stride_pixels) * r.height * sizeof(uint32_t);
        void *mapping = MAP_FAILED;
        if (S_ISREG(st.st_mode) ? uint64_t(st.st_size) >= size : ASharedMemory_getSize(fd) >= size) {
            mapping = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
        }
        slot.reset();
        if (mapping == MAP_FAILED) {
            close(fd);
            break;
        }
        slot.fd = fd;
        slot.mapping = mapping;
        slot.mapped_size = size;
        slot.generation = r.generation;
        slot.width = r.width;
        slot.height = r.height;
        slot.stride_pixels = r.stride_pixels;
        slot.ahb_format = r.ahb_format;
        break;
    }
    case UMESHU_MSG_WINDOW_GEOMETRY: {
        flush(); // Finish the previous window before changing its role or releasing its slots.
        std::lock_guard lock(s.mutex);
        std::lock_guard render(s.render_mutex);
        window_geometry(s, peer, read_payload<umeshu_window_geometry_payload>(*peer));
        break;
    }
    case UMESHU_MSG_PRODUCER_SWITCH: {
        auto change = read_payload<umeshu_producer_switch_payload>(*peer);
        flush();
        std::lock_guard render(s.render_mutex);
        if (!s.surface_active || change.surface_generation != s.surface_gen) break;
        change.window_id = umeshu_host::window_id(change.window_id);
        if (auto *w = s.window(*peer, change.window_id); w && w->popup) break;
        // Only a real Vulkan Present can claim the main surface.
        if (change.target_producer == UMESHU_BACKEND_GDI_SURFACE && s.swapchain_pid == peer->pid &&
            same_primary(s.swapchain_window, change.window_id))
            set_swapchain_owner(s, nullptr, 0);
        break;
    }
    case UMESHU_MSG_FRAME_PRESENT: {
        auto f = read_payload<umeshu_frame_present_payload>(*peer);
        f.window_id = umeshu_host::window_id(f.window_id);
        const bool vulkan = f.backend == UMESHU_BACKEND_VULKAN_SWAPCHAIN;
        if (pending.active && (pending.frame.window_id != f.window_id || vulkan)) flush();
        int fence_fd = reader.fd_count ? reader.fds[0] : -1;
        reader.fd_count = 0;
        auto slots = peer->slots.find(f.window_id);
        if (slots == peer->slots.end() || f.slot_index >= UMESHU_MAX_SWAPCHAIN_SLOTS ||
            (!vulkan && f.backend != UMESHU_BACKEND_GDI_SURFACE)) {
            if (fence_fd >= 0) close(fence_fd);
            break;
        }
        const auto &slot = slots->second[f.slot_index];
        bool ready = false;
        {
            std::lock_guard lock(s.mutex);
            std::lock_guard render(s.render_mutex);
            if (s.surface_active && s.surface_gen == f.generation && slot.generation == f.generation &&
                f.width == slot.width && f.height == slot.height &&
                (vulkan ? slot.ahb != nullptr : slot.mapping != nullptr)) {
                ready = prepare_window_frame(s, peer, f);
            }
        }
        if (ready && vulkan) {
            present_ahb_frame(s, *peer, slot, f, fence_fd);
        } else {
            if (fence_fd >= 0) close(fence_fd);
            if (ready) pending.merge(f);
        }
        break;
    }
    case UMESHU_MSG_PERF_REPORT: {
        const auto report = read_payload<umeshu_perf_report_payload>(*peer);
        std::lock_guard lock(s.timing_mutex);
        if (s.stat_gen.load() && report.frame_work_ns && report.frame_work_ns <= INT64_MAX)
            s.timing.game_work = std::max(s.timing.game_work, int64_t(report.frame_work_ns));
        break;
    }
    case UMESHU_MSG_SURFACE_ACK: {
        auto ack = read_payload<umeshu_surface_ack_payload>(*peer);
        std::lock_guard render(s.render_mutex);
        if (ack.surface_generation != s.surface_gen) break;
        s.last_ack_state = ack.state;
        s.last_ack_status = ack.status_code;
        s.stat_ack_state.store(s.last_ack_state, std::memory_order_relaxed);
        s.stat_ack_status.store(s.last_ack_status, std::memory_order_relaxed);
        if (ack.renderer_pid) {
            s.active_pid = ack.renderer_pid;
            s.stat_pid.store(s.active_pid, std::memory_order_relaxed);
        }
        break;
    }
    }
    return 0;
}

void host_loop_main(Session &s) {
    s.render_tid.store(gettid());
    struct ResetTid {
        Session &session;
        ~ResetTid() { session.render_tid.store(0); }
    } reset_tid{s};
    // This thread owns the readers and slots. Pending handshakes have their own deadline
    // and stay out of s.peers until the ACK and initial state have been sent in order.
    std::vector<std::shared_ptr<Peer>> connections;
    for (;;) {
        int timeout;
        std::shared_ptr<Peer> resume;
        umeshu_frame_present_payload delayed{};
        {
            std::lock_guard lock(s.mutex);
            if (s.closed) return;
            std::lock_guard render(s.render_mutex);
            timeout = s.deferred.timeout(s.last_vk_present_ms, umeshu_sock_now_ms());
            if (!timeout) {
                const int source = std::exchange(s.deferred.fd, -1);
                delayed = s.deferred.frame;
                for (auto &peer : s.peers) {
                    if (peer->fd != source || !s.surface_active || s.surface_gen != delayed.generation) continue;
                    if (prepare_window_frame(s, peer, delayed)) resume = peer;
                    break;
                }
            }
        }
        if (resume) present_shared_frame(s, *resume, delayed);
        if (!timeout) continue;
        std::vector<pollfd> fds{{s.wake_pipe[0], POLLIN, 0}, {s.listener, POLLIN, 0}};
        for (auto &peer : connections) {
            fds.push_back({peer->fd, POLLIN, 0});
            if (!peer->pid) {
                int left = int(std::max<int64_t>(0, peer->handshake_deadline - umeshu_sock_now_ms()));
                timeout = timeout < 0 ? left : std::min(timeout, left);
            }
        }
        int rc = poll(fds.data(), fds.size(), timeout);
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0 || fds[0].revents) return;
        if (fds[1].revents & POLLIN) {
            int fd = accept4(s.listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (fd >= 0) connections.push_back(std::make_shared<Peer>(fd));
        }
        for (size_t i = fds.size(); i-- > 2;) {
            auto peer = connections[i - 2];
            int status = 0;
            if (fds[i].revents & POLLIN) {
                // Drain queued packets and coalesce consecutive FRAME_PRESENTs into a single
                // swap so scene transitions never backlog behind SurfaceFlinger VSync.
                PendingPresent pending;
                for (int n = 0; n < 64; ++n) {
                    status = umeshu_sock_receive(peer->fd, &peer->reader, umeshu_sock_deadline(0));
                    if (status <= 0) break;
                    status = handle_packet(s, peer, pending);
                    if (status < 0) break;
                }
                if (pending.active && status >= 0) {
                    auto f = pending.finalized();
                    present_shared_frame(s, *peer, f);
                }
            }
            bool disconnected = !(fds[i].revents & POLLIN) && (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL));
            if (status < 0 || disconnected || (!peer->pid && umeshu_sock_now_ms() >= peer->handshake_deadline)) {
                std::lock_guard lock(s.mutex);
                if (s.primary_peer == peer) s.primary_peer.reset();
                for (auto &held : s.held_keys) {
                    if (held.peer.lock() != peer) continue;
                    // Kotlin still owns the press. Consume its release instead of retargeting it.
                    held.peer.reset();
                    held.window_id = 0;
                }
                s.peers.erase(std::remove(s.peers.begin(), s.peers.end(), peer), s.peers.end());
                s.stat_peers.store(int64_t(s.peers.size()), std::memory_order_relaxed);
                {
                    std::lock_guard render(s.render_mutex);
                    if (s.deferred.fd == peer->fd) s.deferred.fd = -1;
                    if (s.gdi_source == peer->fd) release_gdi_ahbs(s);
                    for (auto &w : s.windows) {
                        if (w.owner != peer) continue;
                        for (auto &other : s.peers)
                            if (other->pid == peer->pid) other->slots.erase(w.geometry.window_id);
                    }
                    remove_windows(s, *peer);
                    if (s.swapchain_peer_fd == peer->fd && s.vk_swapchain_active) {
                        release_vk_surface(s);
                        restore_primary_content_size(s);
                    }
                    if (!s.primary_peer) s.primary_peer = find_input_peer(s, s.active_pid);
                    if (s.active_pid == peer->pid) {
                        s.active_pid = s.primary_peer ? s.primary_peer->pid : 0;
                        s.stat_pid.store(s.active_pid, std::memory_order_relaxed);
                    }
                }
                connections.erase(connections.begin() + (i - 2));
            }
        }
    }
}

const AIBinder_Class *receiver_proxy() {
    static const auto *clazz = AIBinder_Class_define(RECEIVER_DESCRIPTOR,
        [](void *p) -> void * { return p; }, [](void *) {},
        [](AIBinder *, transaction_code_t, const AParcel *, AParcel *) -> binder_status_t {
            return STATUS_UNKNOWN_TRANSACTION;
        });
    return clazz;
}

#ifdef UMESHU_HAS_RUST_HOST
// Rust paths and JSON are standard UTF-8. JNI's modified UTF-8 splits supplementary characters,
// so encode/decode through Java's String.getBytes("UTF-8") / new String(bytes, "UTF-8").
bool jstring_to_utf8(JNIEnv *env, jstring str, std::string &out) {
    if (!str) return false;
    jclass string_class = env->FindClass("java/lang/String");
    if (!string_class) return false;
    jmethodID encode = env->GetMethodID(string_class, "getBytes", "(Ljava/lang/String;)[B");
    jstring utf8 = encode ? env->NewStringUTF("UTF-8") : nullptr;
    jbyteArray bytes = utf8 ? static_cast<jbyteArray>(env->CallObjectMethod(str, encode, utf8)) : nullptr;
    bool ok = !env->ExceptionCheck() && bytes != nullptr;
    if (ok) {
        jsize len = env->GetArrayLength(bytes);
        out.assign(size_t(len), '\0');
        if (len > 0) {
            env->GetByteArrayRegion(bytes, 0, len, reinterpret_cast<jbyte *>(out.data()));
            ok = !env->ExceptionCheck();
        }
        if (ok && out.find('\0') != std::string::npos) ok = false;
    }
    if (bytes) env->DeleteLocalRef(bytes);
    if (utf8) env->DeleteLocalRef(utf8);
    env->DeleteLocalRef(string_class);
    return ok;
}
#endif

jstring utf8_to_jstring(JNIEnv *env, const char *text) {
    if (!text) return nullptr;
    size_t size = strlen(text);
    if (size > INT_MAX) return nullptr;
    jclass string_class = env->FindClass("java/lang/String");
    if (!string_class) return nullptr;
    jmethodID decode = env->GetMethodID(string_class, "<init>", "([BLjava/lang/String;)V");
    jstring utf8 = decode ? env->NewStringUTF("UTF-8") : nullptr;
    jbyteArray bytes = utf8 ? env->NewByteArray(jsize(size)) : nullptr;
    jstring result = nullptr;
    if (bytes) {
        if (size > 0) {
            env->SetByteArrayRegion(bytes, 0, jsize(size), reinterpret_cast<const jbyte *>(text));
        }
        if (!env->ExceptionCheck()) {
            result = static_cast<jstring>(env->NewObject(string_class, decode, bytes, utf8));
            if (env->ExceptionCheck()) result = nullptr;
        }
    }
    if (bytes) env->DeleteLocalRef(bytes);
    if (utf8) env->DeleteLocalRef(utf8);
    env->DeleteLocalRef(string_class);
    return result;
}
}

#define HOST(method) Java_io_umeshu_runtime_UmeshuHostBridge_##method
extern "C" JNIEXPORT jlong JNICALL HOST(nativeCreateHostSession)(JNIEnv *env, jobject, jstring path, jint w, jint h) {
    if (!path || w <= 0 || h <= 0) return 0;
    const char *name = env->GetStringUTFChars(path, nullptr);
    if (!name) return 0;
    sockaddr_un addr{};
    int rc = umeshu_sock_address(name, &addr);
    env->ReleaseStringUTFChars(path, name);
    if (rc < 0) return 0;
    auto s = std::make_shared<Session>();
#ifdef UMESHU_HAS_RUST_HOST
    s->geometry = umeshu_host_session_new(w, h);
    if (!s->geometry) return 0;
#endif
    s->width = w;
    s->height = h;
    s->stat_width.store(w, std::memory_order_relaxed);
    s->stat_height.store(h, std::memory_order_relaxed);
    s->path = addr.sun_path;
    s->listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (s->listener < 0) return 0;
    std::lock_guard lock(sessions_lock);
    for (const auto &entry : sessions) if (entry.second->path == s->path) return 0;
    struct stat existing{};
    if (lstat(addr.sun_path, &existing) == 0) {
        if (!S_ISSOCK(existing.st_mode) || unlink(addr.sun_path) < 0) return 0;
    } else if (errno != ENOENT) return 0;
    if (bind(s->listener, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0) return 0;
    if (listen(s->listener, 4) < 0) { unlink(addr.sun_path); return 0; }
    jlong key = reinterpret_cast<jlong>(s.get());
    sessions.emplace(key, s);
    return key;
}

extern "C" JNIEXPORT void JNICALL HOST(nativeDestroyHostSession)(JNIEnv *, jobject, jlong handle) {
    std::shared_ptr<Session> s;
    {
        std::lock_guard lock(sessions_lock);
        auto it = sessions.find(handle);
        if (it == sessions.end()) return;
        s = it->second;
        sessions.erase(it);
        unlink(s->path.c_str());
    }
    {
        std::lock_guard lock(s->mutex);
        s->closed = true;
        s->stat_gen.store(0);
        s->held_keys = {};
        if (s->wake_pipe[1] >= 0) {
            while (write(s->wake_pipe[1], "x", 1) < 0 && errno == EINTR) {}
        }
        shutdown(s->listener, SHUT_RDWR);
        if (s->peer) shutdown(s->peer->fd, SHUT_RDWR);
        if (s->legacy_handshake) shutdown(s->legacy_handshake->fd, SHUT_RDWR);
        for (auto &peer : s->peers) shutdown(peer->fd, SHUT_RDWR);
    }
    if (s->loop_thread.joinable()) s->loop_thread.join();
    for (int fd : s->wake_pipe) if (fd >= 0) close(fd);
    std::lock_guard render(s->render_mutex);
    detach_popups(*s);
    release_vk_surface(*s);
    release_root_surfaces(*s);
    s->vk_presenter.reset();
    if (s->host_window) ANativeWindow_release(s->host_window);
    s->host_window = nullptr;
    s->buf_w = s->buf_h = 0;
    s->surface_active = false;
}

extern "C" JNIEXPORT jint JNICALL HOST(nativeStartHostLoop)(JNIEnv *, jobject, jlong handle,
        jint w, jint h, jint mhz) {
    auto s = lookup(handle);
    if (!s) return -EBADF;
    if (w <= 0 || h <= 0 || mhz < 0) return -EINVAL;
    std::lock_guard lock(s->mutex);
    if (s->closed) return -ENOTCONN;
    if (s->loop_started || s->peer || s->legacy_accepting) return -EBUSY;
    if (pipe2(s->wake_pipe, O_CLOEXEC | O_NONBLOCK) < 0) return -errno;
    s->display_w = w;
    s->display_h = h;
    s->max_refresh_mhz = mhz;
    try {
        s->loop_thread = std::thread(host_loop_main, std::ref(*s));
    } catch (const std::system_error &e) {
        for (int &fd : s->wake_pipe) { close(fd); fd = -1; }
        return -e.code().value();
    }
    s->loop_started = true;
    return 0;
}

extern "C" JNIEXPORT jint JNICALL HOST(nativeAcceptRenderer)(JNIEnv *, jobject, jlong handle,
        jint w, jint h, jint mhz, jint timeout) {
    auto s = lookup(handle);
    if (!s) return -EBADF;
    if (w <= 0 || h <= 0 || mhz < 0) return -EINVAL;
    {
        std::lock_guard lock(s->mutex);
        if (s->closed) return -ENOTCONN;
        if (s->loop_started || s->legacy_accepting) return -EBUSY;
        s->legacy_accepting = true;
    }
    struct AcceptGuard {
        Session &s;
        ~AcceptGuard() {
            std::lock_guard lock(s.mutex);
            s.legacy_accepting = false;
            s.legacy_handshake.reset();
        }
    } guard{*s};
    int64_t deadline = umeshu_sock_deadline(timeout);
    int rc = umeshu_sock_wait(s->listener, POLLIN, deadline);
    if (rc <= 0) return rc ? rc : -ETIMEDOUT;
    int fd = accept4(s->listener, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0) return -errno;
    auto peer = std::make_shared<Peer>(fd);
    {
        std::lock_guard lock(s->mutex);
        if (s->closed) return -ECANCELED;
        s->legacy_handshake = peer;
    }
    rc = umeshu_sock_receive(fd, &peer->reader, deadline);
    if (rc <= 0) return rc ? rc : -ETIMEDOUT;
    if (peer->reader.header.kind != UMESHU_MSG_HANDSHAKE || peer->reader.fd_count) return -EPROTO;
    umeshu_handshake_payload hello;
    memcpy(&hello, peer->reader.payload, sizeof(hello));
    bool is_renderer = hello.client_role == UMESHU_ROLE_WINEANDROID_DRV ||
                       hello.client_role == UMESHU_ROLE_EXTERNAL_RENDERER;
    if (!hello.pid || hello.pid > INT_MAX || (!is_renderer &&
            hello.client_role != UMESHU_ROLE_EXEC_PROBE)) return -EPROTO;
    umeshu_handshake_ack_payload ack{uint32_t(w), uint32_t(h), uint32_t(mhz), 0};
    std::lock_guard lock(s->mutex);
    if (s->closed) return -ECANCELED;
    rc = umeshu_sock_send(fd, UMESHU_MSG_HANDSHAKE_ACK, &ack, sizeof(ack));
    if (rc) return rc;
    if (is_renderer) {
        if (s->peer) shutdown(s->peer->fd, SHUT_RDWR);
        std::lock_guard render(s->render_mutex);
        umeshu_window_geometry_payload content{1, 0, 0, uint32_t(s->width), uint32_t(s->height),
                                               UMESHU_WINDOW_VISIBLE_PRIMARY, 0};
        rc = umeshu_sock_send(fd, UMESHU_MSG_WINDOW_GEOMETRY, &content, sizeof(content));
        if (rc) return rc;
        s->peer = peer;
        s->generation = 0;
    }
    return static_cast<jint>(hello.pid);
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeSetViewSize)(JNIEnv *env, jobject, jlong handle,
        jint w, jint h, jintArray out) {
    auto s = lookup(handle);
    if (!s || !out || env->GetArrayLength(out) < 4) return false;
    std::lock_guard render(s->render_mutex);
    if (!set_view_size(*s, w, h)) return false;
    if (s->buf_w > 0 || s->buf_h > 0) sync_buffer_geometry(*s);
    env->SetIntArrayRegion(out, 0, 4, s->vp_rect);
    return !env->ExceptionCheck();
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeSetScalingMode)(JNIEnv *env, jobject, jlong handle,
        jint mode, jintArray out) {
    auto s = lookup(handle);
    if (!s || mode < 0 || mode > 3 || (out && env->GetArrayLength(out) < 4)) return false;
    std::lock_guard render(s->render_mutex);
    if (s->vk_presenter) s->vk_presenter->invalidate();
#ifdef UMESHU_HAS_RUST_HOST
    int32_t rc = umeshu_host_session_set_scaling_mode(s->geometry, uint32_t(mode), s->vp_rect);
    if (rc < 0) return false;
    s->scaling_mode = mode;
    s->needs_full_clear = true;
    s->cleared_buffers = 4;
    if (rc == 1) {
        update_vk_surface_geometry(*s);
        if (s->buf_w > 0 || s->buf_h > 0) sync_buffer_geometry(*s);
    } else {
        memset(s->vp_rect, 0, sizeof(s->vp_rect));
        s->vk_geom_dirty = true;
    }
#else
    s->scaling_mode = mode;
    s->needs_full_clear = true;
    s->cleared_buffers = 4;
    if (s->view_w > 0 && s->view_h > 0 && s->width > 0 && s->height > 0) {
        if (!set_view_size(*s, s->view_w, s->view_h)) return false;
        if (s->buf_w > 0 || s->buf_h > 0) sync_buffer_geometry(*s);
    } else {
        memset(s->vp_rect, 0, sizeof(s->vp_rect));
        s->vk_geom_dirty = true;
    }
#endif
    if (out) {
        env->SetIntArrayRegion(out, 0, 4, s->vp_rect);
        return !env->ExceptionCheck();
    }
    return true;
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeSetUpscalerMode)(JNIEnv *, jobject, jlong handle, jint mode) {
    auto s = lookup(handle);
    if (!s || uint32_t(mode) > UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST) return false;
    std::lock_guard render(s->render_mutex);
    if (s->vk_upscaler_mode != uint32_t(mode)) {
        s->vk_upscaler_mode = uint32_t(mode);
        refresh_retained_frame(*s);
    }
    return true;
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeSetDamageOverlay)(JNIEnv *, jobject, jlong handle, jboolean enabled) {
    auto s = lookup(handle);
    if (!s) return false;
    std::lock_guard render(s->render_mutex);
    if (s->vk_damage_overlay != bool(enabled)) {
        s->vk_damage_overlay = enabled;
        refresh_retained_frame(*s);
    }
    return true;
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeSetFrameDedupEnabled)(JNIEnv *, jobject, jlong handle, jboolean enabled) {
    auto s = lookup(handle);
    if (!s) return false;
    std::lock_guard render(s->render_mutex);
    s->vk_dedup_enabled = enabled;
    if (s->vk_presenter) s->vk_presenter->set_dedup_enabled(enabled);
    return true;
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeSetVideoHint)(JNIEnv *, jobject, jlong handle, jboolean active) {
    auto s = lookup(handle);
    if (!s) return false;
    std::lock_guard render(s->render_mutex);
    s->video_hint = active;
    if (s->vk_presenter) s->vk_presenter->set_video_hint(active);
    return true;
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeGetRenderTiming)(JNIEnv *env, jobject, jlong handle,
        jint generation, jlongArray out) {
    auto s = lookup(handle);
    if (!s || !out || generation <= 0) return false;
    // Preserve the original two-element JNI contract for older callers.
    const auto count = env->GetArrayLength(out);
    if (count < 2) return false;
    jlong values[7]{};
    {
        std::lock_guard lock(s->timing_mutex);
        if (s->stat_gen.load() != generation) return false;
        auto &t = s->timing;
        values[0] = s->render_tid.load();
        values[1] = std::exchange(t.peak_cpu, 0);
        values[2] = t.sequence;
        values[3] = t.started;
        if (t.started && t.cpu_start && t.thread_clock != clockid_t(-1))
            values[4] = std::max<int64_t>(0, clock_ns(t.thread_clock) - t.cpu_start);
        values[5] = std::exchange(t.non_cpu, 0);
        values[6] = std::exchange(t.game_work, 0);
    }
    env->SetLongArrayRegion(out, 0, std::min<jsize>(count, 7), values);
    return !env->ExceptionCheck();
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeGetPresenterDiagnostic)(JNIEnv *env, jobject, jlong handle) {
    auto s = lookup(handle);
    if (!s) return nullptr;
    std::lock_guard render(s->render_mutex);
    if (!s->vk_presenter) return nullptr;
    const auto &d = s->vk_presenter->last_error();
    if (!d.phase) return nullptr;
    using umeshu_probe::quote;
    const auto json = "{\"phase\":" + quote(d.phase) + ",\"error_kind\":" + quote(d.error_kind) +
        ",\"vk_result\":" + std::to_string(d.vk_result) + ",\"errno\":" + std::to_string(d.sys_errno) +
        ",\"message\":" + quote(d.message) + ",\"recovered\":" + umeshu_probe::boolean(d.recovered) + "}";
    return utf8_to_jstring(env, json.c_str());
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeGetPresenterStats)(JNIEnv *env, jobject, jlong handle,
        jlongArray out) {
    auto s = lookup(handle);
    if (!s || !out || env->GetArrayLength(out) < 6) return false;
    jlong stats[] = {jlong(s->stat_dedup_frames.load(std::memory_order_relaxed)),
                     jlong(s->stat_inc_frames.load(std::memory_order_relaxed)),
                     jlong(s->stat_full_frames.load(std::memory_order_relaxed)),
                     s->stat_dirty_tiles.load(std::memory_order_relaxed),
                     s->stat_total_tiles.load(std::memory_order_relaxed),
                     s->stat_presenter_active.load(std::memory_order_relaxed)};
    env->SetLongArrayRegion(out, 0, 6, stats);
    return !env->ExceptionCheck();
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeMapTouch)(JNIEnv *env, jobject, jlong handle,
        jfloat x, jfloat y, jintArray out) {
    auto s = lookup(handle);
    if (!s || !out || env->GetArrayLength(out) < 3) return false;
    std::lock_guard render(s->render_mutex);
    jint p[3];
#ifdef UMESHU_HAS_RUST_HOST
    if (!umeshu_host_session_map_touch(s->geometry, x, y, p, p + 1, p + 2)) return false;
#else
    if (s->scale_x <= 0 || s->scale_y <= 0 || !std::isfinite(x) || !std::isfinite(y)) return false;
    p[0] = jint(std::clamp(std::floor((double(x) - s->left) / s->scale_x), 0., double(s->width - 1)));
    p[1] = jint(std::clamp(std::floor((double(y) - s->top) / s->scale_y), 0., double(s->height - 1)));
    p[2] = jint(4 * (int64_t(p[1]) * 4 / s->height) + int64_t(p[0]) * 4 / s->width);
#endif
    env->SetIntArrayRegion(out, 0, 3, p);
    return !env->ExceptionCheck();
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeSetContentSize)(JNIEnv *, jobject, jlong handle, jint w, jint h) {
    auto s = lookup(handle);
    if (!s || w <= 0 || h <= 0) return false;
    std::lock_guard render(s->render_mutex);
    return set_content_size(*s, w, h);
}

extern "C" JNIEXPORT jint JNICALL HOST(nativeAttachHostSurface)(JNIEnv *env, jobject, jlong handle,
        jobject surface, jint gen, jint w, jint h, jint producer, jint flags) {
    auto s = lookup(handle);
    if (!s) return -EBADF;
    if (!surface || gen <= 0 || w <= 0 || h <= 0) return -EINVAL;
    std::lock_guard lock(s->mutex);
    if (s->closed) return -ENOTCONN;
    std::lock_guard render(s->render_mutex);
    if (uint32_t(gen) <= s->surface_gen) return -ESTALE;
    auto *win = ANativeWindow_fromSurface(env, surface);
    if (!win) return -EINVAL;
    s->needs_full_clear = true;
    if (!set_view_size(*s, w, h)) {
        ANativeWindow_release(win);
        return -EINVAL;
    }
    detach_popups(*s);
    release_vk_surface(*s);
    release_root_surfaces(*s);
    if (s->host_window) ANativeWindow_release(s->host_window);
    s->host_window = win;
    s->buf_w = s->buf_h = 0;
    memset(s->buf_vp, 0, sizeof(s->buf_vp));
    s->deferred.fd = -1;
    s->surface_active = true;
    s->surface_gen = gen;
    s->surface_producer = producer;
    s->surface_flags = flags;
    s->last_ack_state = s->last_ack_status = 0;
    {
        std::lock_guard timing(s->timing_mutex);
        s->timing = {};
        s->stat_gen.store(gen);
    }
    s->stat_ack_state.store(0, std::memory_order_relaxed);
    s->stat_ack_status.store(0, std::memory_order_relaxed);
    return broadcast(*s, UMESHU_MSG_SURFACE_DELIVERED, surface_delivery(*s));
}

extern "C" JNIEXPORT jint JNICALL HOST(nativeDetachHostSurface)(JNIEnv *, jobject, jlong handle,
        jint gen, jint reason) {
    auto s = lookup(handle);
    if (!s) return -EBADF;
    std::lock_guard lock(s->mutex);
    if (s->closed) return -ENOTCONN;
    std::lock_guard render(s->render_mutex);
    if (!s->surface_active || s->surface_gen != uint32_t(gen)) return 0;
    s->deferred.fd = -1;
    s->stat_gen.store(0);
    broadcast(*s, UMESHU_MSG_SURFACE_RELEASE, umeshu_surface_release_payload{1, uint32_t(gen), uint32_t(reason)});
    detach_popups(*s);
    release_vk_surface(*s);
    release_root_surfaces(*s);
    ANativeWindow_release(s->host_window);
    s->host_window = nullptr;
    s->buf_w = s->buf_h = 0;
    s->needs_full_clear = true;
    s->vk_geom_dirty = true;
    s->surface_active = false;
    return 0;
}

// The game layer is a child of the SurfaceView. Window PixelCopy reads a
// different buffer. Sample the actual submitted layer and its geometry under
// the same lock, and keep GPU fences separate from SurfaceFlinger's ownership.
extern "C" JNIEXPORT void JNICALL HOST(nativeEnableContentCapture)(JNIEnv *, jobject, jlong handle) {
    auto s = lookup(handle);
    if (!s) return;
    std::lock_guard render(s->render_mutex);
    s->capture_enabled = true;
}

extern "C" JNIEXPORT jobject JNICALL HOST(nativeContentBuffer)(JNIEnv *env, jobject, jlong handle, jlongArray meta) {
    auto s = lookup(handle);
    if (!s || !meta || env->GetArrayLength(meta) < 10) return nullptr;
    std::lock_guard render(s->render_mutex);
    if (!s->capture_enabled || !s->surface_active || !s->content_frame) return nullptr;
    jlong values[10] = {jlong(s->content_frame), s->surface_gen, 0, 0, 0, 0, s->width, s->height, 0, 0};
    jobject result = nullptr;
    if (s->vk_visible && s->vk_current_ahb) {
        umeshu_host::SurfaceRect src{}, dst{};
        pollfd fence{s->capture_fence, POLLIN, 0};
        const bool ready = s->capture_fence == -1 ||
            (s->capture_fence >= 0 && poll(&fence, 1, 0) == 1 && (fence.revents & POLLIN));
        values[8] = 1;
        if (ready && umeshu_host::clip_surface_geometry(s->vk_src_w, s->vk_src_h, s->vp_rect,
                                                       s->view_w, s->view_h, src, dst)) {
            values[2] = src.left;
            values[3] = src.top;
            values[4] = src.right;
            values[5] = src.bottom;
            if (src.left || src.top || src.right != s->vk_src_w || src.bottom != s->vk_src_h) {
                values[6] = dst.right - dst.left;
                values[7] = dst.bottom - dst.top;
            }
            // Java receives its own reference. The caller copies the buffer,
            // then checks the frame/generation again before publishing pixels.
            result = AHardwareBuffer_toHardwareBuffer(env, s->vk_current_ahb);
        }
    }
    values[9] = s->presented_frames;
    if (!env->ExceptionCheck()) env->SetLongArrayRegion(meta, 0, 10, values);
    return result;
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeGetHostSnapshot)(JNIEnv *env, jobject, jlong handle, jlongArray out) {
    auto s = lookup(handle);
    if (!s || !out || env->GetArrayLength(out) < 8) return false;
    jlong stats[] = {jlong(s->stat_frames.load(std::memory_order_relaxed)),
                     s->stat_width.load(std::memory_order_relaxed),
                     s->stat_height.load(std::memory_order_relaxed),
                     s->stat_pid.load(std::memory_order_relaxed),
                     s->stat_peers.load(std::memory_order_relaxed),
                     s->stat_gen.load(std::memory_order_relaxed),
                     s->stat_ack_state.load(std::memory_order_relaxed),
                     s->stat_ack_status.load(std::memory_order_relaxed)};
    env->SetLongArrayRegion(out, 0, 8, stats);
    return !env->ExceptionCheck();
}

extern "C" JNIEXPORT jint JNICALL HOST(nativeSendSurfaceDelivered)(JNIEnv *, jobject, jlong h,
        jint gen, jint w, jint height, jint backend, jint mode, jint flags) {
    if (gen <= 0 || w <= 0 || height <= 0) return -EINVAL;
    umeshu_surface_delivered_payload p{1, uint32_t(gen), uint32_t(w), uint32_t(height),
                                       uint32_t(backend), uint32_t(mode), uint32_t(flags)};
    return transmit(h, UMESHU_MSG_SURFACE_DELIVERED, p, gen);
}
extern "C" JNIEXPORT jint JNICALL HOST(nativeSendSurfaceRelease)(JNIEnv *, jobject, jlong h, jint gen, jint reason) {
    return transmit(h, UMESHU_MSG_SURFACE_RELEASE, umeshu_surface_release_payload{1, uint32_t(gen), uint32_t(reason)});
}
extern "C" JNIEXPORT jint JNICALL HOST(nativeSendProducerSwitch)(JNIEnv *, jobject, jlong h, jint gen, jint backend, jint flags) {
    return transmit(h, UMESHU_MSG_PRODUCER_SWITCH, umeshu_producer_switch_payload{1, uint32_t(gen), uint32_t(backend), uint32_t(flags), 0});
}
extern "C" JNIEXPORT jint JNICALL HOST(nativeSendInputEvent)(JNIEnv *, jobject, jlong h, jint kind, jint x, jint y, jint code, jint value) {
    if (kind < UMESHU_INPUT_POINTER_MOVE || kind > UMESHU_INPUT_UNICODE_CHAR) return -EINVAL;
    if (kind == UMESHU_INPUT_UNICODE_CHAR) {
        const uint32_t cp = uint32_t(code);
        if (cp == 0 || cp > 0x10ffffu || (cp >= 0xd800u && cp <= 0xdfffu)) return -EINVAL;
    }
    return transmit(h, UMESHU_MSG_INPUT_EVENT, umeshu_input_event_payload{1, x, y, uint32_t(code), value, uint8_t(kind), {}});
}
extern "C" JNIEXPORT jint JNICALL HOST(nativeSendLifecycleCmd)(JNIEnv *, jobject, jlong h, jint command, jint epoch) {
    return transmit(h, UMESHU_MSG_LIFECYCLE_CMD, umeshu_lifecycle_cmd_payload{uint32_t(command), uint32_t(epoch)});
}
extern "C" JNIEXPORT jint JNICALL HOST(nativePollSurfaceAck)(JNIEnv *env, jobject, jlong handle, jint timeout, jlongArray out) {
    auto s = lookup(handle);
    if (!s) return -EBADF;
    if (!out || env->GetArrayLength(out) < 8) return -EINVAL;
    std::shared_ptr<Peer> peer;
    { std::lock_guard lock(s->mutex); peer = s->peer; }
    if (!peer) return -ENOTCONN;
    std::lock_guard read_lock(peer->receive_lock);
    int rc = umeshu_sock_receive(peer->fd, &peer->reader, umeshu_sock_deadline(timeout));
    if (rc <= 0) return rc;
    if (peer->reader.header.kind != UMESHU_MSG_SURFACE_ACK || peer->reader.fd_count) {
        umeshu_sock_reader_reset_fds(&peer->reader);
        return -EPROTO;
    }
    umeshu_surface_ack_payload ack;
    memcpy(&ack, peer->reader.payload, sizeof(ack));
    jlong values[] = {jlong(ack.window_id), jlong(ack.frame_number), ack.surface_generation, ack.state,
                      ack.producer, ack.renderer_pid, ack.active_tile, ack.status_code};
    env->SetLongArrayRegion(out, 0, 8, values);
    if (env->ExceptionCheck()) return -EINVAL;
    std::lock_guard lock(s->mutex);
    return s->peer == peer && s->generation == ack.surface_generation ? 1 : 2;
}

extern "C" JNIEXPORT jint JNICALL HOST(nativeDeliverWindowViaAParcel)(JNIEnv *env, jobject, jobject remote,
        jobject surface, jint gen, jint w, jint h, jint producer, jint flags) {
    using WriteWindow = binder_status_t (*)(ANativeWindow *, AParcel *);
    auto write_window = reinterpret_cast<WriteWindow>(window_parcel_symbol("ANativeWindow_writeToParcel"));
    if (!write_window) return -ENOTSUP;
    if (!remote || !surface) return -EINVAL;
    AIBinder *binder = AIBinder_fromJavaBinder(env, remote);
    if (!binder) return -EINVAL;
    ANativeWindow *window = ANativeWindow_fromSurface(env, surface);
    AParcel *in = nullptr, *out = nullptr;
    binder_status_t rc = STATUS_BAD_TYPE;
    int32_t status = -EIO;
    if (window && AIBinder_associateClass(binder, receiver_proxy())) {
        rc = AIBinder_prepareTransaction(binder, &in);
        for (int32_t value : {gen, w, h, producer, flags}) {
            if (rc == STATUS_OK) rc = AParcel_writeInt32(in, value);
        }
        if (rc == STATUS_OK) rc = write_window(window, in);
        if (rc == STATUS_OK) rc = AIBinder_transact(binder, TX_DELIVER_NATIVE_WINDOW, &in, &out, 0);
        if (rc == STATUS_OK) rc = AParcel_readInt32(out, &status);
    }
    if (out) AParcel_delete(out);
    if (in) AParcel_delete(in);
    if (window) ANativeWindow_release(window);
    AIBinder_decStrong(binder);
    return rc == STATUS_OK ? status : rc;
}
extern "C" JNIEXPORT jstring JNICALL HOST(nativeDetectGameDir)(JNIEnv *env, jobject, jstring dir) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string path;
    if (!jstring_to_utf8(env, dir, path)) return nullptr;
    char *json = nullptr;
    int32_t rc = umeshu_profile_detect_dir_json(path.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (rc != 0 || !json) return nullptr;
    return utf8_to_jstring(env, json);
#else
    (void)env;
    (void)dir;
    return nullptr;
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeLinkPrefixModules)(JNIEnv *env, jobject,
        jstring prefix, jstring wine_dll_dir, jstring wineserver) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string prefix_path, dll_dir, server;
    if (!jstring_to_utf8(env, prefix, prefix_path) || !jstring_to_utf8(env, wine_dll_dir, dll_dir) ||
        !jstring_to_utf8(env, wineserver, server)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, R"({"status":-1,"error":"Invalid UTF-8 or null path"})");
    }
    char *json = nullptr;
    int32_t rc = umeshu_host_link_prefix_modules(prefix_path.c_str(), dll_dir.c_str(), server.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    std::string result = R"({"status":)" + std::to_string(rc) + R"(,"result":)" + (json ? json : "null") + "}";
    return utf8_to_jstring(env, result.c_str());
#else
    (void)prefix;
    (void)wine_dll_dir;
    (void)wineserver;
    return utf8_to_jstring(env, R"({"status":-2,"error":"Rust host library unavailable"})");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeMigrateLegacyProfile)(JNIEnv *env, jobject, jstring legacy_json) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string input;
    if (!jstring_to_utf8(env, legacy_json, input)) return nullptr;
    char *json = nullptr;
    int32_t rc = umeshu_profile_migrate_legacy_json(input.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (rc != 0 || !json) return nullptr;
    return utf8_to_jstring(env, json);
#else
    (void)env;
    (void)legacy_json;
    return nullptr;
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeDiagnosticsOpen)(JNIEnv *env, jobject, jstring directory) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string path;
    if (!jstring_to_utf8(env, directory, path)) return nullptr;
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> json(
        umeshu_host_diagnostics_open(path.c_str()), umeshu_host_free_string);
    return json ? utf8_to_jstring(env, json.get()) : nullptr;
#else
    (void)env; (void)directory;
    return nullptr;
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeDiagnosticsRead)(JNIEnv *env, jobject, jlong handle,
        jstring context, jboolean finish) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string input;
    const bool ok = jstring_to_utf8(env, context, input);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> json(
        umeshu_host_diagnostics_read(handle, ok ? input.c_str() : nullptr, finish), umeshu_host_free_string);
    return json ? utf8_to_jstring(env, json.get()) : nullptr;
#else
    (void)env; (void)handle; (void)context; (void)finish;
    return nullptr;
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePlanLaunchWithOverrides)(JNIEnv *env, jobject,
        jstring facts_json, jstring settings_json, jstring overrides_json, jstring caps_json) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string facts, settings, overrides, caps;
    if (!jstring_to_utf8(env, facts_json, facts) ||
        !jstring_to_utf8(env, settings_json, settings) ||
        (overrides_json && !jstring_to_utf8(env, overrides_json, overrides)) ||
        !jstring_to_utf8(env, caps_json, caps)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, R"({"error":"Invalid UTF-8 or null JSON argument"})");
    }
    char *json = nullptr;
    umeshu_launch_plan_with_overrides_json(facts.c_str(), settings.c_str(),
                                           overrides_json ? overrides.c_str() : nullptr, caps.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (json) return utf8_to_jstring(env, json);
    return utf8_to_jstring(env, R"({"error":"Launch planner returned no output"})");
#else
    (void)facts_json;
    (void)settings_json;
    (void)overrides_json;
    (void)caps_json;
    return utf8_to_jstring(env, R"({"error":"Rust host library unavailable"})");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePlanLaunch)(JNIEnv *env, jobject bridge,
        jstring facts_json, jstring settings_json, jstring caps_json) {
    return HOST(nativePlanLaunchWithOverrides)(env, bridge, facts_json, settings_json, nullptr, caps_json);
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeValidateLaunchPlan)(JNIEnv *env, jobject, jstring plan_json) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string plan;
    if (!jstring_to_utf8(env, plan_json, plan)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "plan_json must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_launch_validate_plan_json(plan.c_str(), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Invalid launch plan");
#else
    (void)plan_json;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeApplyLaunchOverrides)(JNIEnv *env, jobject,
        jstring plan_json, jstring overrides_json) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string plan, overrides;
    if (!jstring_to_utf8(env, plan_json, plan) ||
        !jstring_to_utf8(env, overrides_json, overrides)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, R"({"error":"Invalid UTF-8 or null JSON argument"})");
    }
    char *json = nullptr;
    umeshu_launch_apply_overrides_json(plan.c_str(), overrides.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (json) return utf8_to_jstring(env, json);
    return utf8_to_jstring(env, R"({"error":"Launch override planner returned no output"})");
#else
    (void)plan_json;
    (void)overrides_json;
    return utf8_to_jstring(env, R"({"error":"Rust host library unavailable"})");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePatchRegistry)(JNIEnv *env, jobject,
        jstring prefix, jstring entries_json) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string pfx, entries;
    if (!jstring_to_utf8(env, prefix, pfx) || !jstring_to_utf8(env, entries_json, entries)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "prefix and entries_json must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_patch_registry_json(pfx.c_str(), entries.c_str(), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Failed to patch registry");
#else
    (void)prefix;
    (void)entries_json;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePruneDesktopServices)(JNIEnv *env, jobject, jstring prefix) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string pfx;
    if (!jstring_to_utf8(env, prefix, pfx)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "prefix must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_prune_desktop_services(pfx.c_str(), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Failed to prune desktop services");
#else
    (void)prefix;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixResolveDir)(JNIEnv *env, jobject,
        jstring prefix_root, jstring prefix_id) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string root, id;
    if (!jstring_to_utf8(env, prefix_root, root) || !jstring_to_utf8(env, prefix_id, id)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, R"({"error":"Invalid UTF-8 or null argument"})");
    }
    char *json = nullptr;
    umeshu_host_prefix_resolve_dir_json(root.c_str(), id.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (json) return utf8_to_jstring(env, json);
    return utf8_to_jstring(env, R"({"error":"Prefix dir resolution returned no output"})");
#else
    (void)prefix_root;
    (void)prefix_id;
    return utf8_to_jstring(env, R"({"error":"Rust host library unavailable"})");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixList)(JNIEnv *env, jobject, jstring prefix_root) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string root;
    if (!jstring_to_utf8(env, prefix_root, root)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, R"({"error":"Invalid UTF-8 or null argument"})");
    }
    char *json = nullptr;
    umeshu_host_prefix_list_json(root.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (json) return utf8_to_jstring(env, json);
    return utf8_to_jstring(env, R"({"error":"Prefix list returned no output"})");
#else
    (void)prefix_root;
    return utf8_to_jstring(env, R"({"error":"Rust host library unavailable"})");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixGet)(JNIEnv *env, jobject,
        jstring prefix_root, jstring prefix_id) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string root, id;
    if (!jstring_to_utf8(env, prefix_root, root) || !jstring_to_utf8(env, prefix_id, id)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, R"({"error":"Invalid UTF-8 or null argument"})");
    }
    char *json = nullptr;
    umeshu_host_prefix_get_json(root.c_str(), id.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (json) return utf8_to_jstring(env, json);
    return utf8_to_jstring(env, R"({"error":"Prefix lookup returned no output"})");
#else
    (void)prefix_root;
    (void)prefix_id;
    return utf8_to_jstring(env, R"({"error":"Rust host library unavailable"})");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixDelete)(JNIEnv *env, jobject,
        jstring prefix_root, jstring prefix_id) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string root, id;
    if (!jstring_to_utf8(env, prefix_root, root) || !jstring_to_utf8(env, prefix_id, id)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "prefix_root and prefix_id must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_prefix_delete(root.c_str(), id.c_str(), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Failed to delete prefix");
#else
    (void)prefix_root;
    (void)prefix_id;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixReset)(JNIEnv *env, jobject,
        jstring prefix_root, jstring prefix_id) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string root, id;
    if (!jstring_to_utf8(env, prefix_root, root) || !jstring_to_utf8(env, prefix_id, id)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "prefix_root and prefix_id must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_prefix_reset(root.c_str(), id.c_str(), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Failed to reset prefix");
#else
    (void)prefix_root;
    (void)prefix_id;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixDiscoverSaves)(JNIEnv *env, jobject,
        jstring prefix_root, jstring prefix_id) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string root, id;
    if (!jstring_to_utf8(env, prefix_root, root) || !jstring_to_utf8(env, prefix_id, id)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, R"({"error":"Invalid UTF-8 or null argument"})");
    }
    char *json = nullptr;
    umeshu_host_prefix_discover_saves_json(root.c_str(), id.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (json) return utf8_to_jstring(env, json);
    return utf8_to_jstring(env, R"({"error":"Save discovery returned no output"})");
#else
    (void)prefix_root;
    (void)prefix_id;
    return utf8_to_jstring(env, R"({"error":"Rust host library unavailable"})");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixDiscoverSavesWithGame)(JNIEnv *env, jobject,
        jstring prefix_root, jstring prefix_id, jstring game_dir) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string root, id, game;
    if (!jstring_to_utf8(env, prefix_root, root) ||
        !jstring_to_utf8(env, prefix_id, id) ||
        !jstring_to_utf8(env, game_dir, game)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, R"({"error":"Invalid UTF-8 or null argument"})");
    }
    char *json = nullptr;
    umeshu_host_prefix_discover_saves_with_game_json(root.c_str(), id.c_str(), game.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (json) return utf8_to_jstring(env, json);
    return utf8_to_jstring(env, R"({"error":"Save discovery returned no output"})");
#else
    (void)prefix_root;
    (void)prefix_id;
    (void)game_dir;
    return utf8_to_jstring(env, R"({"error":"Rust host library unavailable"})");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeMountDiscImage)(JNIEnv *env, jobject,
        jstring prefix, jstring source) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string pfx, src;
    if (!jstring_to_utf8(env, prefix, pfx) || !jstring_to_utf8(env, source, src)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, R"({"error":"Invalid UTF-8 or null argument"})");
    }
    char *json = nullptr;
    umeshu_host_mount_disc_image_json(pfx.c_str(), src.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (json) return utf8_to_jstring(env, json);
    return utf8_to_jstring(env, R"({"error":"Disc image mount returned no output"})");
#else
    (void)prefix;
    (void)source;
    return utf8_to_jstring(env, R"({"error":"Rust host library unavailable"})");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeUnmountPrefixDiscs)(JNIEnv *env, jobject, jstring prefix) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string pfx;
    if (!jstring_to_utf8(env, prefix, pfx)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "prefix must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_unmount_prefix_discs(pfx.c_str(), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Failed to unmount disc images");
#else
    (void)prefix;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativePrefixValidTemplate)(JNIEnv *env, jobject,
        jstring directory, jboolean bundled) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string path;
    if (!jstring_to_utf8(env, directory, path)) return JNI_FALSE;
    return umeshu_host_prefix_valid_template(path.c_str(), bundled ? "android" : nullptr) == 1
        ? JNI_TRUE : JNI_FALSE;
#else
    (void)env;
    (void)directory;
    (void)bundled;
    return JNI_FALSE;
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixInstallRuntime)(JNIEnv *env, jobject,
        jstring template_dir, jstring prefix, jstring wine_dir, jstring wineserver) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string tpl, pfx, wine, server;
    if ((template_dir && !jstring_to_utf8(env, template_dir, tpl)) ||
        !jstring_to_utf8(env, prefix, pfx) || !jstring_to_utf8(env, wine_dir, wine) ||
        !jstring_to_utf8(env, wineserver, server)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "Invalid prefix installation paths");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_prefix_install_runtime(template_dir ? tpl.c_str() : nullptr, pfx.c_str(),
                                                   wine.c_str(), server.c_str(), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Failed to install prefix runtime");
#else
    (void)template_dir;
    (void)prefix;
    (void)wine_dir;
    (void)wineserver;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixDisableAutoUpdate)(JNIEnv *env, jobject, jstring prefix) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string pfx;
    if (!jstring_to_utf8(env, prefix, pfx)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "prefix must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_prefix_disable_auto_update(pfx.c_str(), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Failed to disable Wine auto-update");
#else
    (void)prefix;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixStripTemplateBinaries)(JNIEnv *env, jobject, jstring dir) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string d;
    if (!jstring_to_utf8(env, dir, d)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "dir must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_prefix_strip_template_binaries(d.c_str(), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Failed to strip template binaries");
#else
    (void)dir;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixPreparePlannedFiles)(JNIEnv *env, jobject,
        jstring prefix, jstring plan_json) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string pfx, plan;
    if (!jstring_to_utf8(env, prefix, pfx) || !jstring_to_utf8(env, plan_json, plan)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "prefix and plan_json must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_prefix_prepare_planned_files_json(pfx.c_str(), plan.c_str(), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Failed to prepare planned files");
#else
    (void)prefix;
    (void)plan_json;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixStageFile)(JNIEnv *env, jobject,
        jstring prefix, jstring source_path, jstring target_in_prefix, jint mode, jboolean force_copy) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string pfx, src, tgt;
    if (!jstring_to_utf8(env, prefix, pfx) ||
        !jstring_to_utf8(env, source_path, src) ||
        !jstring_to_utf8(env, target_in_prefix, tgt)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "prefix, source_path, and target_in_prefix must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_prefix_stage_file(
        pfx.c_str(), src.c_str(), tgt.c_str(), static_cast<int32_t>(mode), force_copy ? 1 : 0, &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    return utf8_to_jstring(env, err ? err : "Failed to stage file");
#else
    (void)prefix;
    (void)source_path;
    (void)target_in_prefix;
    (void)mode;
    (void)force_copy;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativePrefixUpdateLiveFps)(JNIEnv *env, jobject,
        jstring prefix, jstring plan_json, jint fps) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string pfx, plan;
    if (!jstring_to_utf8(env, prefix, pfx) || !jstring_to_utf8(env, plan_json, plan)) {
        if (env->ExceptionCheck()) return nullptr;
        return utf8_to_jstring(env, "prefix and plan_json must be non-null valid UTF-8 without NUL bytes");
    }
    char *err = nullptr;
    int32_t rc = umeshu_host_prefix_update_live_fps_json(
        pfx.c_str(), plan.c_str(), static_cast<int32_t>(fps), &err);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(err, umeshu_host_free_string);
    if (rc == 0) return nullptr;
    if (rc == -4) {
        std::string msg = "UNSUPPORTED:" + std::string(err ? err : "Live frame rate cap is not supported");
        return utf8_to_jstring(env, msg.c_str());
    }
    return utf8_to_jstring(env, err ? err : "Failed to update live frame rate cap");
#else
    (void)prefix;
    (void)plan_json;
    (void)fps;
    return utf8_to_jstring(env, "Rust host library unavailable");
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeFontFamiliesJson)(JNIEnv *env, jobject, jstring font_path) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string path;
    if (!jstring_to_utf8(env, font_path, path)) {
        if (env->ExceptionCheck()) return nullptr;
        return nullptr;
    }
    char *json = nullptr;
    int32_t rc = umeshu_host_font_families_json(path.c_str(), &json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (rc != 0 || !json) return nullptr;
    return utf8_to_jstring(env, json);
#else
    (void)env;
    (void)font_path;
    return nullptr;
#endif
}

extern "C" JNIEXPORT jstring JNICALL HOST(nativeSettingsSchema)(JNIEnv *env, jobject) {
#ifdef UMESHU_HAS_RUST_HOST
    char *json = nullptr;
    int32_t rc = umeshu_launch_settings_schema_json(&json);
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    if (rc != 0 || !json) return nullptr;
    return utf8_to_jstring(env, json);
#else
    (void)env;
    return nullptr;
#endif
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeIsArm64ecDll)(JNIEnv *env, jobject, jstring file) {
#ifdef UMESHU_HAS_RUST_HOST
    std::string path;
    return jstring_to_utf8(env, file, path) && umeshu_profile_is_arm64ec_dll(path.c_str()) == 1;
#else
    (void)env;
    (void)file;
    return JNI_FALSE;
#endif
}

extern "C" JNIEXPORT jint JNICALL HOST(nativeParsePeArch)(JNIEnv *env, jobject, jbyteArray header) {
    if (!header) return 0;
    size_t size = env->GetArrayLength(header);
    if (size < 0x40) return 0;
    auto *bytes = env->GetByteArrayElements(header, nullptr);
    if (!bytes) return 0;
    auto *p = reinterpret_cast<const uint8_t *>(bytes);
#ifdef UMESHU_HAS_RUST_HOST
    jint arch = umeshu_profile_parse_pe_arch(p, size);
#else
    jint arch = 0;
    uint32_t offset;
    memcpy(&offset, p + 0x3c, sizeof(offset)); // Android targets are little-endian.
    if (!memcmp(p, "MZ", 2) && offset <= size - 6 && !memcmp(p + offset, "PE\0\0", 4)) {
        uint16_t machine;
        memcpy(&machine, p + offset + 4, sizeof(machine));
        if (machine == 0x014c) arch = 32;
        if (machine == 0x8664) arch = 64;
    }
#endif
    env->ReleaseByteArrayElements(header, bytes, JNI_ABORT);
    return arch;
}

extern "C" JNIEXPORT jlong JNICALL HOST(nativeGetPageSize)(JNIEnv *, jobject) { return sysconf(_SC_PAGESIZE); }
