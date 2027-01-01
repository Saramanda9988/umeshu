// Exercise MacosFrameSender concurrency, FramePacer math, hot-reload and timeout contracts.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>

static thread_local std::function<void()> before_poll;
static thread_local int last_poll = -1;

static int test_poll(pollfd *fds, nfds_t count, int timeout) {
    if (count == 2 && before_poll) {
        // Run the competing reader after the waiter unlocks but before
        // poll sees readiness. The socket will be empty when it returns.
        std::thread reader(std::exchange(before_poll, nullptr));
        reader.join();
        assert(::poll(fds, count, 0) == 1);
        assert(!fds[0].revents && (fds[1].revents & POLLIN));
    }
    return last_poll = ::poll(fds, count, timeout);
}

#define poll test_poll
#include "macos_frame_sender.hpp"
#undef poll

namespace {

template<typename Packet>
void send_packet(int fd, uint16_t kind, const Packet &payload) {
    umeshu_packet_header header{UMESHU_PROTOCOL_MAGIC, UMESHU_PROTOCOL_VERSION, kind, 0, sizeof(payload)};
    assert(::write(fd, &header, sizeof(header)) == ssize_t(sizeof(header)));
    assert(::write(fd, &payload, sizeof(payload)) == ssize_t(sizeof(payload)));
}

void write_file_atomic(const std::string &path, const char *contents) {
    const std::string tmp = path + ".tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    assert(fd >= 0);
    const size_t len = std::strlen(contents);
    assert(::write(fd, contents, len) == ssize_t(len));
    assert(::close(fd) == 0);
    assert(::rename(tmp.c_str(), path.c_str()) == 0);
}

struct EnvGuard {
    std::string key;
    bool had_prev = false;
    std::string prev;

    explicit EnvGuard(const char *k) : key(k) {
        if (const char *v = std::getenv(k)) {
            had_prev = true;
            prev = v;
        }
    }

    ~EnvGuard() {
        if (had_prev) ::setenv(key.c_str(), prev.c_str(), 1);
        else ::unsetenv(key.c_str());
    }
};

struct TempDir {
    std::string path;

    TempDir() {
        char tmpl[] = "/tmp/umsh_pace_XXXXXX";
        char *created = ::mkdtemp(tmpl);
        assert(created != nullptr);
        path = created;
    }

    ~TempDir() {
        if (!path.empty()) (void)::rmdir(path.c_str());
    }
};

class MockAckServer {
public:
    explicit MockAckServer(int peer_fd, uint32_t generation = 7)
        : fd_(peer_fd), generation_(generation) {
#ifdef SO_NOSIGPIPE
        int one = 1;
        (void)::setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        thread_ = std::thread([this]() { run(); });
    }

    ~MockAckServer() {
        stop();
    }

