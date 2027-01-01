#include "umeshu_macos_popup.hpp"
#include "frame_policy.hpp"
#include <unordered_map>
#include "umeshu_socket.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <vector>
#include <utility>

namespace {
constexpr uint32_t iosf = 0x494F5346u;
constexpr uint32_t rgba8888 = 1;
#ifndef UMESHU_FEATURE_FRAME_RELEASE
#define UMESHU_FEATURE_FRAME_RELEASE (1u << 2)
#endif
#ifndef UMESHU_ROLE_FLAG_FRAME_RELEASE
#define UMESHU_ROLE_FLAG_FRAME_RELEASE 0x80000000u
#endif
static_assert(UMESHU_FEATURE_FRAME_RELEASE == (1u << 2));
static_assert(UMESHU_ROLE_FLAG_FRAME_RELEASE == 0x80000000u);
using umeshu_host::DeferredGdi;
using umeshu_host::same_primary;

struct Slot {
    umeshu_buffer_register_payload info{};
    void *mapping = MAP_FAILED;
    size_t length = 0;

    ~Slot() {
        if (mapping != MAP_FAILED) munmap(mapping, length);
    }

    bool load(const umeshu_buffer_register_payload &r, const umeshu_sock_reader &reader) {
        if (!r.width || !r.height || r.width > 16384 || r.height > 16384) return false;
        void *next = MAP_FAILED;
        size_t bytes = 0;
        if (r.ahb_format == iosf) {
            if (reader.fd_count || !r.stride_pixels) return false;
        } else {
            if (r.ahb_format != rgba8888 || reader.fd_count != 1 || r.stride_pixels < r.width ||
                r.stride_pixels > INT_MAX / 4)
                return false;
            struct stat st{};
            int fd = reader.fds[0];
            bytes = size_t(r.stride_pixels) * r.height * 4;
            if (fstat(fd, &st) || st.st_size < 0 || uint64_t(st.st_size) < bytes) return false;
            next = mmap(nullptr, bytes, PROT_READ, MAP_SHARED, fd, 0);
            if (next == MAP_FAILED) return false;
        }
        if (mapping != MAP_FAILED) munmap(mapping, length);
        info = r;
        mapping = next;
        length = bytes;
        return true;
    }
};

struct Peer {
    int fd;
    uint32_t pid = 0, role = 0;
    bool frame_release = false;
    uint64_t primary_window_id = 0;
    bool primary_disabled = false;
    int64_t deadline = umeshu_sock_deadline(5000);
    umeshu_sock_reader reader{};
    std::unordered_map<uint64_t, std::array<Slot, UMESHU_MAX_SWAPCHAIN_SLOTS>> slots;
    explicit Peer(int fd) : fd(fd) {}
    ~Peer() {
        umeshu_sock_reader_reset_fds(&reader);
        close(fd);
    }
    template <class T> T read() const {
        T payload;
        memcpy(&payload, reader.payload, sizeof(payload));
        return payload;
    }
    template <class T> int send(uint16_t kind, const T &payload) {
        return umeshu_sock_send(fd, kind, &payload, sizeof(payload));
    }
};

int configureFd(int fd) {
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0) return -errno;
    return 0;
}
} // namespace

struct HostServer {
    UmeshuMacHost *host;
    umeshu_handshake_ack_payload display;
    uint32_t generation;
    int listener = -1, wake[2] = {-1, -1};
    sockaddr_un address{};
    bool bound = false;
    std::thread worker;
#ifdef UMESHU_MACOS_TEST
    std::atomic<uint64_t> events{0};
#endif

    // Only the worker reads packets and owns mappings. Serialize admission,
    // removal and all sends so input cannot precede SURFACE_DELIVERED.
    std::mutex mutex;
    std::vector<std::unique_ptr<Peer>> peers;
    // Peers have stable addresses until removal under mutex. A PID can own
    // multiple sockets, including a WSI connection that never takes input.
    Peer *primary = nullptr;
    struct Popup {
        Peer *owner;
        umeshu_window_geometry_payload geometry;
        Peer *source = nullptr;
        uint32_t backend = 0;
    };
    std::vector<Popup> popups; // Back to front, same order as the content sublayers.
    DeferredGdi deferred;
    uint64_t deferred_ack_window_id = 0;
    Peer *last_source = nullptr;
    uint64_t last_window = 0;
    uint32_t last_backend = 0;
    Peer *swapchain_peer = nullptr;
    uint64_t swapchain_window = 0;
    int64_t last_vk_present_ms = 0;
    umeshu_lifecycle_cmd_payload lifecycle{};

    // Protected by mutex. Keep the original recipient across popup/focus changes.
    struct HeldKey {
        Peer *peer = nullptr;
        uint64_t window = 0;
        unsigned count = 0;

