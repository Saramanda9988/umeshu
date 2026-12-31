#pragma once

#include "macos_frame_sender.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace umeshu_display::macos_host {

constexpr uint32_t kMaxDimension = kMacosMaxDimension;

struct SurfaceBinding {
    void *hwnd = nullptr;
    void *root_hwnd = nullptr;
    std::shared_ptr<void> driver_surface;
    bool wine_managed = false;
    bool host_eligible = false;
};

struct RuntimeHooks {
    using HostActiveFn = int (*)();
    using SurfaceHwndFn = void *(*)(const void *metal_layer, void **out_root_hwnd);
    using SurfaceAcquireFn = void *(*)(const void *metal_layer, void **out_hwnd, void **out_root_hwnd);
    using SurfaceReleaseFn = void (*)(void *surface_handle);
    using SurfaceExtentFn = int (*)(void *surface_handle, uint32_t *out_width, uint32_t *out_height);
    using WindowIdFn = uint64_t (*)(void *hwnd);
    using TestConnectFn = int (*)(const char *path);

    bool override_active = false;
    HostActiveFn host_active = nullptr;
    SurfaceHwndFn surface_hwnd = nullptr;
    SurfaceAcquireFn surface_acquire = nullptr;
    SurfaceReleaseFn surface_release = nullptr;
    SurfaceExtentFn surface_sync_extent = nullptr;
    SurfaceExtentFn surface_get_extent = nullptr;
    WindowIdFn window_id = nullptr;
    TestConnectFn test_connect = nullptr;
};

inline std::mutex &hooks_mutex() {
    static std::mutex m;
    return m;
}

inline std::atomic<bool> &test_hooks_override_flag() {
    static std::atomic<bool> flag{false};
    return flag;
}

inline RuntimeHooks &hooks_storage() {
    static RuntimeHooks h;
    return h;
}

inline void set_test_hooks(const RuntimeHooks *hooks) {
    std::lock_guard<std::mutex> lock(hooks_mutex());
    if (hooks) {
        hooks_storage() = *hooks;
        hooks_storage().override_active = true;
        test_hooks_override_flag().store(true, std::memory_order_release);
    } else {
        hooks_storage() = {};
        test_hooks_override_flag().store(false, std::memory_order_release);
    }
}

namespace detail {

inline void *lookup_symbol_with_handle(void *winemac_handle, const char *symbol) noexcept {
    if (void *sym = dlsym(RTLD_DEFAULT, symbol)) return sym;
    return winemac_handle ? dlsym(winemac_handle, symbol) : nullptr;
}

inline void *find_loaded_winemac_handle() noexcept {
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
            if (void *handle = dlopen(img, RTLD_NOLOAD | RTLD_LAZY)) return handle;
        }
    }
#endif
    return nullptr;
}

struct CachedWinemacHooks {
    std::mutex init_mutex;
    std::atomic<bool> found{false};
    std::atomic<uint32_t> scanned_images{0};
    std::atomic<void *> host_active{nullptr};
    std::atomic<void *> surface_hwnd{nullptr};
    std::atomic<void *> surface_acquire{nullptr};
    std::atomic<void *> surface_release{nullptr};
    std::atomic<void *> surface_sync_extent{nullptr};
    std::atomic<void *> surface_get_extent{nullptr};
    std::atomic<void *> window_id{nullptr};

    RuntimeHooks snapshot() const noexcept {
        RuntimeHooks out{};
        out.host_active = reinterpret_cast<RuntimeHooks::HostActiveFn>(
            host_active.load(std::memory_order_relaxed));
        out.surface_hwnd = reinterpret_cast<RuntimeHooks::SurfaceHwndFn>(
            surface_hwnd.load(std::memory_order_relaxed));
        out.surface_acquire = reinterpret_cast<RuntimeHooks::SurfaceAcquireFn>(
            surface_acquire.load(std::memory_order_relaxed));
        out.surface_release = reinterpret_cast<RuntimeHooks::SurfaceReleaseFn>(
            surface_release.load(std::memory_order_relaxed));
        out.surface_sync_extent = reinterpret_cast<RuntimeHooks::SurfaceExtentFn>(
            surface_sync_extent.load(std::memory_order_relaxed));
        out.surface_get_extent = reinterpret_cast<RuntimeHooks::SurfaceExtentFn>(
            surface_get_extent.load(std::memory_order_relaxed));
        out.window_id = reinterpret_cast<RuntimeHooks::WindowIdFn>(
            window_id.load(std::memory_order_relaxed));
        return out;
    }