    void stop() {
        if (fd_ >= 0) {
            ::shutdown(fd_, SHUT_RDWR);
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    bool recvExact(void *dst, size_t len) {
        auto *out = static_cast<unsigned char *>(dst);
        size_t got = 0;
        while (got < len) {
            union {
                struct cmsghdr align;
                char bytes[CMSG_SPACE(sizeof(int) * 4)];
            } ctrl{};
            struct iovec iov{out + got, len - got};
            struct msghdr msg{};
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = ctrl.bytes;
            msg.msg_controllen = sizeof(ctrl.bytes);
            const ssize_t n = ::recvmsg(fd_, &msg, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
                if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
                const unsigned char *data = CMSG_DATA(c);
                const unsigned char *end =
                    reinterpret_cast<unsigned char *>(msg.msg_control) + msg.msg_controllen;
                if (data <= end && c->cmsg_len >= CMSG_LEN(0)) {
                    const size_t sz =
                        std::min<size_t>(c->cmsg_len - CMSG_LEN(0), static_cast<size_t>(end - data));
                    for (size_t i = 0; i + sizeof(int) <= sz; i += sizeof(int)) {
                        int rfd = -1;
                        std::memcpy(&rfd, data + i, sizeof(rfd));
                        if (rfd >= 0) ::close(rfd);
                    }
                }
            }
            got += static_cast<size_t>(n);
        }
        return true;
    }

    template<typename Packet>
    bool sendPacket(uint16_t kind, const Packet &payload) {
        umeshu_packet_header header{
            UMESHU_PROTOCOL_MAGIC, UMESHU_PROTOCOL_VERSION, kind, 0, sizeof(payload)};
        unsigned char buf[sizeof(header) + sizeof(payload)];
        std::memcpy(buf, &header, sizeof(header));
        std::memcpy(buf + sizeof(header), &payload, sizeof(payload));
        size_t sent = 0;
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif
        while (sent < sizeof(buf)) {
            const ssize_t n = ::send(fd_, buf + sent, sizeof(buf) - sent, flags);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    void run() {
        for (;;) {
            umeshu_packet_header hdr{};
            if (!recvExact(&hdr, sizeof(hdr))) break;
            assert(hdr.magic == UMESHU_PROTOCOL_MAGIC);
            assert(hdr.version == UMESHU_PROTOCOL_VERSION);
            unsigned char payload[sizeof(umeshu_frame_present_payload)]{};
            assert(hdr.payload_len <= sizeof(payload));
            if (hdr.payload_len > 0 && !recvExact(payload, hdr.payload_len)) break;

            if (hdr.kind == UMESHU_MSG_HANDSHAKE) {
                if (!sendPacket(UMESHU_MSG_HANDSHAKE_ACK,
                                umeshu_handshake_ack_payload{
                                    1920, 1080, 60000, UMESHU_FEATURE_FRAME_RELEASE})) {
                    break;
                }
                if (!sendPacket(UMESHU_MSG_SURFACE_DELIVERED,
                                umeshu_surface_delivered_payload{
                                    1, generation_, 1920, 1080,
                                    UMESHU_BACKEND_VULKAN_SWAPCHAIN,
                                    UMESHU_DELIVERY_SHARED_AHB_FALLBACK, 0})) {
                    break;
                }
            } else if (hdr.kind == UMESHU_MSG_FRAME_PRESENT) {
                umeshu_frame_present_payload frame{};
                std::memcpy(&frame, payload, sizeof(frame));
                umeshu_surface_ack_payload ack{};
                ack.window_id = frame.window_id;
                ack.surface_generation = frame.generation;
                ack.frame_number = frame.frame_digest;
                ack.state = UMESHU_SURFACE_ACK_FRAME_PRESENTED;
                ack.producer = frame.backend;
                if (!sendPacket(UMESHU_MSG_SURFACE_ACK, ack)) break;
            }
        }
    }

    int fd_ = -1;
    uint32_t generation_ = 7;
    std::thread thread_;
};

void testConcurrentReceiptWindowRemovalAndIdlePoll() {
    EnvGuard g_fps("UMESHU_TARGET_FPS");
    EnvGuard g_file("UMESHU_TARGET_FPS_FILE");
    ::unsetenv("UMESHU_TARGET_FPS");
    ::unsetenv("UMESHU_TARGET_FPS_FILE");

    int pair[2];
    assert(!::socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    send_packet(pair[1], UMESHU_MSG_HANDSHAKE_ACK,
                umeshu_handshake_ack_payload{1920, 1080, 60000, UMESHU_FEATURE_FRAME_RELEASE});
    send_packet(pair[1], UMESHU_MSG_SURFACE_DELIVERED,
                umeshu_surface_delivered_payload{1, 7, 1920, 1080, UMESHU_BACKEND_VULKAN_SWAPCHAIN,
                                                 UMESHU_DELIVERY_SHARED_AHB_FALLBACK, 0});
    umeshu_display::MacosFrameSender sender;
    assert(!sender.connectFd(pair[0], 1000));
    uint8_t pixels[32 * 16 * 4]{};
    for (bool forget : {false, true}) {
        uint64_t digest = 0;
        assert(!sender.submitRgba(1, pixels, 32, 16, 32 * 4, nullptr, 0, &digest));
        assert(!sender.pollAcks(2)); // Drain the submission wakeup.
        before_poll = [&] {
            if (forget) {
                sender.forgetWindow(1, 0);
                return;
            }
            umeshu_surface_ack_payload ack{};
            ack.window_id = 1;
            ack.surface_generation = 7;
            ack.frame_number = digest;
            ack.state = UMESHU_SURFACE_ACK_FRAME_PRESENTED;
            ack.producer = UMESHU_BACKEND_VULKAN_SWAPCHAIN;
            send_packet(pair[1], UMESHU_MSG_SURFACE_ACK, ack);
            assert(!sender.pollAcks(0) && sender.stats().acks_received == 1);
        };
        assert(sender.waitFrameAck(1, digest, 1000) == (forget ? -ENOENT : 0));
        assert(!before_poll);
        last_poll = -1;
        assert(!sender.pollAcks(2) && last_poll == 0); // No idle wakeup loop.
    }
    sender.disconnect();
    ::close(pair[1]);
    std::puts("PASS concurrent receipt, window removal and idle sender poll");
}

static std::atomic<uint32_t> g_cb_count{0};
static std::atomic<uint32_t> g_cb_last_fps{999};

void recordFpsChange(uint32_t fps) noexcept {
    g_cb_count.fetch_add(1u, std::memory_order_relaxed);
    g_cb_last_fps.store(fps, std::memory_order_relaxed);
}

void testFramePacerMathAndHotReload() {
    using namespace umeshu_display;

    // Parsing and clamping: 0 = unlimited, positive clamped to [15, 120].
    uint32_t out = 999;
    assert(parseTargetFpsStr("0", out) && out == 0u);
    assert(parseTargetFpsStr(" 0 \r\n", out) && out == 0u);
    assert(parseTargetFpsStr("1\n", out) && out == 15u);
    assert(parseTargetFpsStr("14", out) && out == 15u);
    assert(parseTargetFpsStr("15", out) && out == 15u);
    assert(parseTargetFpsStr("45\n", out) && out == 45u);
    assert(parseTargetFpsStr("60", out) && out == 60u);
    assert(parseTargetFpsStr("120", out) && out == 120u);
    assert(parseTargetFpsStr("121", out) && out == 120u);
    assert(parseTargetFpsStr("9999999999999999999999\n", out) && out == 120u);

    out = 77u;
    assert(!parseTargetFpsStr(nullptr, out) && out == 77u);
    assert(!parseTargetFpsStr("", out) && out == 77u);
    assert(!parseTargetFpsStr("   \n", out) && out == 77u);
    assert(!parseTargetFpsStr("-1", out) && out == 77u);
    assert(!parseTargetFpsStr("-60\n", out) && out == 77u);
    assert(!parseTargetFpsStr("abc", out) && out == 77u);
    assert(!parseTargetFpsStr("60fps", out) && out == 77u);

    // Interval calculations.
    assert(frameIntervalNsForFps(0u) == 0LL);
    assert(frameIntervalNsForFps(15u) == 66666666LL);
    assert(frameIntervalNsForFps(30u) == 33333333LL);
    assert(frameIntervalNsForFps(60u) == 16666666LL);
    assert(frameIntervalNsForFps(120u) == 8333333LL);

    // Deterministic nextDeadlineNs schedule: steady cadence, slight overshoot, and long stall reset.
    FramePacer pacer;
    pacer.configure(60u);
    const int64_t interval = pacer.frame_interval_ns;
    assert(interval == 16666666LL);

    const int64_t t0 = 1000000000LL;
    assert(pacer.nextDeadlineNs(t0) == 0LL);
    assert(pacer.next_present_ns == t0 + interval);

    // Early arrival sleeps until exact t0 + interval, next_present advances without drift.
    assert(pacer.nextDeadlineNs(t0 + 2000000LL) == t0 + interval);
    assert(pacer.next_present_ns == t0 + 2LL * interval);

    // 100 steady frames keep exact phase lock (zero cumulative drift).
    for (int i = 2; i < 102; ++i) {
        const int64_t wake = t0 + static_cast<int64_t>(i - 1) * interval + 1000000LL;
        assert(pacer.nextDeadlineNs(wake) == t0 + static_cast<int64_t>(i) * interval);
    }
    assert(pacer.next_present_ns == t0 + 102LL * interval);

    // Slight overshoot (< 1 frame late): no sleep, preserves phase.
    const int64_t slight_late = t0 + 102LL * interval + 3000000LL;
    assert(pacer.nextDeadlineNs(slight_late) == 0LL);
    assert(pacer.next_present_ns == t0 + 103LL * interval);

    // Long stall (> 1 frame late): no sleep, resets baseline to now + interval to prevent bursts.
    const int64_t stall_t = t0 + 103LL * interval + 200000000LL;
    assert(pacer.nextDeadlineNs(stall_t) == 0LL);
    assert(pacer.next_present_ns == stall_t + interval);

    // peekDeadlineNs + commitPresent: peeking never mutates next_present_ns.
    const int64_t saved_next = pacer.next_present_ns;
    assert(pacer.peekDeadlineNs(stall_t + 1000000LL) == saved_next);
    assert(pacer.peekDeadlineNs(stall_t + 2000000LL) == saved_next);
    assert(pacer.next_present_ns == saved_next);
    assert(pacer.peekDeadlineNs(saved_next) == 0LL);
    pacer.commitPresent(saved_next + 100000LL);
    assert(pacer.next_present_ns == saved_next + interval);

    // Hot-reload via atomic file rename with 250ms poll cadence (same-second updates included).
    TempDir tmp;
    const std::string fps_file = tmp.path + "/umeshu-target-fps";
    write_file_atomic(fps_file, "60\n");

    g_cb_count.store(0u);
    g_cb_last_fps.store(999u);
    FramePacer live;
    live.on_fps_changed = recordFpsChange;
    live.configure(30u, fps_file, kFramePacerDefaultPollIntervalNs);

    int64_t now = 5000000000LL;
    assert(live.refreshFromFile(now));
    assert(live.target_fps == 60u && live.frame_interval_ns == 16666666LL);
    assert(g_cb_count.load() == 1u && g_cb_last_fps.load() == 60u);
    assert(live.nextDeadlineNs(now) == 0LL);
    assert(live.next_present_ns == now + 16666666LL);

    // Rapid atomic switch 60 -> 0 (unlimited): ignored before 250ms, applied at 250ms.
    write_file_atomic(fps_file, "0\n");
    assert(!live.refreshFromFile(now + kFramePacerDefaultPollIntervalNs - 1LL));
    assert(live.target_fps == 60u);
    now += kFramePacerDefaultPollIntervalNs;
    assert(live.nextDeadlineNs(now) == 0LL);
    assert(live.target_fps == 0u && live.frame_interval_ns == 0LL && live.next_present_ns == 0LL);
    assert(g_cb_count.load() == 2u && g_cb_last_fps.load() == 0u);
    assert(live.nextDeadlineNs(now + 1000LL) == 0LL);

    // 0 -> 15 -> 120 -> clamped(5 -> 15) -> clamped(240 -> 120) -> invalid keeps 120.
    write_file_atomic(fps_file, "15\n");
    now += kFramePacerDefaultPollIntervalNs;
    assert(live.refreshFromFile(now));
    assert(live.target_fps == 15u && live.frame_interval_ns == 66666666LL);

    write_file_atomic(fps_file, "120\n");
    now += kFramePacerDefaultPollIntervalNs;
    assert(live.refreshFromFile(now));
    assert(live.target_fps == 120u && live.frame_interval_ns == 8333333LL);

    write_file_atomic(fps_file, "5\n");
    now += kFramePacerDefaultPollIntervalNs;
    assert(live.refreshFromFile(now));
    assert(live.target_fps == 15u);

    write_file_atomic(fps_file, "240\n");
    now += kFramePacerDefaultPollIntervalNs;
    assert(live.refreshFromFile(now));
    assert(live.target_fps == 120u);

    write_file_atomic(fps_file, "corrupt\n");
    now += kFramePacerDefaultPollIntervalNs;
    assert(!live.refreshFromFile(now));
    assert(live.target_fps == 120u);

    assert(::unlink(fps_file.c_str()) == 0);
    now += kFramePacerDefaultPollIntervalNs;
    assert(!live.refreshFromFile(now));
    assert(live.target_fps == 120u);

    std::puts("PASS FramePacer math, clamping and atomic hot-reload");
}

void testMacosFrameSenderPacingAndContracts() {
    using namespace umeshu_display;
    EnvGuard g_fps("UMESHU_TARGET_FPS");
    EnvGuard g_file("UMESHU_TARGET_FPS_FILE");

    // 1. Unconfigured producer keeps original uncapped behavior (default_fps = 0).
    {
        ::unsetenv("UMESHU_TARGET_FPS");
        ::unsetenv("UMESHU_TARGET_FPS_FILE");

        int sv[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        MockAckServer server(sv[1]);
        MacosFrameSender sender(3);
        assert(sender.connectFd(sv[0], 2000) == 0);

        const int64_t t0 = monotonicNowNs();
        for (int i = 0; i < 10; ++i) {
            MacosSlotLease lease{};
            assert(sender.acquireSlot(1, 32, 16, lease, 2000) == 0);
            assert(sender.presentSlot(lease) == 0);
        }
        const int64_t elapsed_ms = (monotonicNowNs() - t0) / 1000000LL;
        assert(elapsed_ms < 80);
        sender.disconnect();
        server.stop();
        std::printf("PASS uncapped default producer (10 frames in %lld ms)\n",
                    static_cast<long long>(elapsed_ms));
    }

    // 2. Per-window pacing, unlocked waits (non-blocking presentSlot / pollAcks / other window),
    //    timeout & non-blocking acquireSlot contracts, runtime 0/15/30/120 hot-reload, and disconnect wakeup.
    {
        TempDir tmp;
        const std::string fps_file = tmp.path + "/umeshu-target-fps";
        write_file_atomic(fps_file, "15\n");
        ::setenv("UMESHU_TARGET_FPS", "15", 1);
        ::setenv("UMESHU_TARGET_FPS_FILE", fps_file.c_str(), 1);

        int sv[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        MockAckServer server(sv[1]);
        MacosFrameSender sender(3);
        assert(sender.connectFd(sv[0], 2000) == 0);

        // Window 1 Frame 1 acquires immediately (arms ~66.7 ms deadline for Frame 2).
        MacosSlotLease w1_f1{};
        const int64_t f1_start = monotonicNowNs();
        assert(sender.acquireSlot(1, 32, 16, w1_f1, 2000) == 0);

        // Launch Window 1 Frame 2 in background thread (must wait ~66.7 ms).
        MacosSlotLease w1_f2{};
        std::atomic<int> w1_f2_rc{-999};
        std::atomic<int64_t> w1_f2_done_ns{0};
        std::thread w1_thread([&]() {
            const int rc = sender.acquireSlot(1, 32, 16, w1_f2, 2000);
            w1_f2_done_ns.store(monotonicNowNs(), std::memory_order_release);
            w1_f2_rc.store(rc, std::memory_order_release);
        });

        // Wait until w1_thread is sleeping in pacing wait.
        std::this_thread::sleep_for(std::chrono::milliseconds(12));
        assert(w1_f2_rc.load(std::memory_order_acquire) == -999);

        // While Window 1 is pacing-sleeping:
        // (a) GPU completion callback (presentSlot) must NOT block!
        const int64_t op_t0 = monotonicNowNs();
        assert(sender.presentSlot(w1_f1) == 0);
        // (b) Receiver / ack drain (pollAcks) must NOT block!
        assert(sender.pollAcks(0) >= 0);
        // (c) Independent Window 2 must NOT be delayed by Window 1's pacer!
        MacosSlotLease w2_f1{};
        assert(sender.acquireSlot(2, 32, 16, w2_f1, 2000) == 0);
        assert(sender.presentSlot(w2_f1) == 0);
        const int64_t concurrent_ops_ms = (monotonicNowNs() - op_t0) / 1000000LL;
        assert(concurrent_ops_ms < 25);

        w1_thread.join();
        assert(w1_f2_rc.load() == 0);
        const int64_t w1_gap_ms = (w1_f2_done_ns.load() - f1_start) / 1000000LL;
        assert(w1_gap_ms >= 55 && w1_gap_ms < 250);
        assert(sender.presentSlot(w1_f2) == 0);

        // (d) Non-blocking contract (ack_timeout_ms == 0) immediately returns -ETIMEDOUT
        //     without sleeping and without corrupting next_present_ns.
        MacosSlotLease nb_lease{};
        const int64_t nb_t0 = monotonicNowNs();
        assert(sender.acquireSlot(1, 32, 16, nb_lease, 0) == -ETIMEDOUT);
        const int64_t nb_ms = (monotonicNowNs() - nb_t0) / 1000000LL;
        assert(nb_ms < 10);

        // (e) Bounded short timeout (ack_timeout_ms == 15) returns -ETIMEDOUT around 15ms,
        //     never sleeping the full 66.7ms frame interval.
        MacosSlotLease short_lease{};
        const int64_t short_t0 = monotonicNowNs();
        assert(sender.acquireSlot(1, 32, 16, short_lease, 15) == -ETIMEDOUT);
        const int64_t short_ms = (monotonicNowNs() - short_t0) / 1000000LL;
        assert(short_ms >= 10 && short_ms < 45);

        // After the original 66.7ms deadline passes, non-blocking acquireSlot(0) succeeds!
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        MacosSlotLease w1_f3{};
        assert(sender.acquireSlot(1, 32, 16, w1_f3, 0) == 0);
        assert(sender.presentSlot(w1_f3) == 0);
        std::printf("PASS per-window pacing, non-blocking ops (%lld ms) & timeout contracts (0ms=%lldms, 15ms=%lldms)\n",
                    static_cast<long long>(concurrent_ops_ms),
                    static_cast<long long>(nb_ms),
                    static_cast<long long>(short_ms));

        // (f) Runtime hot-reload 15 -> 0 (unlimited).
        write_file_atomic(fps_file, "0\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(270));
        const int64_t uncap_t0 = monotonicNowNs();
        for (int i = 0; i < 8; ++i) {
            MacosSlotLease l{};
            assert(sender.acquireSlot(1, 32, 16, l, 2000) == 0);
            assert(sender.presentSlot(l) == 0);
        }
        const int64_t uncap_ms = (monotonicNowNs() - uncap_t0) / 1000000LL;
        assert(uncap_ms < 80);

        // (g) Runtime hot-reload 0 -> 120 FPS (5 intervals ~= 41.7 ms).
        write_file_atomic(fps_file, "120\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(270));
        const int64_t fps120_t0 = monotonicNowNs();
        for (int i = 0; i < 6; ++i) {
            MacosSlotLease l{};
            assert(sender.acquireSlot(1, 32, 16, l, 2000) == 0);
            assert(sender.presentSlot(l) == 0);
        }
        const int64_t fps120_ms = (monotonicNowNs() - fps120_t0) / 1000000LL;
        assert(fps120_ms >= 32 && fps120_ms < 180);

        // (h) Runtime hot-reload 120 -> 30 FPS (3 intervals ~= 100 ms).
        write_file_atomic(fps_file, "30\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(270));
        const int64_t fps30_t0 = monotonicNowNs();
        for (int i = 0; i < 4; ++i) {
            MacosSlotLease l{};
            assert(sender.acquireSlot(1, 32, 16, l, 2000) == 0);
            assert(sender.presentSlot(l) == 0);
        }
        const int64_t fps30_ms = (monotonicNowNs() - fps30_t0) / 1000000LL;
        assert(fps30_ms >= 85 && fps30_ms < 260);
        std::printf("PASS live hot-reload transitions (0=%lldms/8f, 120=%lldms/6f, 30=%lldms/4f)\n",
                    static_cast<long long>(uncap_ms),
                    static_cast<long long>(fps120_ms),
                    static_cast<long long>(fps30_ms));

        // (i) disconnect() wakes a thread blocked in pacing wait immediately.
        write_file_atomic(fps_file, "15\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(270));
        MacosSlotLease arm{};
        assert(sender.acquireSlot(1, 32, 16, arm, 2000) == 0);
        assert(sender.presentSlot(arm) == 0);

        std::atomic<int> disc_rc{0};
        std::atomic<int64_t> disc_done_ns{0};
        std::thread disc_waiter([&]() {
            MacosSlotLease l{};
            const int rc = sender.acquireSlot(1, 32, 16, l, 2000);
            disc_done_ns.store(monotonicNowNs(), std::memory_order_release);
            disc_rc.store(rc, std::memory_order_release);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const int64_t disc_t0 = monotonicNowNs();
        sender.disconnect();
        disc_waiter.join();
        const int64_t disc_wake_ms = (disc_done_ns.load() - disc_t0) / 1000000LL;
        assert(disc_rc.load() == -ECONNRESET);
        assert(disc_wake_ms < 30);
        std::printf("PASS disconnect wakes pacing waiter promptly (%lld ms)\n",
                    static_cast<long long>(disc_wake_ms));

        server.stop();
        assert(::unlink(fps_file.c_str()) == 0);
    }
}

} // namespace

int main() {
    testConcurrentReceiptWindowRemovalAndIdlePoll();
    testFramePacerMathAndHotReload();
    testMacosFrameSenderPacingAndContracts();
    return 0;
}
