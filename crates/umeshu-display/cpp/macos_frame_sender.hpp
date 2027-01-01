#pragma once

/*
 * Standalone macOS host-present frame sender (umeshu-protocol v2).
 *
 * Shared across macOS GPU producers (Vulkan WSI layer, Metal direct,
 * DXMT Native, and ARM64EC PE WineMetal) when host presentation is active:
 *   UMESHU_MACOS_PRESENT=host  AND  UMESHU_HOST_SOCKET=<non-empty path>
 *
 * In-process rules:
 *  - Never installs signal handlers (uses SO_NOSIGPIPE / MSG_NOSIGNAL).
 *  - Spawns no background threads (uses mutex + wake pipe + poll).
 *  - Header-only C++17 (no Objective-C dependency).
 */

#if __has_include("../../umeshu-protocol/include/umeshu_protocol.h")
#include "../../umeshu-protocol/include/umeshu_protocol.h"
#elif __has_include("umeshu_protocol.h")
#include "umeshu_protocol.h"
#else
#error "umeshu_protocol.h not found on include path"
#endif

#if UMESHU_PROTOCOL_VERSION != 2
#error "macos_frame_sender.hpp requires UMESHU_PROTOCOL_VERSION == 2"
#endif

#if !defined(UMESHU_ROLE_FLAG_FRAME_RELEASE) || !defined(UMESHU_FEATURE_FRAME_RELEASE)
#error "umeshu_protocol.h must define UMESHU_ROLE_FLAG_FRAME_RELEASE and UMESHU_FEATURE_FRAME_RELEASE"
#endif

#include "frame_pacer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace umeshu_display {

inline constexpr uint32_t kMacosRoleFlagFrameRelease = UMESHU_ROLE_FLAG_FRAME_RELEASE;
inline constexpr uint32_t kMacosFeatureFrameRelease  = UMESHU_FEATURE_FRAME_RELEASE;
inline constexpr uint32_t kMacosShmFormatRgba8888    = 1u;
inline constexpr uint32_t kMacosDefaultSlotCount     = 3u;
inline constexpr uint32_t kMacosMaxDimension         = 16384u;
inline constexpr uint32_t kMacosRowAlignPixels       = 64u; /* 256 bytes per row */

/* Return UMESHU_HOST_SOCKET iff UMESHU_MACOS_PRESENT == "host" and UMESHU_HOST_SOCKET is non-empty. */
inline const char *macosHostSocketPath() noexcept {
    const char *present = std::getenv("UMESHU_MACOS_PRESENT");
    if (!present || std::strcmp(present, "host") != 0) return nullptr;
    const char *sock = std::getenv("UMESHU_HOST_SOCKET");
    return (sock && sock[0] != '\0') ? sock : nullptr;
}

inline bool macosHostPresentEnabled() noexcept {
    return macosHostSocketPath() != nullptr;
}

using MacdrvWindowIdFn = uint64_t (*)(void *);

/* Resolve Wine's winemac.so `uint64_t umeshu_macdrv_window_id(void *hwnd)`.
 * Caches the first non-null result and balances dlopen(RTLD_NOLOAD) with dlclose. */
inline MacdrvWindowIdFn lookupMacdrvWindowIdFn() noexcept {
    static std::atomic<MacdrvWindowIdFn> cached{nullptr};
    if (auto fn = cached.load(std::memory_order_acquire)) {
        return fn;
    }
    if (void *sym = dlsym(RTLD_DEFAULT, "umeshu_macdrv_window_id")) {
        auto fn = reinterpret_cast<MacdrvWindowIdFn>(sym);
        cached.store(fn, std::memory_order_release);
        return fn;
    }
#ifdef __APPLE__
    const uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        const char *img = _dyld_get_image_name(i);
        if (!img) continue;
        const size_t len = std::strlen(img);
        static constexpr char kSuffix[] = "/winemac.so";
        static constexpr size_t kSuffixLen = sizeof(kSuffix) - 1;
        if ((len >= kSuffixLen && std::strcmp(img + len - kSuffixLen, kSuffix) == 0) ||
            std::strcmp(img, "winemac.so") == 0) {
            void *handle = dlopen(img, RTLD_NOLOAD | RTLD_LAZY);
            if (!handle) continue;
            void *sym = dlsym(handle, "umeshu_macdrv_window_id");
            dlclose(handle);
            if (sym) {
                auto fn = reinterpret_cast<MacdrvWindowIdFn>(sym);
                cached.store(fn, std::memory_order_release);
                return fn;
            }
        }
    }
#endif
    return nullptr;
}

inline uint64_t normalizeFallbackWindowId(uint64_t hwnd) noexcept {
    if ((hwnd >> 32) == UINT32_MAX) hwnd = static_cast<uint32_t>(hwnd);
    return hwnd ? hwnd : 1u;
}

inline uint64_t resolveMacosHostWindowId(uint64_t hwnd, bool *used_driver = nullptr) noexcept {
    if (auto fn = lookupMacdrvWindowIdFn()) {
        if (used_driver) *used_driver = true;
        return fn(reinterpret_cast<void *>(static_cast<uintptr_t>(hwnd)));
    }
    if (used_driver) *used_driver = false;
    return normalizeFallbackWindowId(hwnd);
}

inline uint64_t resolveMacosHostWindowId(void *hwnd, bool *used_driver = nullptr) noexcept {
    return resolveMacosHostWindowId(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd)), used_driver);
}

/* Ref-counted shared-memory backing so mmap/fd outlive disconnect, forgetWindow,
 * or resize until every MacosSlotLease and async GPU wrapper (e.g. MTLBuffer
 * deallocator) has retired. */
struct MacosShmBacking {
    void             *data     = nullptr;
    size_t            map_size = 0;
    int               fd       = -1;
    uint64_t          cookie   = 0;
    std::atomic<bool> retired{false};

    MacosShmBacking(void *p, size_t sz, int f, uint64_t c) noexcept
        : data(p), map_size(sz), fd(f), cookie(c) {}

    ~MacosShmBacking() noexcept {
        if (data && map_size) ::munmap(data, map_size);
        if (fd >= 0) ::close(fd);
    }

    MacosShmBacking(const MacosShmBacking &) = delete;
    MacosShmBacking &operator=(const MacosShmBacking &) = delete;
};

struct MacosSlotLease {
    uint64_t window_id     = 0;
    uint32_t slot_index    = 0;
    uint32_t generation    = 0;
    uint32_t width         = 0;
    uint32_t height        = 0;
    uint32_t stride_pixels = 0;
    uint32_t bytes_per_row = 0;
    uint64_t buffer_cookie = 0;
    void    *data          = nullptr;
    size_t   map_size      = 0;
    size_t   image_bytes   = 0;
    int      fd            = -1;
    std::shared_ptr<MacosShmBacking> backing;

    bool valid() const noexcept {
        return backing != nullptr && data != nullptr && width > 0 && height > 0 && map_size >= image_bytes;
    }

    bool retired() const noexcept {
        return !backing || backing->retired.load(std::memory_order_acquire);
    }
};

struct MacosFrameSenderStats {
    uint64_t frames_sent          = 0;
    uint64_t acks_received        = 0;
    uint64_t ack_failures         = 0;
    uint64_t buffer_registrations = 0;
    uint64_t generation_changes   = 0;
    int32_t  last_ack_status      = 0;
    uint32_t current_generation   = 0;
    uint32_t in_flight_slots      = 0;
};