    RuntimeHooks resolve() noexcept {
        if (found.load(std::memory_order_acquire)) return snapshot();
#ifdef __APPLE__
        const uint32_t cur_images = _dyld_image_count();
        if (cur_images == scanned_images.load(std::memory_order_acquire)) return snapshot();
#else
        const uint32_t cur_images = 1u;
        if (scanned_images.load(std::memory_order_acquire) != 0u) return snapshot();
#endif
        std::lock_guard<std::mutex> lock(init_mutex);
        if (found.load(std::memory_order_relaxed)) return snapshot();

        void *handle = find_loaded_winemac_handle();
        void *ha = lookup_symbol_with_handle(handle, "umeshu_macdrv_vulkan_host_active");
        void *sh = lookup_symbol_with_handle(handle, "umeshu_macdrv_vulkan_surface_hwnd");
        void *sa = lookup_symbol_with_handle(handle, "umeshu_macdrv_vulkan_surface_acquire");
        void *sr = lookup_symbol_with_handle(handle, "umeshu_macdrv_vulkan_surface_release");
        void *ss = lookup_symbol_with_handle(handle, "umeshu_macdrv_vulkan_surface_sync_extent");
        void *sg = lookup_symbol_with_handle(handle, "umeshu_macdrv_vulkan_surface_get_extent");
        void *wi = lookup_symbol_with_handle(handle, "umeshu_macdrv_window_id");
        if (handle) dlclose(handle);

        host_active.store(ha, std::memory_order_relaxed);
        surface_hwnd.store(sh, std::memory_order_relaxed);
        surface_acquire.store(sa, std::memory_order_relaxed);
        surface_release.store(sr, std::memory_order_relaxed);
        surface_sync_extent.store(ss, std::memory_order_relaxed);
        surface_get_extent.store(sg, std::memory_order_relaxed);
        window_id.store(wi, std::memory_order_relaxed);
        scanned_images.store(cur_images, std::memory_order_release);
        if (ha || sh || sa || wi) found.store(true, std::memory_order_release);
        return snapshot();
    }
};

inline CachedWinemacHooks &cached_winemac_hooks() {
    static CachedWinemacHooks cache;
    return cache;
}

} // namespace detail

inline RuntimeHooks resolve_hooks() {
    if (test_hooks_override_flag().load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(hooks_mutex());
        if (hooks_storage().override_active) return hooks_storage();
    }
    return detail::cached_winemac_hooks().resolve();
}

inline bool env_host_present_enabled() noexcept {
    return macosHostPresentEnabled();
}

inline std::string host_socket_path() {
    const char *sock = macosHostSocketPath();
    return sock ? std::string(sock) : std::string();
}

// Determine whether a Vulkan surface created from `metal_layer` should present
// through the macOS host socket rather than directly to a Cocoa CAMetalLayer.
inline SurfaceBinding bind_surface(const void *metal_layer) {
    SurfaceBinding binding{};
    if (!env_host_present_enabled()) return binding;

    const auto hooks = resolve_hooks();
    if (hooks.host_active || hooks.surface_acquire || hooks.surface_hwnd) {
        if (hooks.host_active && !hooks.host_active()) return binding;
        if (hooks.surface_acquire) {
            void *hwnd = nullptr;
            void *root = nullptr;
            void *drv = hooks.surface_acquire(metal_layer, &hwnd, &root);
            if (!drv || !hwnd) {
                if (drv && hooks.surface_release) hooks.surface_release(drv);
                return binding;
            }
            const auto release_fn = hooks.surface_release;
            binding.driver_surface = std::shared_ptr<void>(
                drv, [release_fn](void *p) {
                    if (p && release_fn) release_fn(p);
                });
            binding.hwnd = hwnd;
            binding.root_hwnd = root ? root : hwnd;
            binding.wine_managed = true;
            binding.host_eligible = true;
            return binding;
        }
        if (!hooks.surface_hwnd) return binding;
        void *root = nullptr;
        void *hwnd = hooks.surface_hwnd(metal_layer, &root);
        if (!hwnd) return binding;
        binding.hwnd = hwnd;
        binding.root_hwnd = root ? root : hwnd;
        binding.wine_managed = true;
        binding.host_eligible = true;
        return binding;
    }

    // Standalone non-Wine Vulkan process with UMESHU_MACOS_PRESENT=host.
    binding.host_eligible = true;
    return binding;
}