        bool send(uint8_t kind, uint32_t vk) const {
            return !peer->send(UMESHU_MSG_INPUT_EVENT, umeshu_input_event_payload{window, 0, 0, vk, 0, kind, {}});
        }
    };
    std::array<uint8_t, UmeshuMacHost::fastButton + 1> sources{};
    std::array<HeldKey, 256> held{};

    bool fastForwardHeld() const {
        return sources[UmeshuMacHost::fastButton] != 0;
    }

    struct ReleasedKeys {
        bool fast_forward = false;
        std::array<uint8_t, 256> vks{};
        size_t count = 0;
    };

    // Return the transitions to the caller so it can notify after unlocking.
    ReleasedKeys releaseKeys() {
        std::lock_guard lock(mutex);
        ReleasedKeys result{};
        result.fast_forward = fastForwardHeld();
        for (unsigned vk = 0; vk < held.size(); ++vk) {
            if (held[vk].count) {
                held[vk].send(UMESHU_INPUT_KEY_UP, vk);
                result.vks[result.count++] = uint8_t(vk);
            }
        }
        held = {};
        sources.fill(0);
        return result;
    }

    bool sendFrameReleaseLocked(Peer &p, uint64_t window_id, const umeshu_frame_present_payload &f,
                                int32_t status) {
        if (!p.frame_release) return true;
        umeshu_surface_ack_payload ack{
            window_id,
            f.frame_digest,
            f.generation,
            UMESHU_SURFACE_ACK_FRAME_PRESENTED,
            f.backend,
            p.pid,
            0,
            status,
        };
        return p.send(UMESHU_MSG_SURFACE_ACK, ack) == 0;
    }

    bool sendFrameRelease(Peer &p, uint64_t window_id, const umeshu_frame_present_payload &f,
                          int32_t status) {
        if (!p.frame_release) return true;
        std::lock_guard lock(mutex);
        return sendFrameReleaseLocked(p, window_id, f, status);
    }

    void discardDeferredLocked(int32_t status, const Peer *skip_peer = nullptr) {
        if (deferred.fd < 0) return;
        const int fd = std::exchange(deferred.fd, -1);
        const auto frame = deferred.frame;
        const uint64_t ack_win = std::exchange(deferred_ack_window_id, 0);
        for (auto &peer : peers) {
            if (peer->fd != fd) continue;
            if (peer.get() != skip_peer) sendFrameReleaseLocked(*peer, ack_win, frame, status);
            break;
        }
    }

    void discardDeferred(int32_t status) {
        std::lock_guard lock(mutex);
        discardDeferredLocked(status);
    }

    ~HostServer() {
        if (worker.joinable()) {
            while (write(wake[1], "!", 1) < 0 && errno == EINTR) {
            }
            worker.join();
        }
        for (auto &popup : popups) removePopup(host, popup.owner->pid, popup.geometry.window_id);
        if (listener >= 0) close(listener);
        if (bound) unlink(address.sun_path);
        for (int fd : wake)
            if (fd >= 0) close(fd);
    }