class MacosFrameSender {
public:
    /* Called while `backing` is still mapped so GPU caches can drop their wrapper
     * references before the sender releases its shared_ptr<MacosShmBacking>. */
    using BufferReleaseCallback = std::function<void(uint64_t buffer_cookie, void *data, size_t map_size)>;

    explicit MacosFrameSender(uint32_t slot_count = kMacosDefaultSlotCount,
                              uint32_t backend = UMESHU_BACKEND_VULKAN_SWAPCHAIN) noexcept
        : slot_count_(std::clamp(slot_count, 1u, static_cast<uint32_t>(UMESHU_MAX_SWAPCHAIN_SLOTS))),
          backend_(backend) {}

    ~MacosFrameSender() {
        disconnect();
    }

    MacosFrameSender(const MacosFrameSender &) = delete;
    MacosFrameSender &operator=(const MacosFrameSender &) = delete;

    void setBufferReleaseCallback(BufferReleaseCallback cb) {
        std::lock_guard<std::mutex> lock(mutex_);
        release_cb_ = std::move(cb);
    }

    /* Connect to a Unix socket path (defaults to macosHostSocketPath()) and run v2 handshake.
     * Falls back once to plain UMESHU_ROLE_VULKAN_WSI if an older host rejects the role bit. */
    int connect(const char *socket_path = nullptr, int timeout_ms = 5000) {
        const char *path = (socket_path && socket_path[0] != '\0') ? socket_path : macosHostSocketPath();
        if (!path || path[0] == '\0') return -EINVAL;

        const int64_t deadline = nowMs() + (timeout_ms < 0 ? 5000 : timeout_ms);
        int fd = openUnixSocket(path);
        if (fd < 0) return fd;

        bool got_ack = false;
        int rc = connectFdImpl(fd, /*request_frame_release=*/true, deadline, &got_ack);
        if (rc == 0) return 0;

        if (!got_ack && (rc == -ECONNRESET || rc == -EPIPE || rc == -EPROTO)) {
            if (deadline - nowMs() > 0) {
                int fallback_fd = openUnixSocket(path);
                if (fallback_fd < 0) return fallback_fd;
                rc = connectFdImpl(fallback_fd, /*request_frame_release=*/false, deadline, nullptr);
                if (rc == 0) return 0;
            }
        }
        return rc;
    }

    /* Adopt an already-connected AF_UNIX SOCK_STREAM fd and run v2 handshake.
     * Takes ownership of `connected_fd` (closes it on failure or disconnect). */
    int connectFd(int connected_fd, int timeout_ms = 5000) {
        const int64_t deadline = nowMs() + (timeout_ms < 0 ? 5000 : timeout_ms);
        return connectFdImpl(connected_fd, /*request_frame_release=*/true, deadline, nullptr);
    }

    void disconnect() {
        std::unique_lock<std::mutex> lock(mutex_);
        disconnectLocked(lock);
        closeWakePipeLocked();
    }