// Called at swapchain creation and surface capability queries.
inline bool host_swapchain_enabled(const SurfaceBinding *surface) {
    if (!env_host_present_enabled()) return false;
    const auto hooks = resolve_hooks();
    if (hooks.host_active || hooks.surface_acquire || hooks.surface_hwnd) {
        if (hooks.host_active && !hooks.host_active()) return false;
        return surface && surface->wine_managed && surface->host_eligible;
    }
    return !surface || surface->host_eligible;
}

// Synchronize winemac.drv's offscreen CAMetalLayer with the real Win32 client
// rect before MoltenVK queries surface capabilities or creates a swapchain.
// Returns 0 on success, >0 when no sync hook is present, -ENOENT if the Win32
// window was destroyed, or another negative errno on failure.
inline int sync_surface_extent(const SurfaceBinding &surface, uint32_t *out_width,
                               uint32_t *out_height) {
    if (out_width) *out_width = 0;
    if (out_height) *out_height = 0;
    if (!surface.wine_managed || !surface.driver_surface) return 1;
    const auto hooks = resolve_hooks();
    if (!hooks.surface_sync_extent) return 1;
    return hooks.surface_sync_extent(surface.driver_surface.get(), out_width, out_height);
}

// Read-only query of the real Win32 client rect (no CAMetalLayer mutation).
inline int get_surface_extent(const SurfaceBinding &surface, uint32_t *out_width,
                              uint32_t *out_height) {
    if (out_width) *out_width = 0;
    if (out_height) *out_height = 0;
    if (!surface.wine_managed || !surface.driver_surface) return 1;
    const auto hooks = resolve_hooks();
    if (!hooks.surface_get_extent) return 1;
    return hooks.surface_get_extent(surface.driver_surface.get(), out_width, out_height);
}

inline uint64_t resolve_window_id(const SurfaceBinding &surface) {
    const auto hooks = resolve_hooks();
    if (surface.wine_managed) {
        if (!hooks.window_id) return 1;
        uint64_t id = hooks.window_id(surface.hwnd);
        if (!id && surface.root_hwnd && surface.root_hwnd != surface.hwnd)
            id = hooks.window_id(surface.root_hwnd);
        return id;
    }
    if (hooks.window_id) return hooks.window_id(surface.hwnd);
    if (hooks.override_active) return 1;
    return normalizeFallbackWindowId(
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(surface.hwnd)));
}

inline void copy_pixels_rgba8(uint8_t *dst, uint32_t dst_stride_pixels, const uint8_t *src,
                              size_t src_stride_bytes, uint32_t width, uint32_t height,
                              bool swizzle_bgra) noexcept {
    const size_t dst_row_bytes = size_t(dst_stride_pixels) * 4;
    const size_t copy_bytes = size_t(width) * 4;
    if (!swizzle_bgra) {
        if (src_stride_bytes == copy_bytes && dst_row_bytes == copy_bytes) {
            std::memcpy(dst, src, copy_bytes * height);
            return;
        }
        for (uint32_t y = 0; y < height; ++y)
            std::memcpy(dst + y * dst_row_bytes, src + y * src_stride_bytes, copy_bytes);
        return;
    }
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *s = src + y * src_stride_bytes;
        uint8_t *d = dst + y * dst_row_bytes;
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t px = 0;
            std::memcpy(&px, s + size_t(x) * 4, 4);
            px = (px & 0xFF00FF00u) | ((px & 0x00FF0000u) >> 16) | ((px & 0x000000FFu) << 16);
            std::memcpy(d + size_t(x) * 4, &px, 4);
        }
    }
}

// Process-shared Vulkan WSI host session manager built directly on top of
// umeshu_display::MacosFrameSender (v2 UMESHU_ROLE_VULKAN_WSI | UMESHU_ROLE_FLAG_FRAME_RELEASE).
class HostFrameSender {
public:
    HostFrameSender() = default;
    ~HostFrameSender() { disconnect(); }
    HostFrameSender(const HostFrameSender &) = delete;
    HostFrameSender &operator=(const HostFrameSender &) = delete;