    int start(const char *path) {
        int rc = umeshu_sock_address(path, &address);
        if (rc) return rc;
        listener = socket(AF_UNIX, SOCK_STREAM, 0);
        if (listener < 0 || pipe(wake)) return -errno;
        for (int fd : {listener, wake[0], wake[1]})
            if ((rc = configureFd(fd))) return rc;
        if (bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address))) return -errno;
        bound = true;
        if (chmod(path, 0600) || listen(listener, 16)) return -errno;
        worker = std::thread(&HostServer::loop, this);
        return 0;
    }

    bool admit(Peer &p) {
        if (p.reader.header.kind != UMESHU_MSG_HANDSHAKE || p.reader.fd_count) return false;
        auto hello = p.read<umeshu_handshake_payload>();
        const bool frame_release = (hello.client_role & UMESHU_ROLE_FLAG_FRAME_RELEASE) != 0;
        const uint32_t role = hello.client_role & ~UMESHU_ROLE_FLAG_FRAME_RELEASE;
        if (!hello.pid || hello.pid > INT_MAX ||
            (role != UMESHU_ROLE_WINEANDROID_DRV && role != UMESHU_ROLE_EXTERNAL_RENDERER &&
             role != UMESHU_ROLE_VULKAN_WSI))
            return false;
        uint32_t backend =
            role == UMESHU_ROLE_VULKAN_WSI ? UMESHU_BACKEND_VULKAN_SWAPCHAIN : UMESHU_BACKEND_GDI_SURFACE;
        umeshu_surface_delivered_payload delivery{1,
                                                  generation,
                                                  display.display_width,
                                                  display.display_height,
                                                  backend,
                                                  UMESHU_DELIVERY_SHARED_AHB_FALLBACK,
                                                  0};
        std::lock_guard lock(mutex);
        if (p.send(UMESHU_MSG_HANDSHAKE_ACK, display) || p.send(UMESHU_MSG_SURFACE_DELIVERED, delivery) ||
            (lifecycle.command && p.send(UMESHU_MSG_LIFECYCLE_CMD, lifecycle)))
            return false;
        p.pid = hello.pid;
        p.role = role;
        p.frame_release = frame_release;
        return true;
    }

    auto findPopup(const Peer &p, uint64_t id) {
        return std::find_if(popups.begin(), popups.end(), [&](const Popup &popup) {
            return popup.owner->pid == p.pid && popup.geometry.window_id == id;
        });
    }

    void forgetWindow(const Peer &p, uint64_t id, const Peer *dropping = nullptr) {
        for (auto &peer : peers) {
            if (peer->pid != p.pid) continue;
            peer->slots.erase(id);
            if (deferred.fd == peer->fd && deferred.frame.window_id == id)
                discardDeferredLocked(-ECANCELED, dropping);
        }
        if (last_source && last_source->pid == p.pid && last_window == id) last_source = nullptr;
    }

    // Only a successful (possibly deduplicated) Present claims the canvas.
    void setSwapchain(Peer *peer, uint64_t window, int64_t present_ms = 0) {
        swapchain_peer = peer;
        swapchain_window = window;
        last_vk_present_ms = present_ms;
    }

    void releasePrimary(Peer &p) {
        p.primary_window_id = 0;
        p.primary_disabled = false;
        if (primary != &p) return;
        primary = nullptr;
        for (auto &other : peers)
            if (other->primary_window_id && other->role != UMESHU_ROLE_VULKAN_WSI)
                primary = other.get();
    }

    void geometry(Peer &p, const umeshu_window_geometry_payload &g) {
        {
            std::lock_guard lock(mutex);
            auto it = findPopup(p, g.window_id);
            const bool popup = g.state == UMESHU_WINDOW_VISIBLE_POPUP ||
                (g.reserved & (UMESHU_WINDOW_FLAG_POPUP | UMESHU_WINDOW_FLAG_MODAL)) ||
                (it != popups.end() && g.state != UMESHU_WINDOW_VISIBLE_PRIMARY);
            if (!popup && swapchain_peer && swapchain_peer->pid == p.pid &&
                same_primary(swapchain_window, g.window_id) &&
                ((g.reserved & UMESHU_WINDOW_FLAG_SWAPCHAIN_INACTIVE) || g.state == UMESHU_WINDOW_DESTROYED)) {
                if (g.state == UMESHU_WINDOW_DESTROYED && swapchain_window != g.window_id)
                    forgetWindow(p, swapchain_window);
                setSwapchain(nullptr, 0);
            }
            if (g.state == UMESHU_WINDOW_DESTROYED) {
                if (primary == &p && p.primary_window_id == g.window_id)
                    discardDeferredLocked(-ECANCELED);
                forgetWindow(p, g.window_id);
                if (it != popups.end()) {
                    removePopup(host, p.pid, g.window_id);
                    popups.erase(it);
                }
                if (p.primary_window_id == g.window_id) releasePrimary(p);
                return;
            }
            if (!g.width || !g.height || g.width > 16384 || g.height > 16384) return;
            if (popup) {
                if (p.primary_window_id == g.window_id) releasePrimary(p);
                if (it == popups.end() && popups.size() >= 128) return;
                Popup next{&p, g};
                if (it != popups.end()) {
                    if (g.state == UMESHU_WINDOW_RESIZED && !g.reserved)
                        next.geometry.reserved = it->geometry.reserved;
                    next.source = it->source;
                    next.backend = it->backend;
                    popups.erase(it);
                }
                popups.push_back(next);
                updatePopup(host, p.pid, next.geometry);
                return;
            }
            if (g.state != UMESHU_WINDOW_VISIBLE_PRIMARY && g.state != UMESHU_WINDOW_RESIZED) return;
            if (it != popups.end()) {
                removePopup(host, p.pid, g.window_id);
                popups.erase(it);
            }
            if (primary && (primary->pid != p.pid || primary->primary_window_id != g.window_id ||
                            (deferred.fd >= 0 && (deferred.frame.width != g.width || deferred.frame.height != g.height))))
                discardDeferredLocked(-ECANCELED);
            primary = &p;
            p.primary_window_id = g.window_id;
            p.primary_disabled = g.reserved & UMESHU_WINDOW_FLAG_DISABLED;
        }
        host->resize_content(g.width, g.height);
    }

    Peer *inputTarget(uint8_t kind, int32_t x, int32_t y, uint64_t &window) const {
        const bool pointer = kind <= UMESHU_INPUT_MOUSE_WHEEL;
        const bool disabled = primary && primary->primary_disabled;
        for (auto it = popups.rbegin(); it != popups.rend(); ++it) {
            const auto &g = it->geometry;
            const bool modal = g.reserved & UMESHU_WINDOW_FLAG_MODAL;
            const bool hit = x >= g.client_x && y >= g.client_y &&
                int64_t(x) - g.client_x < g.width && int64_t(y) - g.client_y < g.height;
            if (!(g.reserved & UMESHU_WINDOW_FLAG_DISABLED) && (pointer ? hit : modal || disabled)) {
                window = g.window_id;
                return it->owner;
            }
            if (modal || disabled) return nullptr;
        }
        if (disabled) return nullptr;
        if (swapchain_peer && (!primary || primary->role == UMESHU_ROLE_VULKAN_WSI ||
                               primary->pid != swapchain_peer->pid)) {
            for (auto it = peers.rbegin(); it != peers.rend(); ++it) {
                auto &p = *it;
                if (p->pid == swapchain_peer->pid && p->role != UMESHU_ROLE_VULKAN_WSI) {
                    window = p->primary_window_id ? p->primary_window_id : 1;
                    return p.get();
                }
            }
        }
        if (primary && primary->role != UMESHU_ROLE_VULKAN_WSI) {
            window = primary->primary_window_id;
            return primary;
        }
        Peer *target = nullptr;
        for (auto &p : peers) {
            if (!p->pid || p->role == UMESHU_ROLE_VULKAN_WSI) continue;
            if (!target || (primary && p->pid == primary->pid) ||
                ((!primary || target->pid != primary->pid) && p->role == UMESHU_ROLE_WINEANDROID_DRV))
                target = p.get();
        }
        window = target && target->primary_window_id ? target->primary_window_id : 1;
        return target;
    }

    bool present(Peer &p, umeshu_frame_present_payload f, uint64_t ack_window_id) {
        if (f.generation != generation) return sendFrameRelease(p, ack_window_id, f, -ESTALE);
        if (f.slot_index >= UMESHU_MAX_SWAPCHAIN_SLOTS) {
            sendFrameRelease(p, ack_window_id, f, -EINVAL);
            return false;
        }
        auto slots = p.slots.find(f.window_id);
        if (slots == p.slots.end()) return sendFrameRelease(p, ack_window_id, f, -ENOENT);
        auto &slot = slots->second[f.slot_index];
        auto &r = slot.info;
        if (r.generation != f.generation || r.width != f.width || r.height != f.height ||
            r.window_id != f.window_id)
            return sendFrameRelease(p, ack_window_id, f, -EINVAL);
        if (f.backend != UMESHU_BACKEND_GDI_SURFACE && f.backend != UMESHU_BACKEND_VULKAN_SWAPCHAIN) {
            sendFrameRelease(p, ack_window_id, f, -EINVAL);
            return false;
        }
        const bool vulkan = f.backend == UMESHU_BACKEND_VULKAN_SWAPCHAIN;
        if (r.ahb_format == iosf && !vulkan) {
            sendFrameRelease(p, ack_window_id, f, -EINVAL);
            return false;
        }
        // The socket worker is the sole writer of peer and popup state.
        if (auto it = findPopup(p, f.window_id); it != popups.end()) {
            if (it->source != &p || it->backend != f.backend) f.dirty_count = 0;
            it->source = &p;
            it->backend = f.backend;
            int result = presentPopup(host, p.pid, f.window_id, static_cast<const uint8_t *>(slot.mapping),
                                      r.ahb_format == iosf ? r.stride_pixels : 0, f.width, f.height,
                                      r.stride_pixels, f.dirty_rects, f.dirty_count);
            return sendFrameRelease(p, ack_window_id, f, result < 0 ? result : 0);
        }
        const bool same = swapchain_peer && swapchain_peer->pid == p.pid &&
                          same_primary(swapchain_window, f.window_id);
        if (!vulkan && same && DeferredGdi::remaining(last_vk_present_ms, umeshu_sock_now_ms())) {
            discardDeferred(-ECANCELED);
            deferred.remember(p.fd, f);
            deferred_ack_window_id = ack_window_id;
            return true;
        }
        if (last_source != &p || last_backend != f.backend || last_window != f.window_id)
            f.dirty_count = 0;
        int result;
        if (r.ahb_format == iosf) {
            result = umeshu_macos_host_present_iosurface(host, r.stride_pixels, f.width, f.height,
                                                         f.dirty_rects, f.dirty_count);
        } else {
            result = umeshu_macos_host_present_rgba(host, static_cast<const uint8_t *>(slot.mapping),
                                                    f.width, f.height, r.stride_pixels, f.dirty_rects,
                                                    f.dirty_count);
        }
        if (result < 0) {
            last_source = nullptr;
            return sendFrameRelease(p, ack_window_id, f, result);
        }
        last_source = &p;
        last_window = f.window_id;
        last_backend = f.backend;
        std::lock_guard lock(mutex);
        // The delayed image is a fallback only while it is newer than the
        // last accepted primary Present. Popups and failed frames exit above.
        discardDeferredLocked(-ECANCELED);
        if (f.backend == UMESHU_BACKEND_VULKAN_SWAPCHAIN) {
            // A deduplicated Present (result == 0) still counts as activity.
            setSwapchain(&p, f.window_id, umeshu_sock_now_ms());
        } else if (swapchain_peer) {
            setSwapchain(nullptr, 0);
        }
        // A separate producer for the same HWND must not replace the
        // geometry owner's disabled flag or capture keyboard input.
        if (!primary || (p.role != UMESHU_ROLE_VULKAN_WSI &&
                         (primary->role == UMESHU_ROLE_VULKAN_WSI || primary->primary_window_id != f.window_id))) {
            if (p.primary_window_id != f.window_id) p.primary_disabled = false;
            p.primary_window_id = f.window_id;
            primary = &p;
        }
        return sendFrameReleaseLocked(p, ack_window_id, f, 0);
    }

    bool handle(Peer &p) {
        if (!p.pid) return admit(p);
        auto kind = p.reader.header.kind;
        if (kind != UMESHU_MSG_BUFFER_REGISTER && p.reader.fd_count) return false;
        switch (kind) {
        case UMESHU_MSG_BUFFER_REGISTER: {
            auto r = p.read<umeshu_buffer_register_payload>();
            if (r.generation != generation) return true;
            r.window_id = umeshu_host::window_id(r.window_id);
            if (!p.slots.count(r.window_id) && p.slots.size() >= 128) return false;
            if (deferred.fd == p.fd && deferred.frame.window_id == r.window_id &&
                deferred.frame.slot_index == r.slot_index) {
                discardDeferred(-ECANCELED);
            } else {
                deferred.cancel_slot(p.fd, r);
            }
            return r.slot_index < UMESHU_MAX_SWAPCHAIN_SLOTS &&
                   p.slots[r.window_id][r.slot_index].load(r, p.reader);
        }
        case UMESHU_MSG_WINDOW_GEOMETRY: {
            auto g = p.read<umeshu_window_geometry_payload>();
            g.window_id = umeshu_host::window_id(g.window_id);
            geometry(p, g);
            return true;
        }
        case UMESHU_MSG_PRODUCER_SWITCH: {
            auto change = p.read<umeshu_producer_switch_payload>();
            if (change.surface_generation != generation) return true;
            std::lock_guard lock(mutex);
            change.window_id = umeshu_host::window_id(change.window_id);
            if (findPopup(p, change.window_id) != popups.end()) return true;
            if (change.target_producer == UMESHU_BACKEND_VULKAN_SWAPCHAIN) return true;
            if (change.target_producer == UMESHU_BACKEND_GDI_SURFACE) {
                if (swapchain_peer && swapchain_peer->pid == p.pid && same_primary(change.window_id, swapchain_window))
                    setSwapchain(nullptr, 0);
            } else return false;
            return true;
        }
        case UMESHU_MSG_FRAME_PRESENT: {
            auto f = p.read<umeshu_frame_present_payload>();
            const uint64_t raw_window_id = f.window_id;
            f.window_id = umeshu_host::window_id(f.window_id);
            return present(p, f, raw_window_id);
        }
        case UMESHU_MSG_INPUT_ACTIVITY:
        case UMESHU_MSG_PERF_REPORT:
        case UMESHU_MSG_SURFACE_ACK:
            return true;
        default:
            return false;
        }
    }

    void loop() {
        std::vector<pollfd> fds;
        for (;;) {
            fds = {{wake[0], POLLIN, 0}, {listener, POLLIN, 0}};
            int timeout = deferred.timeout(last_vk_present_ms, umeshu_sock_now_ms());
            if (!timeout) {
                const int source = std::exchange(deferred.fd, -1);
                const auto frame = deferred.frame;
                const uint64_t ack_win = std::exchange(deferred_ack_window_id, 0);
                for (auto &p : peers) {
                    if (source != p->fd) continue;
                    @autoreleasepool { present(*p, frame, ack_win); }
                    break;
                }
                continue;
            }
            for (auto &p : peers) {
                fds.push_back({p->fd, POLLIN, 0});
                if (p->pid) continue;
                int left = int(std::max<int64_t>(0, p->deadline - umeshu_sock_now_ms()));
                timeout = timeout < 0 ? left : std::min(timeout, left);
            }
            int rc = poll(fds.data(), fds.size(), timeout);
            if (rc < 0 && errno == EINTR) continue;
            if (rc < 0 || fds[0].revents) {
                discardDeferred(-ECANCELED);
                return;
            }
            if (fds[1].revents & POLLIN) {
                int fd = accept(listener, nullptr, nullptr);
                if (fd >= 0) {
                    std::lock_guard lock(mutex);
                    if (configureFd(fd) || peers.size() >= 32) close(fd);
                    else peers.push_back(std::make_unique<Peer>(fd));
                }
            }
            for (size_t i = fds.size(); i-- > 2;) {
                auto &p = *peers[i - 2];
                bool drop = false;
                if (fds[i].revents & POLLIN) {
                    @autoreleasepool {
                        int status = umeshu_sock_receive(p.fd, &p.reader, umeshu_sock_deadline(0));
                        drop = status < 0 || (status == 1 && !handle(p));
                        if (status == 1) umeshu_sock_reader_reset_fds(&p.reader);
#ifdef UMESHU_MACOS_TEST
                        if (status == 1 && p.reader.header.kind == UMESHU_MSG_WINDOW_GEOMETRY) ++events;
#endif
                    }
                } else if (fds[i].revents) drop = true;
                if (drop || (!p.pid && umeshu_sock_now_ms() >= p.deadline)) {
                    std::unique_lock lock(mutex);
                    bool wasHeld = fastForwardHeld();
                    if (deferred.fd == p.fd) {
                        deferred.fd = -1;
                        deferred_ack_window_id = 0;
                    }
                    if (last_source == &p) last_source = nullptr;
                    for (auto it = popups.begin(); it != popups.end();) {
                        if (it->source == &p) it->source = nullptr;
                        if (it->owner != &p) { ++it; continue; }
                        forgetWindow(p, it->geometry.window_id, &p);
                        removePopup(host, p.pid, it->geometry.window_id);
                        it = popups.erase(it);
                    }
                    if (swapchain_peer == &p) setSwapchain(nullptr, 0);
                    releasePrimary(p);
                    for (auto &vk : sources)
                        if (held[vk].peer == &p) vk = 0;
                    for (auto &key : held)
                        if (key.peer == &p) key = {};
                    peers.erase(peers.begin() + (i - 2));
                    bool released = wasHeld && !fastForwardHeld();
                    lock.unlock();
                    if (released) {
                        @autoreleasepool {
                            host->notifyFastForward(false);
                        }
                    }
#ifdef UMESHU_MACOS_TEST
                    ++events;
#endif
                }
            }
        }
    }
};