    bool isConnected() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return connected_ && fd_ >= 0;
    }

    bool frameReleaseNegotiated() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return connected_ && frame_release_negotiated_;
    }

    uint32_t generation() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return generation_;
    }

    umeshu_handshake_ack_payload handshakeAck() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return handshake_ack_;
    }

    MacosFrameSenderStats stats() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        MacosFrameSenderStats out = stats_;
        out.current_generation = generation_;
        uint32_t inflight = 0;
        for (const auto &kv : windows_) {
            for (const auto &s : kv.second.slots) {
                if (s.state == SlotState::InFlight) ++inflight;
            }
        }
        out.in_flight_slots = inflight;
        return out;
    }

    /* Acquire a free shared-memory RGBA8888 slot for `window_id` at `width x height`. */
    int acquireSlot(uint64_t window_id, uint32_t width, uint32_t height,
                    MacosSlotLease &out_lease, int ack_timeout_ms = 5000) {
        out_lease = {};
        if (!window_id || !width || !height || width > kMacosMaxDimension || height > kMacosMaxDimension) {
            return -EINVAL;
        }

        std::unique_lock<std::mutex> lock(mutex_);
        if (!connected_ || fd_ < 0) return -ENOTCONN;

        const uint32_t stride_pixels = alignUpU32(width, kMacosRowAlignPixels);
        if (stride_pixels < width || stride_pixels > static_cast<uint32_t>(INT_MAX / 4)) {
            return -EINVAL;
        }
        const uint32_t bytes_per_row = stride_pixels * 4u;
        const size_t image_bytes = static_cast<size_t>(bytes_per_row) * static_cast<size_t>(height);

        const int64_t start_ns = monotonicNowNs();
        const int64_t deadline_ns =
            ack_timeout_ms < 0
                ? -1
                : start_ns + static_cast<int64_t>(ack_timeout_ms) * 1000000LL;
        const int64_t deadline_ms =
            deadline_ns < 0
                ? -1
                : (ack_timeout_ms == 0 ? (start_ns / 1000000LL)
                                       : ((deadline_ns + 999999LL) / 1000000LL));

        for (;;) {
            if (!connected_ || fd_ < 0) return -ENOTCONN;

            int drain_rc = drainNonBlockingLocked();
            if (drain_rc < 0) {
                disconnectLocked(lock);
                return drain_rc;
            }
            if (!connected_ || fd_ < 0) return -ECONNRESET;
            if (surface_released_) return -EAGAIN;

            WindowPool &pool = windows_[window_id];
            if (pool.forgetting) {
                if (deadline_ns >= 0) {
                    const int64_t rem_ns = deadline_ns - monotonicNowNs();
                    if (rem_ns <= 0) return -ETIMEDOUT;
                    cv_.wait_for(lock, std::chrono::nanoseconds(rem_ns));
                } else {
                    cv_.wait(lock);
                }
                continue;
            }
            if (!pool.pacer_initialized) {
                pool.pacer.initFromEnv(/*default_fps=*/0u, /*read_file_now=*/false);
                pool.pacer_initialized = true;
            }

            const int64_t now_ns = monotonicNowNs();
            if (pool.pacer.shouldPollFile(now_ns)) {
                pool.pacer.markFilePolled(now_ns);
                const std::string fps_path = pool.pacer.target_fps_file;
                const uint64_t epoch = conn_epoch_;
                lock.unlock();
                uint32_t polled_fps = 0;
                const bool parsed = readTargetFpsFile(fps_path.c_str(), polled_fps);
                lock.lock();
                if (conn_epoch_ != epoch || !connected_ || fd_ < 0) return -ECONNRESET;
                auto it_after = windows_.find(window_id);
                if (it_after == windows_.end() || it_after->second.forgetting) continue;
                if (parsed) {
                    it_after->second.pacer.applyTargetFps(polled_fps);
                }
                continue;
            }

            const int64_t pace_deadline_ns = pool.pacer.peekDeadlineNs(now_ns);
            if (pace_deadline_ns > now_ns) {
                if (deadline_ns >= 0 && now_ns >= deadline_ns) return -ETIMEDOUT;
                const int64_t wake_ns =
                    (deadline_ns >= 0 && deadline_ns < pace_deadline_ns)
                        ? deadline_ns
                        : pace_deadline_ns;
                const int64_t wait_ns = wake_ns - now_ns;
                const uint64_t epoch = conn_epoch_;
                cv_.wait_for(lock, std::chrono::nanoseconds(wait_ns));
                if (conn_epoch_ != epoch || !connected_ || fd_ < 0) return -ECONNRESET;
                const int64_t after_ns = monotonicNowNs();
                if (deadline_ns >= 0 && after_ns >= deadline_ns && after_ns < pace_deadline_ns) {
                    if (surface_released_) return -EAGAIN;
                    auto it_after = windows_.find(window_id);
                    if (it_after != windows_.end() && !it_after->second.forgetting &&
                        it_after->second.pacer.peekDeadlineNs(after_ns) > after_ns) {
                        return -ETIMEDOUT;
                    }
                }
                continue;
            }
            if (pool.slots.empty()) {
                pool.slots.resize(slot_count_);
                for (uint32_t i = 0; i < slot_count_; ++i) {
                    pool.slots[i].index = i;
                }
            }

            int chosen = -1;
            if (frame_release_negotiated_) {
                for (uint32_t i = 0; i < slot_count_; ++i) {
                    const uint32_t idx = (pool.next_cursor + i) % slot_count_;
                    const Slot &s = pool.slots[idx];
                    if (s.state == SlotState::Free && s.backing &&
                        s.width == width && s.height == height &&
                        s.stride_pixels == stride_pixels &&
                        s.registered_generation == generation_) {
                        chosen = static_cast<int>(idx);
                        break;
                    }
                }
                if (chosen < 0) {
                    for (uint32_t i = 0; i < slot_count_; ++i) {
                        const uint32_t idx = (pool.next_cursor + i) % slot_count_;
                        const Slot &s = pool.slots[idx];
                        if (s.state == SlotState::Free && s.backing &&
                            s.width == width && s.height == height &&
                            s.stride_pixels == stride_pixels) {
                            chosen = static_cast<int>(idx);
                            break;
                        }
                    }
                }
            }
            if (chosen < 0) {
                for (uint32_t i = 0; i < slot_count_; ++i) {
                    const uint32_t idx = (pool.next_cursor + i) % slot_count_;
                    if (pool.slots[idx].state == SlotState::Free) {
                        chosen = static_cast<int>(idx);
                        break;
                    }
                }
            }

            if (chosen >= 0) {
                pool.next_cursor = (static_cast<uint32_t>(chosen) + 1u) % slot_count_;
                const uint32_t chosen_idx = static_cast<uint32_t>(chosen);
                Slot &slot_ref = pool.slots[chosen_idx];

                const bool need_alloc =
                    (!frame_release_negotiated_ || !slot_ref.backing ||
                     slot_ref.width != width || slot_ref.height != height ||
                     slot_ref.stride_pixels != stride_pixels);
                slot_ref.state = SlotState::Acquired;

                if (need_alloc) {
                    std::vector<std::shared_ptr<MacosShmBacking>> retired;
                    detachSlotBackingLocked(slot_ref, retired, /*keep_acquired=*/true);
                    retireBackingsLocked(retired, lock);

                    auto it_pool = windows_.find(window_id);
                    if (!connected_ || fd_ < 0 || surface_released_ ||
                        it_pool == windows_.end() || it_pool->second.forgetting ||
                        chosen_idx >= it_pool->second.slots.size()) {
                        if (it_pool != windows_.end() && chosen_idx < it_pool->second.slots.size()) {
                            it_pool->second.slots[chosen_idx].state = SlotState::Free;
                        }
                        cv_.notify_all();
                        if (!connected_ || fd_ < 0) return -ECONNRESET;
                        return surface_released_ ? -EAGAIN : -ECANCELED;
                    }
                    Slot &s = it_pool->second.slots[chosen_idx];
                    const int alloc_rc = allocateSlotBackingLocked(s, width, height, stride_pixels, image_bytes);
                    if (alloc_rc < 0) {
                        s.state = SlotState::Free;
                        cv_.notify_all();
                        return alloc_rc;
                    }
                    it_pool->second.force_full_frame = true;
                }

                auto it_pool = windows_.find(window_id);
                if (it_pool == windows_.end() || it_pool->second.forgetting ||
                    chosen_idx >= it_pool->second.slots.size()) {
                    if (it_pool != windows_.end() && chosen_idx < it_pool->second.slots.size()) {
                        it_pool->second.slots[chosen_idx].state = SlotState::Free;
                    }
                    cv_.notify_all();
                    return -ECANCELED;
                }
                Slot &s = it_pool->second.slots[chosen_idx];

                if (!frame_release_negotiated_ || s.registered_generation != generation_) {
                    const int reg_rc = registerSlotLocked(window_id, s, deadline_ms);
                    if (reg_rc < 0) {
                        s.state = SlotState::Free;
                        cv_.notify_all();
                        if (reg_rc != -EINVAL) disconnectLocked(lock);
                        return reg_rc;
                    }
                    it_pool->second.force_full_frame = true;
                }

                it_pool->second.pacer.commitPresent(monotonicNowNs());

                out_lease.window_id     = window_id;
                out_lease.slot_index    = s.index;
                out_lease.generation    = generation_;
                out_lease.width         = s.width;
                out_lease.height        = s.height;
                out_lease.stride_pixels = s.stride_pixels;
                out_lease.bytes_per_row = bytes_per_row;
                out_lease.buffer_cookie = s.backing->cookie;
                out_lease.data          = s.backing->data;
                out_lease.map_size      = s.backing->map_size;
                out_lease.image_bytes   = image_bytes;
                out_lease.fd            = s.backing->fd;
                out_lease.backing       = s.backing;
                return 0;
            }

            bool any_inflight = false;
            for (const auto &s : pool.slots) {
                if (s.state == SlotState::InFlight) {
                    any_inflight = true;
                    break;
                }
            }

            int wait_ms = -1;
            int64_t rem_ns = -1;
            if (deadline_ns >= 0) {
                rem_ns = deadline_ns - monotonicNowNs();
                if (rem_ns <= 0) return -ETIMEDOUT;
                const int64_t rem_ms = (rem_ns + 999999LL) / 1000000LL;
                wait_ms = static_cast<int>(std::min<int64_t>(rem_ms, INT_MAX));
            }

            if (any_inflight) {
                int pump_rc = pumpIncomingLocked(lock, wait_ms);
                if (pump_rc < 0) {
                    disconnectLocked(lock);
                    return pump_rc;
                }
            } else {
                if (deadline_ns < 0) {
                    cv_.wait(lock);
                } else {
                    cv_.wait_for(lock, std::chrono::nanoseconds(rem_ns));
                }
            }
        }
    }

    void cancelSlot(const MacosSlotLease &lease) noexcept {
        if (!lease.window_id || !lease.backing) return;
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = windows_.find(lease.window_id);
        if (it == windows_.end() || lease.slot_index >= it->second.slots.size()) return;
        Slot &s = it->second.slots[lease.slot_index];
        if (s.state == SlotState::Acquired && s.backing && s.backing->cookie == lease.buffer_cookie) {
            s.state = SlotState::Free;
            signalWakeLocked();
            cv_.notify_all();
        }
    }

    int presentSlot(const MacosSlotLease &lease,
                    const umeshu_dirty_rect *dirty_rects = nullptr,
                    uint32_t dirty_count = 0,
                    uint64_t *out_frame_digest = nullptr,
                    int send_timeout_ms = 3000) {
        if (!lease.valid() || !lease.window_id) return -EINVAL;

        std::unique_lock<std::mutex> lock(mutex_);
        if (!connected_ || fd_ < 0) {
            releaseAcquiredSlotIfMatchingLocked(lease);
            return -ENOTCONN;
        }

        int drain_rc = drainNonBlockingLocked();
        if (drain_rc < 0) {
            disconnectLocked(lock);
            return drain_rc;
        }
        if (!connected_ || fd_ < 0) return -ECONNRESET;

        auto it = windows_.find(lease.window_id);
        if (it == windows_.end() || lease.slot_index >= it->second.slots.size()) {
            return -EINVAL;
        }
        WindowPool &pool = it->second;
        Slot &s = pool.slots[lease.slot_index];
        if (s.state != SlotState::Acquired || !s.backing || s.backing->cookie != lease.buffer_cookie) {
            return -EINVAL;
        }

        if (surface_released_) {
            s.state = SlotState::Free;
            signalWakeLocked();
            cv_.notify_all();
            return -EAGAIN;
        }

        const int64_t deadline = send_timeout_ms < 0 ? -1 : nowMs() + send_timeout_ms;

        if (s.registered_generation != generation_) {
            const int reg_rc = registerSlotLocked(lease.window_id, s, deadline);
            if (reg_rc < 0) {
                s.state = SlotState::Free;
                signalWakeLocked();
                cv_.notify_all();
                if (reg_rc != -EINVAL) disconnectLocked(lock);
                return reg_rc;
            }
            pool.force_full_frame = true;
        }

        const uint64_t digest = ++next_frame_digest_;
        umeshu_frame_present_payload frame{};
        frame.window_id    = lease.window_id;
        frame.frame_digest = digest;
        frame.slot_index   = s.index;
        frame.generation   = generation_;
        frame.width        = s.width;
        frame.height       = s.height;
        frame.backend      = backend_;
        fillDirtyRects(frame, dirty_rects, dirty_count, pool.force_full_frame || !frame_release_negotiated_);

        const int send_rc = sendPacketLocked(UMESHU_MSG_FRAME_PRESENT, &frame, sizeof(frame), -1, deadline);
        if (send_rc < 0) {
            s.state = SlotState::Free;
            signalWakeLocked();
            cv_.notify_all();
            disconnectLocked(lock);
            return send_rc;
        }

        ++stats_.frames_sent;
        if (out_frame_digest) *out_frame_digest = digest;

        if (frame_release_negotiated_) {
            pool.force_full_frame = false;
            s.state = SlotState::InFlight;
            s.pending_frame_digest = digest;
            s.pending_generation = generation_;
            (void)drainNonBlockingLocked();
        } else {
            /* Legacy v2 host sends no frame-release ack: detach this backing immediately so
             * future frames allocate fresh unlinked shm instead of mutating a live mapping. */
            pool.force_full_frame = true;
            recordAckLocked(pool, digest, 0);
            std::vector<std::shared_ptr<MacosShmBacking>> retired;
            detachSlotBackingLocked(s, retired, /*keep_acquired=*/false);
            retireBackingsLocked(retired, lock);
        }

        signalWakeLocked();
        cv_.notify_all();
        return 0;
    }

    int submitRgba(uint64_t window_id, const uint8_t *rgba, uint32_t width, uint32_t height,
                   uint32_t src_stride_bytes,
                   const umeshu_dirty_rect *dirty_rects = nullptr, uint32_t dirty_count = 0,
                   uint64_t *out_frame_digest = nullptr, int ack_timeout_ms = 5000) {
        if (!rgba || !width || !height || src_stride_bytes < width * 4u) return -EINVAL;
        MacosSlotLease lease{};
        int rc = acquireSlot(window_id, width, height, lease, ack_timeout_ms);
        if (rc < 0) return rc;

        const size_t copy_bytes = static_cast<size_t>(width) * 4u;
        auto *dst = static_cast<uint8_t *>(lease.data);
        if (src_stride_bytes == lease.bytes_per_row) {
            std::memcpy(dst, rgba, lease.image_bytes);
        } else {
            for (uint32_t y = 0; y < height; ++y) {
                std::memcpy(dst + static_cast<size_t>(y) * lease.bytes_per_row,
                            rgba + static_cast<size_t>(y) * src_stride_bytes,
                            copy_bytes);
            }
        }
        return presentSlot(lease, dirty_rects, dirty_count, out_frame_digest, ack_timeout_ms);
    }

    int waitFrameAck(uint64_t window_id, uint64_t frame_digest, int timeout_ms = 5000,
                     int32_t *out_status_code = nullptr) {
        if (!window_id || !frame_digest) return -EINVAL;
        std::unique_lock<std::mutex> lock(mutex_);
        const int64_t deadline = timeout_ms < 0 ? -1 : nowMs() + timeout_ms;

        for (;;) {
            if (connected_ && fd_ >= 0) {
                int drain_rc = drainNonBlockingLocked();
                if (drain_rc < 0) {
                    disconnectLocked(lock);
                    return drain_rc;
                }
            }

            const AckQuery q = queryFrameAckLocked(window_id, frame_digest, out_status_code);
            if (q == AckQuery::Acked) return 0;
            if (!connected_ || fd_ < 0) return -ECONNRESET;
            if (q == AckQuery::Unknown) return -ENOENT;

            int wait_ms = -1;
            if (deadline >= 0) {
                const int64_t rem = deadline - nowMs();
                if (rem <= 0) return -ETIMEDOUT;
                wait_ms = static_cast<int>(std::min<int64_t>(rem, INT_MAX));
            }
            int pump_rc = pumpIncomingLocked(lock, wait_ms);
            if (pump_rc < 0) {
                disconnectLocked(lock);
                return pump_rc;
            }
        }
    }

    int pollAcks(int timeout_ms = 0) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!connected_ || fd_ < 0) return -ENOTCONN;
        int rc = (timeout_ms == 0) ? drainNonBlockingLocked() : pumpIncomingLocked(lock, timeout_ms);
        if (rc < 0) disconnectLocked(lock);
        return rc;
    }

    int sendProducerSwitch(uint64_t window_id, uint32_t target_producer, int timeout_ms = 1000) {
        if (!window_id) return -EINVAL;
        std::unique_lock<std::mutex> lock(mutex_);
        if (!connected_ || fd_ < 0) return -ENOTCONN;
        umeshu_producer_switch_payload sw{};
        sw.window_id = window_id;
        sw.surface_generation = generation_;
        sw.target_producer = target_producer;
        sw.flags = 0;
        sw.reserved = 0;
        const int64_t deadline = timeout_ms < 0 ? -1 : nowMs() + timeout_ms;
        int rc = sendPacketLocked(UMESHU_MSG_PRODUCER_SWITCH, &sw, sizeof(sw), -1, deadline);
        if (rc < 0) disconnectLocked(lock);
        return rc;
    }

    /* Drain both Acquired (in-flight GPU) and InFlight (awaiting host ack) slots for `window_id`,
     * then detach its slot pool. Any lease or GPU buffer still holding a MacosShmBacking ref keeps
     * its memory mapped safely even if `drain_timeout_ms` expires. */
    void forgetWindow(uint64_t window_id, int drain_timeout_ms = 500) {
        if (!window_id) return;
        std::unique_lock<std::mutex> lock(mutex_);
        auto it = windows_.find(window_id);
        if (it == windows_.end()) return;
        it->second.forgetting = true;
        cv_.notify_all();

        const int64_t deadline = nowMs() + std::max(0, drain_timeout_ms);
        while (connected_ && fd_ >= 0) {
            int drain_rc = drainNonBlockingLocked();
            if (drain_rc < 0) {
                disconnectLocked(lock);
                break;
            }
            it = windows_.find(window_id);
            if (it == windows_.end()) return;

            bool any_inflight = false;
            bool any_acquired = false;
            for (const auto &s : it->second.slots) {
                if (s.state == SlotState::InFlight) any_inflight = true;
                else if (s.state == SlotState::Acquired) any_acquired = true;
            }
            if (!any_inflight && !any_acquired) break;

            const int64_t rem = deadline - nowMs();
            if (rem <= 0) break;
            const int wait_ms = static_cast<int>(std::min<int64_t>(rem, INT_MAX));
            if (any_inflight) {
                if (pumpIncomingLocked(lock, wait_ms) < 0) {
                    disconnectLocked(lock);
                    break;
                }
            } else {
                cv_.wait_for(lock, std::chrono::milliseconds(wait_ms));
            }
        }

        it = windows_.find(window_id);
        if (it == windows_.end()) return;
        auto pool = std::move(it->second);
        windows_.erase(it);
        if (polling_) signalWakeLocked();
        cv_.notify_all();

        std::vector<std::shared_ptr<MacosShmBacking>> retired;
        retired.reserve(pool.slots.size());
        for (auto &s : pool.slots) {
            detachSlotBackingLocked(s, retired, /*keep_acquired=*/false);
        }
        retireBackingsLocked(retired, lock);
    }