    static HostFrameSender &shared() {
        static HostFrameSender instance;
        return instance;
    }

    bool acquire_session() {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!ensure_connected_locked(lock)) return false;
        ++active_swapchains_;
        return true;
    }

    void release_session(uint64_t &tracked_window_id) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (active_swapchains_ > 0) --active_swapchains_;
        if (tracked_window_id != 0) {
            const uint64_t wid = tracked_window_id;
            tracked_window_id = 0;
            release_window_ref_locked(lock, wid);
        }
        if (active_swapchains_ == 0) disconnect_locked(lock);
    }

    void track_window_owner(uint64_t &tracked_window_id, uint64_t next_window_id) {
        if (tracked_window_id == next_window_id) return;
        std::unique_lock<std::mutex> lock(mutex_);
        const uint64_t prev_window_id = tracked_window_id;
        tracked_window_id = next_window_id;
        if (next_window_id != 0) ++window_refs_[next_window_id];
        if (prev_window_id != 0) release_window_ref_locked(lock, prev_window_id);
    }

    bool present_rgba(uint64_t window_id, uint32_t width, uint32_t height, const void *src,
                      size_t src_stride_bytes, bool swizzle_bgra,
                      uint64_t *out_frame_digest = nullptr) {
        if (out_frame_digest) *out_frame_digest = 0;
        if (!window_id || !width || !height || width > kMaxDimension || height > kMaxDimension ||
            !src || src_stride_bytes < size_t(width) * 4)
            return false;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (disconnecting_ || !ensure_connected_locked(lock)) return false;
            ++active_presents_;
            ++window_active_presents_[window_id];
        }

        struct PresentOpGuard {
            HostFrameSender &self;
            uint64_t wid;
            ~PresentOpGuard() {
                std::lock_guard<std::mutex> lock(self.mutex_);
                if (!self.sender_.isConnected() && !self.connected_path_.empty()) {
                    self.failed_path_ = self.connected_path_;
                    self.connected_path_.clear();
                    self.next_retry_ms_ = now_ms() + kReconnectCooldownMs;
                }
                if (self.active_presents_ > 0) --self.active_presents_;
                auto it = self.window_active_presents_.find(wid);
                if (it != self.window_active_presents_.end()) {
                    if (it->second > 1) --it->second;
                    else self.window_active_presents_.erase(it);
                }
                self.ops_cv_.notify_all();
            }
        } op_guard{*this, window_id};

        MacosSlotLease lease{};
        int rc = sender_.acquireSlot(window_id, width, height, lease, kAckTimeoutMs);
        if (rc < 0) return false;

        struct LeaseGuard {
            MacosFrameSender &sender;
            const MacosSlotLease &lease;
            bool active = true;
            ~LeaseGuard() {
                if (active) sender.cancelSlot(lease);
            }
        } lease_guard{sender_, lease, true};

        copy_pixels_rgba8(static_cast<uint8_t *>(lease.data), lease.stride_pixels,
                          static_cast<const uint8_t *>(src), src_stride_bytes, width, height,
                          swizzle_bgra);

        uint64_t digest = 0;
        lease_guard.active = false;
        rc = sender_.presentSlot(lease, nullptr, 0, &digest, kSendTimeoutMs);
        if (rc < 0) return false;
        if (out_frame_digest) *out_frame_digest = digest;
        return true;
    }

    int wait_frame_ack(uint64_t window_id, uint64_t frame_digest, uint64_t timeout_ns,
                       int32_t *out_status_code = nullptr) {
        if (!window_id || !frame_digest) return 0;
        if (!sender_.isConnected()) return -ECONNRESET;
        int timeout_ms = -1;
        if (timeout_ns == 0) {
            timeout_ms = 0;
        } else if (timeout_ns < UINT64_MAX) {
            const uint64_t ms = (timeout_ns / 1000000ull) + ((timeout_ns % 1000000ull) ? 1ull : 0ull);
            timeout_ms = static_cast<int>(std::min<uint64_t>(ms, static_cast<uint64_t>(INT_MAX)));
        }
        const int rc = sender_.waitFrameAck(window_id, frame_digest, timeout_ms, out_status_code);
        if (rc == -ETIMEDOUT) return -ETIMEDOUT;
        if (rc < 0 && !sender_.isConnected()) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!sender_.isConnected() && !connected_path_.empty()) {
                failed_path_ = connected_path_;
                connected_path_.clear();
                next_retry_ms_ = now_ms() + kReconnectCooldownMs;
            }
        }
        return rc;
    }

    void disconnect() {
        std::unique_lock<std::mutex> lock(mutex_);
        disconnect_locked(lock);
    }

    MacosFrameSenderStats stats() const {
        return sender_.stats();
    }

    bool frame_release_negotiated() const {
        return sender_.frameReleaseNegotiated();
    }