#ifdef UMESHU_MACOS_TEST
uint64_t testSocketEvents(UmeshuMacHost *host) {
    return host->server->events.load();
}

// Exercise the real poll loop with pre-connected local peers on hosts where
// the test process lacks permission to bind a filesystem socket.
void startSocketPairs(UmeshuMacHost *host, const std::array<int, 3> &fds) {
    auto s = std::make_shared<HostServer>();
    s->host = host;
    s->generation = host->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    s->display = {640, 480, 120000, UMESHU_FEATURE_FRAME_RELEASE};
    if (pipe(s->wake)) abort();
    for (int fd : fds)
        s->peers.push_back(std::make_unique<Peer>(fd));
    host->server = s;
    s->worker = std::thread(&HostServer::loop, s.get());
}
#endif

uint32_t umeshu_macos_host_get_generation(const UmeshuMacHost *host) {
    return host ? host->generation.load(std::memory_order_acquire) : 0;
}

int32_t umeshu_macos_resolve_display_plan(uint32_t screen_width_px, uint32_t screen_height_px,
                                          uint32_t screen_refresh_mhz, uint32_t virtual_width,
                                          uint32_t virtual_height, uint32_t *out_virtual_width,
                                          uint32_t *out_virtual_height, uint32_t *out_max_refresh_mhz) {
    return umeshu_launch_resolve_display_plan(screen_width_px, screen_height_px, screen_refresh_mhz,
                                              virtual_width, virtual_height, out_virtual_width,
                                              out_virtual_height, out_max_refresh_mhz);
}

