#pragma once

/*
 * Cross-platform in-process monotonic frame pacer shared by Android vk_loader
 * and macOS MacosFrameSender.
 *
 * In-process rules:
 *  - Pure C++17 header-only (no Objective-C, no external runtime dependencies).
 *  - Never installs signal handlers.
 *  - Spawns no background threads.
 *  - Supports live hot-reload from UMESHU_TARGET_FPS_FILE (0 = unlimited,
 *    positive values clamped to 15..120) without seconds-only mtime caching.
 */

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <time.h>
#include <unistd.h>
#include <utility>

namespace umeshu_display {

inline constexpr uint32_t kFramePacerMinFps = 15u;
inline constexpr uint32_t kFramePacerMaxFps = 120u;
inline constexpr int64_t kFramePacerNsPerSecond = 1000000000LL;
inline constexpr int64_t kFramePacerDefaultPollIntervalNs = 250000000LL; /* 250 ms */

inline int64_t monotonicNowNs() noexcept {
    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * kFramePacerNsPerSecond + ts.tv_nsec;
}

inline void sleepUntilMonotonicNs(int64_t target_ns) noexcept {
    const int64_t now = monotonicNowNs();
    if (target_ns <= now) return;
#if defined(__ANDROID__) || defined(__linux__)
    struct timespec ts{
        static_cast<time_t>(target_ns / kFramePacerNsPerSecond),
        static_cast<long>(target_ns % kFramePacerNsPerSecond),
    };
    while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
#else
    int64_t cur = now;
    while (cur < target_ns) {
        const int64_t rem = target_ns - cur;
        struct timespec ts{
            static_cast<time_t>(rem / kFramePacerNsPerSecond),
            static_cast<long>(rem % kFramePacerNsPerSecond),
        };
        if (::nanosleep(&ts, nullptr) == 0) break;
        if (errno != EINTR) break;
        cur = monotonicNowNs();
    }
#endif
}

inline uint32_t normalizeTargetFps(long fps) noexcept {
    if (fps <= 0) return 0u;
    return static_cast<uint32_t>(std::clamp<long>(
        fps, static_cast<long>(kFramePacerMinFps), static_cast<long>(kFramePacerMaxFps)));
}

inline uint32_t normalizeTargetFps(uint32_t fps) noexcept {
    if (fps == 0u) return 0u;
    return std::clamp<uint32_t>(fps, kFramePacerMinFps, kFramePacerMaxFps);
}

inline int64_t frameIntervalNsForFps(uint32_t fps) noexcept {
    return fps > 0u ? (kFramePacerNsPerSecond / static_cast<int64_t>(fps)) : 0LL;
}

inline bool parseTargetFpsStr(const char *str, uint32_t &out_fps) noexcept {
    if (!str || !str[0]) return false;
    errno = 0;
    char *end = nullptr;
    const long parsed = std::strtol(str, &end, 10);
    if (end == str || parsed < 0) return false;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end != '\0') return false;
    out_fps = normalizeTargetFps(parsed);
    return true;
}

inline uint32_t resolveTargetFpsFromEnv(uint32_t default_fps = 60u) noexcept {
    uint32_t fps = normalizeTargetFps(default_fps);
    const char *env = std::getenv("UMESHU_TARGET_FPS");
    if (parseTargetFpsStr(env, fps)) return fps;
    return normalizeTargetFps(default_fps);
}

inline bool readTargetFpsFile(const char *path, uint32_t &out_fps) noexcept {
    if (!path || !path[0]) return false;
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    char buf[32]{};
    ssize_t n = 0;
    do {
        n = ::read(fd, buf, sizeof(buf) - 1);
    } while (n < 0 && errno == EINTR);
    ::close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    return parseTargetFpsStr(buf, out_fps);
}

struct FramePacer {
    uint32_t target_fps = 0u;
    int64_t frame_interval_ns = 0LL;
    int64_t next_present_ns = 0LL;
    std::string target_fps_file;
    int64_t last_fps_check_ns = 0LL;
    int64_t poll_interval_ns = kFramePacerDefaultPollIntervalNs;
    bool has_checked_file = false;
    void (*on_fps_changed)(uint32_t fps) noexcept = nullptr;