private:
    static constexpr int kConnectTimeoutMs = 3000;
    static constexpr int kAckTimeoutMs = 2000;
    static constexpr int kSendTimeoutMs = 3000;
    static constexpr int kDrainTimeoutMs = 500;
    static constexpr int kSwitchTimeoutMs = 1000;
    static constexpr int64_t kReconnectCooldownMs = 250;

    static int64_t now_ms() {
        auto now = std::chrono::steady_clock::now().time_since_epoch();
        return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    }

    mutable std::mutex mutex_;
    std::condition_variable ops_cv_;
    MacosFrameSender sender_{kMacosDefaultSlotCount, UMESHU_BACKEND_VULKAN_SWAPCHAIN};
    std::string connected_path_;
    std::string failed_path_;
    int64_t next_retry_ms_ = 0;
    uint32_t active_swapchains_ = 0;
    uint32_t active_presents_ = 0;
    bool disconnecting_ = false;
    std::unordered_map<uint64_t, uint32_t> window_refs_;
    std::unordered_map<uint64_t, uint32_t> window_active_presents_;

    void release_window_ref_locked(std::unique_lock<std::mutex> &lock, uint64_t window_id) {
        auto it = window_refs_.find(window_id);
        if (it == window_refs_.end()) return;
        if (it->second > 1) {
            --it->second;
            return;
        }
        window_refs_.erase(it);
        ops_cv_.wait(lock, [&] {
            auto act = window_active_presents_.find(window_id);
            return act == window_active_presents_.end() || act->second == 0;
        });
        // If another swapchain reclaimed this window while we waited, keep it live.
        if (window_refs_.find(window_id) != window_refs_.end()) return;
        if (sender_.isConnected()) {
            sender_.forgetWindow(window_id, kDrainTimeoutMs);
            (void)sender_.sendProducerSwitch(window_id, UMESHU_BACKEND_GDI_SURFACE, kSwitchTimeoutMs);
        }
    }

    void disconnect_locked(std::unique_lock<std::mutex> &lock) {
        disconnecting_ = true;
        ops_cv_.wait(lock, [&] { return active_presents_ == 0; });
        sender_.disconnect();
        connected_path_.clear();
        failed_path_.clear();
        next_retry_ms_ = 0;
        if (active_swapchains_ == 0) window_refs_.clear();
        disconnecting_ = false;
        ops_cv_.notify_all();
    }

    bool ensure_connected_locked(std::unique_lock<std::mutex> &lock) {
        ops_cv_.wait(lock, [&] { return !disconnecting_; });
        const std::string path = host_socket_path();
        if (path.empty()) {
            disconnect_locked(lock);
            return false;
        }
        if (sender_.isConnected() && connected_path_ == path) return true;
        if (sender_.isConnected()) disconnect_locked(lock);
        if (failed_path_ == path && now_ms() < next_retry_ms_) return false;

        int rc = -ENOTCONN;
        if (auto hooks = resolve_hooks(); hooks.test_connect) {
            int fd = hooks.test_connect(path.c_str());
            rc = fd >= 0 ? sender_.connectFd(fd, kConnectTimeoutMs) : fd;
        } else {
            rc = sender_.connect(path.c_str(), kConnectTimeoutMs);
        }

        if (rc == 0) {
            connected_path_ = path;
            failed_path_.clear();
            next_retry_ms_ = 0;
            return true;
        }
        failed_path_ = path;
        next_retry_ms_ = now_ms() + kReconnectCooldownMs;
        return false;
    }
};

} // namespace umeshu_display::macos_host