int32_t umeshu_macos_host_start_socket(UmeshuMacHost *host, const char *path, uint32_t w, uint32_t h,
                                       uint32_t mhz) {
    if (!host || !w || !h) return -EINVAL;
    std::lock_guard lock(host->socket_mutex);
    if (host->server) return -EALREADY;
    const uint32_t current = host->generation.load(std::memory_order_acquire);
    if (current == UINT32_MAX) return -EOVERFLOW;
    try {
        auto server = std::make_shared<HostServer>();
        server->host = host;
        server->display = {w, h, mhz, UMESHU_FEATURE_FRAME_RELEASE};
        server->generation = current + 1;
        int rc = server->start(path);
        if (rc) return rc;
        host->server = server;
        host->generation.store(current + 1, std::memory_order_release);
        return 0;
    } catch (const std::system_error &e) {
        return -e.code().value();
    } catch (const std::bad_alloc &) {
        return -ENOMEM;
    }
}

void umeshu_macos_host_stop_socket(UmeshuMacHost *host) {
    if (!host) return;
    // Detach before joining. A worker callback can re-enter the host while
    // the server destructor waits for the worker to exit.
    std::shared_ptr<HostServer> server;
    {
        std::lock_guard lock(host->socket_mutex);
        server = std::move(host->server);
    }
    if (!server) return;
    auto released = server->releaseKeys();
    for (size_t i = 0; i < released.count; ++i)
        host->notifyInput(UMESHU_INPUT_KEY_UP, 0, 0, released.vks[i], 0);
    if (released.fast_forward) host->notifyFastForward(false);
}