    void configure(uint32_t initial_fps,
                   std::string fps_file = {},
                   int64_t file_poll_interval_ns = kFramePacerDefaultPollIntervalNs) {
        target_fps = normalizeTargetFps(initial_fps);
        frame_interval_ns = frameIntervalNsForFps(target_fps);
        next_present_ns = 0LL;
        target_fps_file = std::move(fps_file);
        last_fps_check_ns = 0LL;
        poll_interval_ns = file_poll_interval_ns;
        has_checked_file = false;
    }

    void initFromEnv(uint32_t default_fps = 60u,
                     bool read_file_now = true,
                     int64_t now_ns = 0LL) {
        const uint32_t initial_fps = resolveTargetFpsFromEnv(default_fps);
        const char *fps_file = std::getenv("UMESHU_TARGET_FPS_FILE");
        configure(initial_fps,
                  (fps_file && fps_file[0]) ? std::string(fps_file) : std::string(),
                  kFramePacerDefaultPollIntervalNs);
        if (read_file_now && !target_fps_file.empty()) {
            refreshFromFile(now_ns != 0LL ? now_ns : monotonicNowNs());
        }
    }

    bool shouldPollFile(int64_t now_ns) const noexcept {
        if (target_fps_file.empty()) return false;
        if (!has_checked_file) return true;
        if (poll_interval_ns <= 0LL) return true;
        return (now_ns - last_fps_check_ns) >= poll_interval_ns;
    }

    void markFilePolled(int64_t now_ns) noexcept {
        has_checked_file = true;
        last_fps_check_ns = now_ns;
    }

    bool applyTargetFps(uint32_t fps) noexcept {
        const uint32_t normalized = normalizeTargetFps(fps);
        if (normalized == target_fps) return false;
        target_fps = normalized;
        frame_interval_ns = frameIntervalNsForFps(normalized);
        next_present_ns = 0LL;
        if (on_fps_changed) on_fps_changed(normalized);
        return true;
    }

    bool refreshFromFile(int64_t now_ns) noexcept {
        if (!shouldPollFile(now_ns)) return false;
        // The host atomically replaces this tiny file. A seconds-only mtime
        // cache loses rapid updates, including transitions to unlimited FPS.
        markFilePolled(now_ns);
        uint32_t fps = target_fps;
        if (!readTargetFpsFile(target_fps_file.c_str(), fps)) return false;
        return applyTargetFps(fps);
    }

    // Returns the monotonic deadline to wait until (or 0 if ready immediately)
    // without mutating next_present_ns. Call commitPresent() only once a frame
    // slot is actually acquired/presented.
    int64_t peekDeadlineNs(int64_t now_ns) const noexcept {
        if (frame_interval_ns <= 0LL) return 0LL;
        if (next_present_ns == 0LL || now_ns >= next_present_ns) return 0LL;
        return next_present_ns;
    }

    // Negative means the caller timed out, zero means ready. Compare the
    // frame against the original budget even if a late wake passed both
    // deadlines. A frame due exactly at the caller's deadline is eligible.
    int64_t slotWaitNs(int64_t now_ns, int64_t deadline_ns) const noexcept {
        if (deadline_ns >= 0 && now_ns >= deadline_ns)
            return peekDeadlineNs(deadline_ns) ? -1 : 0;
        const int64_t frame_ns = peekDeadlineNs(now_ns);
        if (!frame_ns) return 0;
        return (deadline_ns < 0 ? frame_ns : std::min(frame_ns, deadline_ns)) - now_ns;
    }

    void commitPresent(int64_t now_ns) noexcept {
        if (frame_interval_ns <= 0LL) {
            next_present_ns = 0LL;
            return;
        }
        if (next_present_ns == 0LL || now_ns > next_present_ns + frame_interval_ns) {
            next_present_ns = now_ns + frame_interval_ns;
            return;
        }
        next_present_ns += frame_interval_ns;
    }

    // Computes the monotonic deadline to sleep until (or 0 if no sleep is needed)
    // and advances next_present_ns. Call under any state lock, then sleep after unlocking.
    int64_t nextDeadlineNs(int64_t now_ns) noexcept {
        refreshFromFile(now_ns);
        const int64_t deadline = peekDeadlineNs(now_ns);
        commitPresent(now_ns);
        return deadline;
    }

    void pace(int64_t now_ns) noexcept {
        const int64_t deadline = nextDeadlineNs(now_ns);
        if (deadline > 0LL) {
            sleepUntilMonotonicNs(deadline);
        }
    }
};

} // namespace umeshu_display