private:
    enum class SlotState : uint8_t {
        Free = 0,
        Acquired = 1,
        InFlight = 2,
    };

    enum class AckQuery : uint8_t {
        Pending = 0,
        Acked = 1,
        Unknown = 2,
    };

    struct Slot {
        uint32_t  index = 0;
        SlotState state = SlotState::Free;
        uint32_t  width = 0;
        uint32_t  height = 0;
        uint32_t  stride_pixels = 0;
        uint32_t  registered_generation = 0;
        uint64_t  pending_frame_digest = 0;
        uint32_t  pending_generation = 0;
        std::shared_ptr<MacosShmBacking> backing;
    };

    struct WindowPool {
        std::vector<Slot> slots;
        uint32_t next_cursor = 0;
        bool     force_full_frame = true;
        bool     forgetting = false;
        uint64_t last_acked_frame = 0;
        int32_t  last_acked_status = 0;
        std::array<std::pair<uint64_t, int32_t>, 16> ack_history{};
        uint32_t ack_history_pos = 0;
        FramePacer pacer;
        bool pacer_initialized = false;
    };

    struct PacketReader {
        umeshu_packet_header header{};
        unsigned char payload[sizeof(umeshu_frame_present_payload)]{};
        size_t used = 0;
    };

    static int64_t nowMs() noexcept {
        return monotonicNowNs() / 1000000LL;
    }

    static uint32_t alignUpU32(uint32_t v, uint32_t align) noexcept {
        return (v + align - 1u) & ~(align - 1u);
    }

    static size_t alignUpSize(size_t v, size_t align) noexcept {
        return (v + align - 1u) & ~(align - 1u);
    }

    static size_t pageSize() noexcept {
        const long p = ::sysconf(_SC_PAGESIZE);
        return (p > 0) ? static_cast<size_t>(p) : 16384u;
    }

    static int configureSocketFd(int fd) noexcept {
        if (::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) return -1;
        if (::fcntl(fd, F_SETFL, O_NONBLOCK) < 0) return -1;
#ifdef SO_NOSIGPIPE
        int one = 1;
        (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        return 0;
    }

    static int openUnixSocket(const char *path) noexcept {
        struct sockaddr_un addr{};
        if (std::strlen(path) >= sizeof(addr.sun_path)) return -ENAMETOOLONG;
        addr.sun_family = AF_UNIX;
        std::strcpy(addr.sun_path, path);

        int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -errno;
        if (configureSocketFd(fd) < 0) {
            const int err = errno;
            ::close(fd);
            return err ? -err : -EIO;
        }
        if (::connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0) {
            const int err = errno;
            ::close(fd);
            return err ? -err : -ECONNREFUSED;
        }
        return fd;
    }

    int connectFdImpl(int connected_fd, bool request_frame_release, int64_t deadline, bool *out_got_ack) {
        if (out_got_ack) *out_got_ack = false;
        if (connected_fd < 0) return -EBADF;
        if (configureSocketFd(connected_fd) < 0) {
            const int err = errno;
            ::close(connected_fd);
            return err ? -err : -EIO;
        }

        std::unique_lock<std::mutex> lock(mutex_);
        disconnectLocked(lock);

        if (!ensureWakePipeLocked()) {
            ::close(connected_fd);
            return -EMFILE;
        }

        fd_ = connected_fd;
        reader_ = {};
        handshake_ack_ = {};
        generation_ = 0;
        have_handshake_ack_ = false;
        have_surface_delivered_ = false;
        surface_released_ = false;
        frame_release_negotiated_ = false;

        umeshu_handshake_payload hello{};
        hello.pid = static_cast<uint32_t>(::getpid());
        hello.client_role = static_cast<uint32_t>(UMESHU_ROLE_VULKAN_WSI) |
                            (request_frame_release ? UMESHU_ROLE_FLAG_FRAME_RELEASE : 0u);

        int rc = sendPacketLocked(UMESHU_MSG_HANDSHAKE, &hello, sizeof(hello), -1, deadline);
        if (rc < 0) {
            disconnectLocked(lock);
            return rc;
        }

        while (!have_handshake_ack_ || !have_surface_delivered_) {
            const int64_t rem = deadline - nowMs();
            if (rem <= 0) {
                disconnectLocked(lock);
                return -ETIMEDOUT;
            }
            rc = pumpIncomingLocked(lock, static_cast<int>(std::min<int64_t>(rem, INT_MAX)));
            if (have_handshake_ack_ && out_got_ack) *out_got_ack = true;
            if (rc < 0) {
                disconnectLocked(lock);
                return rc;
            }
            if (fd_ < 0) return -ECONNRESET;
        }

        if (out_got_ack) *out_got_ack = true;
        frame_release_negotiated_ =
            request_frame_release &&
            ((handshake_ack_.feature_flags & UMESHU_FEATURE_FRAME_RELEASE) != 0);
        connected_ = true;
        return 0;
    }

    static size_t expectedPayloadSize(uint16_t kind) noexcept {
        switch (kind) {
        case UMESHU_MSG_HANDSHAKE:         return sizeof(umeshu_handshake_payload);
        case UMESHU_MSG_HANDSHAKE_ACK:     return sizeof(umeshu_handshake_ack_payload);
        case UMESHU_MSG_BUFFER_REGISTER:   return sizeof(umeshu_buffer_register_payload);
        case UMESHU_MSG_FRAME_PRESENT:     return sizeof(umeshu_frame_present_payload);
        case UMESHU_MSG_WINDOW_GEOMETRY:   return sizeof(umeshu_window_geometry_payload);
        case UMESHU_MSG_INPUT_EVENT:       return sizeof(umeshu_input_event_payload);
        case UMESHU_MSG_INPUT_ACTIVITY:    return sizeof(umeshu_input_activity_payload);
        case UMESHU_MSG_LIFECYCLE_CMD:     return sizeof(umeshu_lifecycle_cmd_payload);
        case UMESHU_MSG_PERF_REPORT:       return sizeof(umeshu_perf_report_payload);
        case UMESHU_MSG_SURFACE_DELIVERED: return sizeof(umeshu_surface_delivered_payload);
        case UMESHU_MSG_SURFACE_RELEASE:   return sizeof(umeshu_surface_release_payload);
        case UMESHU_MSG_SURFACE_ACK:       return sizeof(umeshu_surface_ack_payload);
        case UMESHU_MSG_PRODUCER_SWITCH:   return sizeof(umeshu_producer_switch_payload);
        default:                           return 0;
        }
    }

    static void fillDirtyRects(umeshu_frame_present_payload &frame,
                               const umeshu_dirty_rect *rects,
                               uint32_t count,
                               bool force_full) noexcept {
        if (force_full || !rects || count == 0) {
            frame.dirty_count = 0;
            return;
        }
        if (count <= UMESHU_MAX_DIRTY_RECTS) {
            uint32_t valid = 0;
            for (uint32_t i = 0; i < count; ++i) {
                const umeshu_dirty_rect &r = rects[i];
                if (!r.width || !r.height || r.x >= frame.width || r.y >= frame.height ||
                    r.width > frame.width - r.x || r.height > frame.height - r.y) {
                    frame.dirty_count = 0;
                    return;
                }
                frame.dirty_rects[valid++] = r;
            }
            frame.dirty_count = valid;
            return;
        }
        uint32_t min_x = frame.width, min_y = frame.height, max_x = 0, max_y = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const umeshu_dirty_rect &r = rects[i];
            if (!r.width || !r.height || r.x >= frame.width || r.y >= frame.height ||
                r.width > frame.width - r.x || r.height > frame.height - r.y) {
                frame.dirty_count = 0;
                return;
            }
            min_x = std::min(min_x, r.x);
            min_y = std::min(min_y, r.y);
            max_x = std::max(max_x, r.x + r.width);
            max_y = std::max(max_y, r.y + r.height);
        }
        frame.dirty_rects[0] = {min_x, min_y, max_x - min_x, max_y - min_y};
        frame.dirty_count = 1;
    }

    static int createSharedMemoryFd(size_t map_size) noexcept {
        static std::atomic<uint32_t> shm_seq{0};
        const uint32_t pid_part = static_cast<uint32_t>(::getpid()) & 0xFFFFu;
        const uint32_t seq_part = shm_seq.fetch_add(1u, std::memory_order_relaxed) & 0xFFFFFFu;

        char shm_name[32];
        std::snprintf(shm_name, sizeof(shm_name), "/umsh_%x_%x", pid_part, seq_part);
        int fd = ::shm_open(shm_name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) {
            (void)::shm_unlink(shm_name);
            struct stat st{};
            if (::fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 &&
                ::ftruncate(fd, static_cast<off_t>(map_size)) == 0 &&
                ::fstat(fd, &st) == 0 &&
                st.st_size >= static_cast<off_t>(map_size)) {
                return fd;
            }
            ::close(fd);
        }

        const char *tmpdir = std::getenv("TMPDIR");
        if (!tmpdir || tmpdir[0] == '\0') tmpdir = "/tmp";
        std::string tmpl(tmpdir);
        while (tmpl.size() > 1 && tmpl.back() == '/') tmpl.pop_back();
        tmpl += "/umeshu-frame.XXXXXX";
        std::vector<char> path_buf(tmpl.begin(), tmpl.end());
        path_buf.push_back('\0');

        fd = ::mkstemp(path_buf.data());
        if (fd < 0) return -1;
        (void)::unlink(path_buf.data());
        if (::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
            ::ftruncate(fd, static_cast<off_t>(map_size)) < 0) {
            const int saved = errno;
            ::close(fd);
            errno = saved;
            return -1;
        }
        return fd;
    }

    bool ensureWakePipeLocked() noexcept {
        if (wake_pipe_[0] >= 0 && wake_pipe_[1] >= 0) return true;
        if (::pipe(wake_pipe_) != 0) {
            wake_pipe_[0] = wake_pipe_[1] = -1;
            return false;
        }
        for (int pfd : wake_pipe_) {
            if (::fcntl(pfd, F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(pfd, F_SETFL, O_NONBLOCK) < 0) {
                closeWakePipeLocked();
                return false;
            }
        }
        return true;
    }

    void closeWakePipeLocked() noexcept {
        for (int &pfd : wake_pipe_) {
            if (pfd >= 0) {
                ::close(pfd);
                pfd = -1;
            }
        }
    }

    void signalWakeLocked() noexcept {
        if (wake_pipe_[1] >= 0) {
            const char b = '!';
            // A full pipe is already readable. Retry only interrupted writes.
            while (::write(wake_pipe_[1], &b, 1) < 0 && errno == EINTR) {}
        }
    }

    void drainWakePipeLocked() noexcept {
        if (wake_pipe_[0] < 0) return;
        char buf[64];
        while (::read(wake_pipe_[0], buf, sizeof(buf)) > 0) {}
    }

    int allocateSlotBackingLocked(Slot &s, uint32_t width, uint32_t height,
                                  uint32_t stride_pixels, size_t image_bytes) noexcept {
        const size_t map_size = alignUpSize(image_bytes, pageSize());
        int fd = createSharedMemoryFd(map_size);
        if (fd < 0) {
            const int err = errno;
            return err ? -err : -ENOMEM;
        }

        void *ptr = ::mmap(nullptr, map_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (ptr == MAP_FAILED) {
            const int err = errno;
            ::close(fd);
            return err ? -err : -ENOMEM;
        }

        const uint64_t cookie = ++next_buffer_cookie_;
        try {
            s.backing = std::make_shared<MacosShmBacking>(ptr, map_size, fd, cookie);
        } catch (...) {
            ::munmap(ptr, map_size);
            ::close(fd);
            return -ENOMEM;
        }

        s.width = width;
        s.height = height;
        s.stride_pixels = stride_pixels;
        s.registered_generation = 0;
        s.pending_frame_digest = 0;
        s.pending_generation = 0;
        return 0;
    }

    void detachSlotBackingLocked(Slot &s,
                                 std::vector<std::shared_ptr<MacosShmBacking>> &out_retired,
                                 bool keep_acquired) {
        if (s.backing) {
            out_retired.push_back(std::move(s.backing));
        }
        s.width = 0;
        s.height = 0;
        s.stride_pixels = 0;
        s.registered_generation = 0;
        s.pending_frame_digest = 0;
        s.pending_generation = 0;
        if (!keep_acquired) s.state = SlotState::Free;
    }

    void retireBackingsLocked(std::vector<std::shared_ptr<MacosShmBacking>> &retired,
                              std::unique_lock<std::mutex> &lock) {
        if (retired.empty()) return;
        BufferReleaseCallback cb = release_cb_;
        for (auto &b : retired) {
            if (b) b->retired.store(true, std::memory_order_release);
        }
        lock.unlock();
        if (cb) {
            for (auto &b : retired) {
                if (b) cb(b->cookie, b->data, b->map_size);
            }
        }
        retired.clear();
        lock.lock();
    }

    void releaseAcquiredSlotIfMatchingLocked(const MacosSlotLease &lease) noexcept {
        auto it = windows_.find(lease.window_id);
        if (it == windows_.end() || lease.slot_index >= it->second.slots.size()) return;
        Slot &s = it->second.slots[lease.slot_index];
        if (s.state == SlotState::Acquired && s.backing && s.backing->cookie == lease.buffer_cookie) {
            s.state = SlotState::Free;
        }
    }

    int registerSlotLocked(uint64_t window_id, Slot &s, int64_t deadline) noexcept {
        if (!s.backing || s.backing->fd < 0 || !s.backing->data) return -EINVAL;
        umeshu_buffer_register_payload reg{};
        reg.window_id     = window_id;
        reg.slot_index    = s.index;
        reg.generation    = generation_;
        reg.width         = s.width;
        reg.height        = s.height;
        reg.stride_pixels = s.stride_pixels;
        reg.ahb_format    = kMacosShmFormatRgba8888;

        const int rc = sendPacketLocked(UMESHU_MSG_BUFFER_REGISTER, &reg, sizeof(reg), s.backing->fd, deadline);
        if (rc < 0) return rc;
        s.registered_generation = generation_;
        ++stats_.buffer_registrations;
        return 0;
    }

    static int waitFdReady(int fd, short events, int64_t deadline) noexcept {
        struct pollfd p{fd, events, 0};
        for (;;) {
            int timeout = -1;
            if (deadline >= 0) {
                const int64_t left = deadline - nowMs();
                timeout = left <= 0 ? 0 : (left > INT_MAX ? INT_MAX : static_cast<int>(left));
            }
            const int rc = ::poll(&p, 1, timeout);
            if (rc >= 0) return (p.revents & POLLNVAL) ? -EBADF : rc;
            if (errno != EINTR) return -errno;
        }
    }

    int sendPacketLocked(uint16_t kind, const void *payload, size_t payload_size,
                         int attached_fd, int64_t deadline) noexcept {
        if (fd_ < 0) return -ENOTCONN;
        if (!payload || payload_size != expectedPayloadSize(kind)) return -EINVAL;

        umeshu_packet_header hdr{};
        hdr.magic        = UMESHU_PROTOCOL_MAGIC;
        hdr.version      = UMESHU_PROTOCOL_VERSION;
        hdr.kind         = kind;
        hdr.attached_fds = attached_fd >= 0 ? 1u : 0u;
        hdr.payload_len  = static_cast<uint32_t>(payload_size);

        unsigned char packet[sizeof(hdr) + sizeof(umeshu_frame_present_payload)];
        std::memcpy(packet, &hdr, sizeof(hdr));
        std::memcpy(packet + sizeof(hdr), payload, payload_size);
        const size_t total = sizeof(hdr) + payload_size;

        size_t sent = 0;
        bool fd_sent = (attached_fd < 0);
        int send_flags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
        send_flags |= MSG_NOSIGNAL;
#endif

        while (sent < total) {
            struct iovec iov{};
            iov.iov_base = packet + sent;
            iov.iov_len  = total - sent;

            struct msghdr msg{};
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;

            union {
                struct cmsghdr align;
                char bytes[CMSG_SPACE(sizeof(int))];
            } ctrl{};

            if (!fd_sent) {
                msg.msg_control = ctrl.bytes;
                msg.msg_controllen = sizeof(ctrl.bytes);
                struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
                cmsg->cmsg_level = SOL_SOCKET;
                cmsg->cmsg_type  = SCM_RIGHTS;
                cmsg->cmsg_len   = CMSG_LEN(sizeof(int));
                std::memcpy(CMSG_DATA(cmsg), &attached_fd, sizeof(int));
            }

            const ssize_t n = ::sendmsg(fd_, &msg, send_flags);
            if (n > 0) {
                sent += static_cast<size_t>(n);
                fd_sent = true;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            int rc = (n == 0) ? -EPIPE : -errno;
            if (rc == -EAGAIN || rc == -EWOULDBLOCK) {
                const int w = waitFdReady(fd_, POLLOUT, deadline);
                if (w > 0) continue;
                rc = (w == 0) ? -ETIMEDOUT : w;
            }
            ::shutdown(fd_, SHUT_RDWR);
            return rc;
        }
        return 0;
    }

    int drainNonBlockingLocked(bool *out_handled = nullptr) noexcept {
        if (out_handled) *out_handled = false;
        if (fd_ < 0) return -ENOTCONN;
        bool wake_poller = polling_;
        for (;;) {
            const int rc = receiveStepLocked();
            if (rc == 0) return 0;
            if (rc < 0) return rc;
            handlePacketLocked();
            // A concurrent reader can consume the awaited receipt between
            // the poller's unlock and poll(). The condition variable only
            // wakes other readers waiting for that poller.
            if (wake_poller) {
                signalWakeLocked();
                wake_poller = false;
            }
            if (out_handled) *out_handled = true;
        }
    }

    int pumpIncomingLocked(std::unique_lock<std::mutex> &lock, int timeout_ms) noexcept {
        if (fd_ < 0) return -ENOTCONN;

        bool handled = false;
        int rc = drainNonBlockingLocked(&handled);
        if (rc < 0 || handled) return rc;

        const uint64_t epoch = conn_epoch_;
        if (polling_) {
            if (timeout_ms < 0) {
                cv_.wait(lock);
            } else if (timeout_ms > 0) {
                cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms));
            }
            return (conn_epoch_ == epoch && fd_ >= 0) ? drainNonBlockingLocked() : -ECONNRESET;
        }

        const int sfd = fd_;
        const int wfd = wake_pipe_[0];
        polling_ = true;
        lock.unlock();

        struct pollfd pfds[2] = {
            {sfd, POLLIN, 0},
            {wfd, POLLIN, 0},
        };
        const nfds_t nfds = (wfd >= 0) ? 2u : 1u;
        int prc = 0;
        do {
            prc = ::poll(pfds, nfds, timeout_ms);
        } while (prc < 0 && errno == EINTR);
        const int saved_errno = errno;

        lock.lock();
        polling_ = false;
        drainWakePipeLocked();
        cv_.notify_all();

        if (conn_epoch_ != epoch || fd_ < 0 || fd_ != sfd) return -ECONNRESET;
        if (prc < 0) return -saved_errno;
        if (prc == 0) return 0;
        if (pfds[0].revents & (POLLERR | POLLNVAL)) return -ECONNRESET;
        if (pfds[0].revents & (POLLIN | POLLHUP)) {
            return drainNonBlockingLocked();
        }
        return 0;
    }

    int receiveStepLocked() noexcept {
        const size_t h_size = sizeof(reader_.header);
        for (;;) {
            unsigned char *dst = nullptr;
            size_t left = 0;
            if (reader_.used < h_size) {
                dst = reinterpret_cast<unsigned char *>(&reader_.header) + reader_.used;
                left = h_size - reader_.used;
            } else {
                const size_t p_size = expectedPayloadSize(reader_.header.kind);
                if (reader_.header.magic != UMESHU_PROTOCOL_MAGIC ||
                    reader_.header.version != UMESHU_PROTOCOL_VERSION ||
                    reader_.header.attached_fds != 0 ||
                    p_size == 0 || p_size > sizeof(reader_.payload) ||
                    reader_.header.payload_len != p_size) {
                    return -EPROTO;
                }
                left = h_size + p_size - reader_.used;
                if (left == 0) {
                    reader_.used = 0;
                    return 1;
                }
                dst = reader_.payload + (reader_.used - h_size);
            }

            union {
                struct cmsghdr align;
#ifdef __APPLE__
                char bytes[16384];
#else
                char bytes[CMSG_SPACE(sizeof(int) * 4)];
#endif
            } ctrl{};

            struct iovec iov{dst, left};
            struct msghdr msg{};
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = ctrl.bytes;
            msg.msg_controllen = sizeof(ctrl.bytes);

            int flags = MSG_DONTWAIT;
#ifdef MSG_CMSG_CLOEXEC
            flags |= MSG_CMSG_CLOEXEC;
#endif
            const ssize_t n = ::recvmsg(fd_, &msg, flags);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
                return -errno;
            }
            if (n == 0) return -ECONNRESET;

            bool unexpected_fds = (msg.msg_flags & MSG_CTRUNC) != 0;
            for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
                if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
                const unsigned char *data = CMSG_DATA(c);
                const unsigned char *end = reinterpret_cast<unsigned char *>(msg.msg_control) + msg.msg_controllen;
                if (data <= end && c->cmsg_len >= CMSG_LEN(0)) {
                    size_t sz = std::min<size_t>(c->cmsg_len - CMSG_LEN(0), static_cast<size_t>(end - data));
                    for (size_t i = 0; i + sizeof(int) <= sz; i += sizeof(int)) {
                        int rfd = -1;
                        std::memcpy(&rfd, data + i, sizeof(rfd));
                        if (rfd >= 0) ::close(rfd);
                        unexpected_fds = true;
                    }
                }
            }
            if (unexpected_fds) return -EPROTO;

            reader_.used += static_cast<size_t>(n);
        }
    }

    static void recordAckLocked(WindowPool &pool, uint64_t frame_number, int32_t status) noexcept {
        pool.ack_history[pool.ack_history_pos % pool.ack_history.size()] = {frame_number, status};
        ++pool.ack_history_pos;
        if (frame_number >= pool.last_acked_frame) {
            pool.last_acked_frame = frame_number;
            pool.last_acked_status = status;
        }
    }

    void handlePacketLocked() noexcept {
        switch (reader_.header.kind) {
        case UMESHU_MSG_HANDSHAKE_ACK: {
            std::memcpy(&handshake_ack_, reader_.payload, sizeof(handshake_ack_));
            have_handshake_ack_ = true;
            cv_.notify_all();
            break;
        }
        case UMESHU_MSG_SURFACE_DELIVERED: {
            umeshu_surface_delivered_payload d{};
            std::memcpy(&d, reader_.payload, sizeof(d));
            if (d.surface_generation != 0 && d.surface_generation >= generation_) {
                const bool changed = have_surface_delivered_ && (d.surface_generation != generation_);
                generation_ = d.surface_generation;
                have_surface_delivered_ = true;
                surface_released_ = false;
                if (changed) {
                    ++stats_.generation_changes;
                    for (auto &kv : windows_) {
                        kv.second.force_full_frame = true;
                        for (auto &s : kv.second.slots) {
                            if (s.state == SlotState::InFlight && s.pending_generation < generation_) {
                                if (s.pending_frame_digest) {
                                    recordAckLocked(kv.second, s.pending_frame_digest, -ESTALE);
                                }
                                s.state = SlotState::Free;
                                s.pending_frame_digest = 0;
                            }
                        }
                    }
                }
                cv_.notify_all();
            }
            break;
        }
        case UMESHU_MSG_SURFACE_RELEASE: {
            umeshu_surface_release_payload rel{};
            std::memcpy(&rel, reader_.payload, sizeof(rel));
            if (!rel.surface_generation || rel.surface_generation == generation_) {
                surface_released_ = true;
                for (auto &kv : windows_) {
                    kv.second.force_full_frame = true;
                    for (auto &s : kv.second.slots) {
                        if (s.state == SlotState::InFlight &&
                            (!rel.surface_generation || s.pending_generation == rel.surface_generation)) {
                            if (s.pending_frame_digest) {
                                recordAckLocked(kv.second, s.pending_frame_digest, -ECANCELED);
                            }
                            s.state = SlotState::Free;
                            s.pending_frame_digest = 0;
                        }
                    }
                }
                cv_.notify_all();
            }
            break;
        }
        case UMESHU_MSG_SURFACE_ACK: {
            umeshu_surface_ack_payload ack{};
            std::memcpy(&ack, reader_.payload, sizeof(ack));
            if (ack.state == UMESHU_SURFACE_ACK_FRAME_PRESENTED ||
                ack.state == UMESHU_SURFACE_ACK_FAILED ||
                ack.state == UMESHU_SURFACE_ACK_RELEASED) {
                auto it = windows_.find(ack.window_id);
                if (it == windows_.end()) {
                    it = windows_.find(normalizeFallbackWindowId(ack.window_id));
                }
                if (it != windows_.end()) {
                    WindowPool &pool = it->second;
                    bool matched = false;
                    for (auto &s : pool.slots) {
                        if (s.state == SlotState::InFlight &&
                            s.pending_generation == ack.surface_generation &&
                            ack.frame_number != 0 &&
                            s.pending_frame_digest == ack.frame_number) {
                            s.state = SlotState::Free;
                            s.pending_frame_digest = 0;
                            matched = true;
                            break;
                        }
                    }
                    if (matched) {
                        int32_t status = ack.status_code;
                        if (status == 0 && ack.state == UMESHU_SURFACE_ACK_FAILED) {
                            status = -EIO;
                        }
                        ++stats_.acks_received;
                        stats_.last_ack_status = status;
                        recordAckLocked(pool, ack.frame_number, status);
                        if (status != 0) {
                            ++stats_.ack_failures;
                            pool.force_full_frame = true;
                        }
                        cv_.notify_all();
                    }
                }
            }
            break;
        }
        case UMESHU_MSG_LIFECYCLE_CMD:
        case UMESHU_MSG_INPUT_EVENT:
        case UMESHU_MSG_INPUT_ACTIVITY:
        case UMESHU_MSG_PRODUCER_SWITCH:
        default:
            break;
        }
    }

    AckQuery queryFrameAckLocked(uint64_t window_id, uint64_t frame_digest,
                                 int32_t *out_status_code) const noexcept {
        auto it = windows_.find(window_id);
        if (it == windows_.end()) return AckQuery::Unknown;
        const WindowPool &pool = it->second;
        for (const auto &s : pool.slots) {
            if (s.state == SlotState::InFlight && s.pending_frame_digest == frame_digest) {
                return AckQuery::Pending;
            }
        }
        for (const auto &entry : pool.ack_history) {
            if (entry.first == frame_digest) {
                if (out_status_code) *out_status_code = entry.second;
                return AckQuery::Acked;
            }
        }
        if (pool.last_acked_frame != 0 && frame_digest <= pool.last_acked_frame) {
            if (out_status_code) *out_status_code = pool.last_acked_status;
            return AckQuery::Acked;
        }
        return AckQuery::Unknown;
    }

    void disconnectLocked(std::unique_lock<std::mutex> &lock) {
        ++conn_epoch_;
        connected_ = false;
        frame_release_negotiated_ = false;
        signalWakeLocked();
        while (polling_) {
            cv_.wait(lock);
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        reader_ = {};
        generation_ = 0;
        have_handshake_ack_ = false;
        have_surface_delivered_ = false;
        surface_released_ = false;

        auto windows = std::move(windows_);
        windows_.clear();
        cv_.notify_all();

        std::vector<std::shared_ptr<MacosShmBacking>> retired;
        for (auto &kv : windows) {
            for (auto &s : kv.second.slots) {
                detachSlotBackingLocked(s, retired, /*keep_acquired=*/false);
            }
        }
        retireBackingsLocked(retired, lock);
    }

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    uint32_t slot_count_ = kMacosDefaultSlotCount;
    uint32_t backend_ = UMESHU_BACKEND_VULKAN_SWAPCHAIN;

    int fd_ = -1;
    int wake_pipe_[2] = {-1, -1};
    bool connected_ = false;
    bool polling_ = false;
    bool have_handshake_ack_ = false;
    bool have_surface_delivered_ = false;
    bool surface_released_ = false;
    bool frame_release_negotiated_ = false;

    uint64_t conn_epoch_ = 0;
    umeshu_handshake_ack_payload handshake_ack_{};
    uint32_t generation_ = 0;
    uint64_t next_frame_digest_ = 0;
    uint64_t next_buffer_cookie_ = 0;
    PacketReader reader_{};

    std::unordered_map<uint64_t, WindowPool> windows_;
    BufferReleaseCallback release_cb_;
    MacosFrameSenderStats stats_{};
};

} // namespace umeshu_display