void umeshu_macos_host_release_held_inputs(UmeshuMacHost *host) {
    if (!host) return;
    HostServer::ReleasedKeys released{};
    {
        std::lock_guard control(host->socket_mutex);
        if (host->server) released = host->server->releaseKeys();
    }
    for (size_t i = 0; i < released.count; ++i)
        host->notifyInput(UMESHU_INPUT_KEY_UP, 0, 0, released.vks[i], 0);
    if (released.fast_forward) host->notifyFastForward(false);
}

void umeshu_macos_host_set_fast_forward_callback(UmeshuMacHost *host, void (*callback)(void *, int32_t),
                                                 void *context) {
    if (!host) return;
    std::lock_guard lock(host->callback_mutex);
    host->fast_forward_callback = callback;
    host->fast_forward_context = callback ? context : nullptr;
}

void umeshu_macos_host_set_input_callback(UmeshuMacHost *host,
    void (*callback)(void *, uint8_t, int32_t, int32_t, uint32_t, int32_t), void *context) {
    if (!host) return;
    std::lock_guard lock(host->callback_mutex);
    host->input_callback = callback;
    host->input_context = callback ? context : nullptr;
}

void UmeshuMacHost::notifyFastForward(bool held) {
    void (^view)(BOOL);
    void (*callback)(void *, int32_t);
    void *context;
    {
        std::lock_guard lock(callback_mutex);
        view = fast_forward_view;
        callback = fast_forward_callback;
        context = fast_forward_context;
    }
    if (view) view(held);
    if (callback) callback(context, held);
}

void UmeshuMacHost::notifyInput(uint8_t kind, int32_t x, int32_t y, uint32_t code, int32_t value) {
    void (*callback)(void *, uint8_t, int32_t, int32_t, uint32_t, int32_t);
    void *context;
    {
        std::lock_guard lock(callback_mutex);
        callback = input_callback;
        context = input_context;
    }
    if (callback) callback(context, kind, x, y, code, value);
}

bool UmeshuMacHost::fastForwardHeld() {
    std::lock_guard control(socket_mutex);
    if (!server) return false;
    std::lock_guard lock(server->mutex);
    return server->fastForwardHeld();
}

void UmeshuMacHost::key(uint16_t source, uint8_t vk, bool down, bool repeat, bool toggle) {
    uint8_t sent_kind = 0;
    uint32_t sent_vk = 0;
    bool notify_ff = false;
    bool is_held = false;
    {
        std::unique_lock control(socket_mutex);
        if (!server || source > fastButton || (down && !vk)) return;
        std::unique_lock lock(server->mutex);
        auto &pressed = server->sources[source];
        bool wasHeld = pressed != 0;
        if (toggle && pressed) down = false;
        if (!down) {
            if (!pressed) return;
            auto &key = server->held[pressed];
            if (!--key.count) {
                key.send(UMESHU_INPUT_KEY_UP, pressed);
                sent_kind = UMESHU_INPUT_KEY_UP;
                sent_vk = pressed;
                key = {};
            }
            pressed = 0;
        } else if (pressed) {
            if (repeat && server->held[pressed].send(UMESHU_INPUT_KEY_DOWN, pressed)) {
                sent_kind = UMESHU_INPUT_KEY_DOWN;
                sent_vk = pressed;
            }
        } else if (!repeat) {
            auto &key = server->held[vk];
            if (!key.count) {
                key.peer = server->inputTarget(UMESHU_INPUT_KEY_DOWN, 0, 0, key.window);
                if (!key.peer || !key.send(UMESHU_INPUT_KEY_DOWN, vk)) {
                    key = {};
                    return;
                }
                sent_kind = UMESHU_INPUT_KEY_DOWN;
                sent_vk = vk;
            }
            ++key.count;
            pressed = vk;
        }
        is_held = pressed != 0;
        notify_ff = source == fastButton && is_held != wasHeld;
    }
    if (sent_kind) notifyInput(sent_kind, 0, 0, sent_vk, 0);
    if (notify_ff) notifyFastForward(is_held);
}

static int32_t sendInput(UmeshuMacHost *host, uint8_t kind, int32_t x, int32_t y, uint32_t code,
                         int32_t value, bool checked, uint32_t *recipient = nullptr) {
    if (!host || kind < UMESHU_INPUT_POINTER_MOVE || kind > UMESHU_INPUT_UNICODE_CHAR) return -EINVAL;
    std::lock_guard control(host->socket_mutex);
    if (!host->server) return -ENOTCONN;
    auto &s = *host->server;
    std::lock_guard lock(s.mutex);
    uint64_t window;
    if (checked) {
        if (s.lifecycle.command == UMESHU_LIFECYCLE_PREPARE_BACKGROUND ||
            s.lifecycle.command == UMESHU_LIFECYCLE_REQUEST_SHUTDOWN) return -EAGAIN;
        // During startup the compatibility API can target a peer before it
        // announces a window. A test must never count that as delivered.
        if (!s.primary && s.popups.empty()) return -ENOTCONN;
    }
    Peer *target = s.inputTarget(kind, x, y, window);
    if (!target) return checked ? -ENOTCONN : 0;
    if (recipient && *recipient && *recipient != target->pid) return -ENOTCONN;
    int rc = target->send(UMESHU_MSG_INPUT_EVENT,
                          umeshu_input_event_payload{window, x, y, code, value, kind, {}});
    if (!rc && recipient) *recipient = target->pid;
    return rc;
}

int32_t umeshu_macos_host_send_input(UmeshuMacHost *host, uint8_t kind, int32_t x, int32_t y, uint32_t code,
                                     int32_t value) {
    return sendInput(host, kind, x, y, code, value, false);
}

int32_t umeshu_macos_host_send_input_checked(UmeshuMacHost *host, uint8_t kind, int32_t x, int32_t y,
                                             uint32_t code, int32_t value) {
    return sendInput(host, kind, x, y, code, value, true);
}

int32_t umeshu_macos_host_send_input_for_process(UmeshuMacHost *host, uint8_t kind, int32_t x, int32_t y,
                                                 uint32_t code, int32_t value, uint32_t *recipient) {
    if (!recipient) return -EINVAL;
    return sendInput(host, kind, x, y, code, value, true, recipient);
}

int32_t umeshu_macos_host_send_lifecycle(UmeshuMacHost *host, uint32_t cmd, uint32_t epoch) {
    if (!host || cmd < UMESHU_LIFECYCLE_RESUME_FOREGROUND || cmd > UMESHU_LIFECYCLE_REQUEST_SHUTDOWN)
        return -EINVAL;
    std::lock_guard control(host->socket_mutex);
    if (!host->server) return -ENOTCONN;
    auto &s = *host->server;
    std::lock_guard lock(s.mutex);
    s.lifecycle = {cmd, epoch};
    int result = 0;
    for (auto &p : s.peers)
        if (p->pid) {
            int rc = p->send(UMESHU_MSG_LIFECYCLE_CMD, s.lifecycle);
            if (rc) result = rc;
        }
    return result;
}

static int32_t writeDisplayConfig(const char *path, uint32_t mode, int32_t dedup, int32_t hud,
                                  int32_t dedither, const char *style) {
    static const char *names[] = {"off", "fsr1", "anime4k_fast"};
    if (!path || !*path || mode >= std::size(names)) return -EINVAL;
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path) >= int(sizeof(tmp))) return -ENAMETOOLONG;
    int fd = mkstemp(tmp);
    if (fd < 0) return -errno;
    int rc =
        dprintf(fd, "upscaler=%s\ndedup=%d\ndamage_overlay=%d\n", names[mode], !!dedup, !!hud) < 0 ? -errno : 0;
    if (!rc && style && dprintf(fd, "dedither=%d\nstyle=%s\n", !!dedither, style) < 0) rc = -errno;
    if (close(fd) && !rc) rc = -errno;
    if (!rc && rename(tmp, path)) rc = -errno;
    if (rc) unlink(tmp);
    return rc;
}

int32_t umeshu_macos_write_display_config(const char *path, uint32_t mode, int32_t dedup, int32_t hud) {
    return writeDisplayConfig(path, mode, dedup, hud, 0, nullptr);
}

int32_t umeshu_macos_write_display_config_ex(const char *path, uint32_t mode, int32_t dedup, int32_t hud,
                                             int32_t dedither, uint32_t style) {
    static const char *styles[] = {"none", "crt", "lcd", "warm_paper"};
    if (style >= std::size(styles)) return -EINVAL;
    return writeDisplayConfig(path, mode, dedup, hud, dedither, styles[style]);
}
