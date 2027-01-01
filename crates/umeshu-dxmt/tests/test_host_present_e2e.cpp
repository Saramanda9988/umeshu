#include "backend_iface.hpp"
#include "handle_table.hpp"
#include "metal_wsi.hpp"
#include "umeshu_dxmt_abi.h"
#include "umeshu_dxmt_d3d11_defs.h"
#ifdef __APPLE__
#include "umeshu_dxmt_d3d9_defs.h"
// D3D8 and D3D9 define independent DebugSetMute exports and error constants.
#undef UMESHU_D3DERR_MOREDATA
#define DebugSetMute DebugSetMute8
#include "umeshu_dxmt_d3d8_defs.h"
#undef DebugSetMute
#include "umeshu_dxmt_d3d10_defs.h"
#include "../../../tests/dxvk-probe/triangle_dxbc.h"
#include <type_traits>
#endif
#include "../../umeshu-display/cpp/macos_frame_sender.hpp"

#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

using namespace umeshu::dxmt_native;
using namespace umeshu_display;

namespace {

std::atomic<uint64_t> g_mock_driver_main_hwnd{0};
std::atomic<uint64_t> g_mock_driver_popup_hwnd{0};
std::atomic<uint64_t> g_mock_driver_popup_id{0};
std::atomic<bool>     g_mock_driver_enabled{false};

extern "C" __attribute__((visibility("default")))
uint64_t umeshu_macdrv_window_id(void *hwnd) {
    if (!g_mock_driver_enabled.load(std::memory_order_acquire)) return 1u;
    const uint64_t h = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
    if (!h) return 0u;
    if (h == g_mock_driver_main_hwnd.load(std::memory_order_acquire)) return 1u;
    if (h == g_mock_driver_popup_hwnd.load(std::memory_order_acquire)) {
        return g_mock_driver_popup_id.load(std::memory_order_acquire);
    }
    return 0u;
}

struct ReceivedFrame {
    uint64_t window_id = 0;
    uint64_t frame_digest = 0;
    uint32_t slot_index = 0;
    uint32_t generation = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride_pixels = 0;
    uint32_t backend = 0;
    uint32_t dirty_count = 0;
    std::vector<uint8_t> rgba; /* Tightly packed width * height * 4 RGBA8888 snapshot. */
};

struct MockHostSlot {
    umeshu_buffer_register_payload info{};
    void *mapping = MAP_FAILED;
    size_t length = 0;

    ~MockHostSlot() { reset(); }
    void reset() {
        if (mapping != MAP_FAILED) {
            ::munmap(mapping, length);
            mapping = MAP_FAILED;
            length = 0;
        }
    }
};

class MockProtocolHost {
public:
    struct Config {
        uint32_t display_width = 1280;
        uint32_t display_height = 720;
        uint32_t max_refresh_mhz = 60000;
        uint32_t feature_flags = UMESHU_FEATURE_FRAME_RELEASE;
        uint32_t initial_generation = 7;
        bool     auto_ack = true;
        bool     reject_role_flag = false;
        bool     send_zero_gen_first = false;
    };

    explicit MockProtocolHost(Config cfg) : cfg_(cfg), generation_(cfg.initial_generation) {}

    ~MockProtocolHost() { stop(); }

    /* Start listening on a real AF_UNIX filesystem socket. Returns 0 on success, -errno on failure. */
    int startListening(const std::string &path) {
        path_ = path;
        ::unlink(path_.c_str());
        struct sockaddr_un addr{};
        if (path_.size() >= sizeof(addr.sun_path)) return -ENAMETOOLONG;
        addr.sun_family = AF_UNIX;
        std::strcpy(addr.sun_path, path_.c_str());
        listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (listen_fd_ < 0) return -errno;
        if (::bind(listen_fd_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0) {
            const int err = -errno;
            ::close(listen_fd_);
            listen_fd_ = -1;
            return err;
        }
        if (::listen(listen_fd_, 8) < 0) {
            const int err = -errno;
            ::close(listen_fd_);
            listen_fd_ = -1;
            ::unlink(path_.c_str());
            return err;
        }
        startPipeAndThread();
        return 0;
    }

    /* Start serving a pre-connected fd (socketpair). Takes ownership of `peer_fd`. */
    void startWithPeerFd(int peer_fd) {
        peer_fd_ = peer_fd;
        startPipeAndThread();
    }

    void stop() {
        stop_flag_.store(true, std::memory_order_release);
        if (wake_[1] >= 0) {
            const char b = 'x';
            ssize_t n;
            do {
                n = ::write(wake_[1], &b, 1);
            } while (n < 0 && errno == EINTR);
            assert(n == 1 || (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)));
        }
        if (worker_.joinable()) worker_.join();
        if (peer_fd_ >= 0) { ::close(peer_fd_); peer_fd_ = -1; }
        if (listen_fd_ >= 0) { ::close(listen_fd_); listen_fd_ = -1; }
        if (!path_.empty()) { ::unlink(path_.c_str()); path_.clear(); }
        for (int &fd : wake_) {
            if (fd >= 0) { ::close(fd); fd = -1; }
        }
    }

    bool waitFrames(size_t count, int timeout_ms = 5000) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                            [&]() { return frames_.size() >= count; });
    }

    std::vector<ReceivedFrame> frames() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return frames_;
    }

    uint32_t registerCount() const { return register_count_.load(std::memory_order_acquire); }
    uint32_t gdiSwitchCount() const { return gdi_switch_count_.load(std::memory_order_acquire); }
    uint32_t handshakeCount() const { return handshake_count_.load(std::memory_order_acquire); }
    uint32_t lastClientRole() const { return last_client_role_.load(std::memory_order_acquire); }
    uint32_t lastClientPid() const { return last_client_pid_.load(std::memory_order_acquire); }
    std::vector<std::string> eventLog() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return events_;
    }

    bool sendSurfaceRelease(uint32_t gen) {
        std::lock_guard<std::mutex> lock(send_mutex_);
        if (active_peer_ < 0) return false;
        umeshu_surface_release_payload rel{1, gen, UMESHU_RELEASE_BACKGROUND};
        return sendPacket(active_peer_, UMESHU_MSG_SURFACE_RELEASE, &rel, sizeof(rel));
    }

    void closeActivePeer() {
        std::lock_guard<std::mutex> lock(send_mutex_);
        if (active_peer_ >= 0) {
            ::shutdown(active_peer_, SHUT_RDWR);
        }
    }

    bool sendManualAck(const ReceivedFrame &f, int32_t status_code,
                       uint32_t state = UMESHU_SURFACE_ACK_FRAME_PRESENTED) {
        std::lock_guard<std::mutex> lock(send_mutex_);
        if (active_peer_ < 0) return false;
        umeshu_surface_ack_payload ack{};
        ack.window_id = f.window_id;
        ack.frame_number = f.frame_digest;
        ack.surface_generation = f.generation;
        ack.state = state;
        ack.producer = f.backend;
        ack.renderer_pid = static_cast<uint32_t>(::getpid());
        ack.active_tile = -1;
        ack.status_code = status_code;
        return sendPacket(active_peer_, UMESHU_MSG_SURFACE_ACK, &ack, sizeof(ack));
    }

    bool sendNewGeneration(uint32_t next_gen) {
        std::lock_guard<std::mutex> lock(send_mutex_);
        if (active_peer_ < 0) return false;
        generation_.store(next_gen, std::memory_order_release);
        umeshu_surface_delivered_payload d{};
        d.window_id = 1;
        d.surface_generation = next_gen;
        d.width = cfg_.display_width;
        d.height = cfg_.display_height;
        d.producer = UMESHU_BACKEND_VULKAN_SWAPCHAIN;
        d.delivery_mode = UMESHU_DELIVERY_SHARED_AHB_FALLBACK;
        d.flags = 0;
        return sendPacket(active_peer_, UMESHU_MSG_SURFACE_DELIVERED, &d, sizeof(d));
    }

private:
    void startPipeAndThread() {
        assert(::pipe(wake_) == 0);
        for (int fd : wake_) {
            (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
            (void)::fcntl(fd, F_SETFL, O_NONBLOCK);
        }
        worker_ = std::thread(&MockProtocolHost::run, this);
    }

    static bool sendPacket(int fd, uint16_t kind, const void *payload, size_t len) {
        umeshu_packet_header hdr{UMESHU_PROTOCOL_MAGIC, UMESHU_PROTOCOL_VERSION, kind, 0,
                                 static_cast<uint32_t>(len)};
        std::vector<uint8_t> buf(sizeof(hdr) + len);
        std::memcpy(buf.data(), &hdr, sizeof(hdr));
        std::memcpy(buf.data() + sizeof(hdr), payload, len);
        size_t sent = 0;
        while (sent < buf.size()) {
            ssize_t n = ::send(fd, buf.data() + sent, buf.size() - sent, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    static bool recvPacket(int fd, int wake_fd, umeshu_packet_header &hdr,
                           std::vector<uint8_t> &payload, std::vector<int> &fds) {
        fds.clear();
        auto readExact = [&](uint8_t *dst, size_t total) -> bool {
            size_t got = 0;
            while (got < total) {
                struct pollfd pfds[2] = {{fd, POLLIN, 0}, {wake_fd, POLLIN, 0}};
                int prc = ::poll(pfds, 2, 100);
                if (prc < 0 && errno == EINTR) continue;
                if (prc < 0) return false;
                if (pfds[1].revents & POLLIN) return false;
                if (prc == 0) continue;

                union {
                    struct cmsghdr align;
                    char bytes[16384];
                } ctrl{};
                struct iovec iov{dst + got, total - got};
                struct msghdr msg{};
                msg.msg_iov = &iov;
                msg.msg_iovlen = 1;
                msg.msg_control = ctrl.bytes;
                msg.msg_controllen = sizeof(ctrl.bytes);
                ssize_t n = ::recvmsg(fd, &msg, 0);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) return false;
                for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
                    if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
                    size_t sz = c->cmsg_len - CMSG_LEN(0);
                    for (size_t i = 0; i + sizeof(int) <= sz; i += sizeof(int)) {
                        int rfd = -1;
                        std::memcpy(&rfd, CMSG_DATA(c) + i, sizeof(rfd));
                        fds.push_back(rfd);
                    }
                }
                got += static_cast<size_t>(n);
            }
            return true;
        };

        if (!readExact(reinterpret_cast<uint8_t *>(&hdr), sizeof(hdr))) return false;
        if (hdr.magic != UMESHU_PROTOCOL_MAGIC || hdr.version != UMESHU_PROTOCOL_VERSION ||
            hdr.payload_len > sizeof(umeshu_frame_present_payload)) {
            for (int rfd : fds) ::close(rfd);
            fds.clear();
            return false;
        }
        payload.resize(hdr.payload_len);
        if (hdr.payload_len > 0 && !readExact(payload.data(), hdr.payload_len)) {
            for (int rfd : fds) ::close(rfd);
            fds.clear();
            return false;
        }
        return true;
    }

    void servePeer(int fd) {
        {
            std::lock_guard<std::mutex> lock(send_mutex_);
            active_peer_ = fd;
        }
        std::unordered_map<uint64_t, std::array<MockHostSlot, UMESHU_MAX_SWAPCHAIN_SLOTS>> slots;
        umeshu_packet_header hdr{};
        std::vector<uint8_t> payload;
        std::vector<int> fds;

        while (!stop_flag_.load(std::memory_order_acquire)) {
            if (!recvPacket(fd, wake_[0], hdr, payload, fds)) break;
            if (hdr.kind == UMESHU_MSG_HANDSHAKE) {
                assert(fds.empty() && payload.size() == sizeof(umeshu_handshake_payload));
                umeshu_handshake_payload hello{};
                std::memcpy(&hello, payload.data(), sizeof(hello));
                last_client_pid_.store(hello.pid, std::memory_order_release);
                last_client_role_.store(hello.client_role, std::memory_order_release);
                handshake_count_.fetch_add(1u, std::memory_order_release);

                if (cfg_.reject_role_flag && (hello.client_role & UMESHU_ROLE_FLAG_FRAME_RELEASE)) {
                    break;
                }

                umeshu_handshake_ack_payload ack{
                    cfg_.display_width, cfg_.display_height, cfg_.max_refresh_mhz, cfg_.feature_flags
                };
                umeshu_surface_delivered_payload delivered{
                    1, generation_.load(std::memory_order_acquire),
                    cfg_.display_width, cfg_.display_height,
                    UMESHU_BACKEND_VULKAN_SWAPCHAIN, UMESHU_DELIVERY_SHARED_AHB_FALLBACK, 0
                };
                std::lock_guard<std::mutex> lock(send_mutex_);
                if (!sendPacket(fd, UMESHU_MSG_HANDSHAKE_ACK, &ack, sizeof(ack))) break;
                if (cfg_.send_zero_gen_first) {
                    umeshu_surface_delivered_payload zero_del = delivered;
                    zero_del.surface_generation = 0;
                    if (!sendPacket(fd, UMESHU_MSG_SURFACE_DELIVERED, &zero_del, sizeof(zero_del))) break;
                }
                if (!sendPacket(fd, UMESHU_MSG_SURFACE_DELIVERED, &delivered, sizeof(delivered))) break;
            } else if (hdr.kind == UMESHU_MSG_BUFFER_REGISTER) {
                assert(fds.size() == 1 && payload.size() == sizeof(umeshu_buffer_register_payload));
                umeshu_buffer_register_payload reg{};
                std::memcpy(&reg, payload.data(), sizeof(reg));
                assert(reg.ahb_format == 1u);
                assert(reg.slot_index < UMESHU_MAX_SWAPCHAIN_SLOTS);
                assert(reg.stride_pixels >= reg.width);

                struct stat st{};
                const int rfd = fds[0];
                const size_t bytes = static_cast<size_t>(reg.stride_pixels) * reg.height * 4u;
                assert(::fstat(rfd, &st) == 0 && st.st_size >= static_cast<off_t>(bytes));
                void *map = ::mmap(nullptr, bytes, PROT_READ, MAP_SHARED, rfd, 0);
                assert(map != MAP_FAILED);
                ::close(rfd);

                auto &slot = slots[reg.window_id][reg.slot_index];
                slot.reset();
                slot.info = reg;
                slot.mapping = map;
                slot.length = bytes;
                register_count_.fetch_add(1u, std::memory_order_release);
            } else if (hdr.kind == UMESHU_MSG_FRAME_PRESENT) {
                assert(fds.empty() && payload.size() == sizeof(umeshu_frame_present_payload));
                umeshu_frame_present_payload fp{};
                std::memcpy(&fp, payload.data(), sizeof(fp));
                auto it = slots.find(fp.window_id);
                assert(it != slots.end() && fp.slot_index < UMESHU_MAX_SWAPCHAIN_SLOTS);
                auto &slot = it->second[fp.slot_index];
                assert(slot.mapping != MAP_FAILED);
                assert(slot.info.generation == fp.generation);
                assert(slot.info.width == fp.width && slot.info.height == fp.height);

                ReceivedFrame rf{};
                rf.window_id = fp.window_id;
                rf.frame_digest = fp.frame_digest;
                rf.slot_index = fp.slot_index;
                rf.generation = fp.generation;
                rf.width = fp.width;
                rf.height = fp.height;
                rf.stride_pixels = slot.info.stride_pixels;
                rf.backend = fp.backend;
                rf.dirty_count = fp.dirty_count;
                rf.rgba.resize(static_cast<size_t>(fp.width) * fp.height * 4u);
                const auto *src = static_cast<const uint8_t *>(slot.mapping);
                for (uint32_t y = 0; y < fp.height; ++y) {
                    std::memcpy(rf.rgba.data() + static_cast<size_t>(y) * fp.width * 4u,
                                src + static_cast<size_t>(y) * slot.info.stride_pixels * 4u,
                                static_cast<size_t>(fp.width) * 4u);
                }
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    frames_.push_back(rf);
                    events_.push_back("frame:" + std::to_string(rf.window_id) + ":" + std::to_string(rf.frame_digest));
                }
                cv_.notify_all();

                if (cfg_.auto_ack && (cfg_.feature_flags & UMESHU_FEATURE_FRAME_RELEASE)) {
                    sendManualAck(rf, 0, UMESHU_SURFACE_ACK_FRAME_PRESENTED);
                }
            } else if (hdr.kind == UMESHU_MSG_PRODUCER_SWITCH) {
                assert(fds.empty() && payload.size() == sizeof(umeshu_producer_switch_payload));
                umeshu_producer_switch_payload sw{};
                std::memcpy(&sw, payload.data(), sizeof(sw));
                if (sw.target_producer == UMESHU_BACKEND_GDI_SURFACE) {
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        events_.push_back("gdi:" + std::to_string(sw.window_id));
                    }
                    gdi_switch_count_.fetch_add(1u, std::memory_order_release);
                }
            } else {
                for (int rfd : fds) ::close(rfd);
            }
        }
        {
            std::lock_guard<std::mutex> lock(send_mutex_);
            active_peer_ = -1;
        }
    }

    void run() {
        if (peer_fd_ >= 0) {
            servePeer(peer_fd_);
            return;
        }
        while (!stop_flag_.load(std::memory_order_acquire)) {
            struct pollfd pfds[2] = {{listen_fd_, POLLIN, 0}, {wake_[0], POLLIN, 0}};
            int prc = ::poll(pfds, 2, 100);
            if (prc <= 0) continue;
            if (pfds[1].revents & POLLIN) break;
            if (pfds[0].revents & POLLIN) {
                int cfd = ::accept(listen_fd_, nullptr, nullptr);
                if (cfd >= 0) {
                    servePeer(cfd);
                    ::close(cfd);
                }
            }
        }
    }

    Config cfg_;
    std::string path_;
    int listen_fd_ = -1;
    int peer_fd_ = -1;
    int active_peer_ = -1;
    int wake_[2] = {-1, -1};
    std::atomic<bool> stop_flag_{false};
    std::atomic<uint32_t> generation_{1};
    std::atomic<uint32_t> register_count_{0};
    std::atomic<uint32_t> gdi_switch_count_{0};
    std::atomic<uint32_t> handshake_count_{0};
    std::atomic<uint32_t> last_client_role_{0};
    std::atomic<uint32_t> last_client_pid_{0};
    std::thread worker_;
    mutable std::mutex mutex_;
    std::mutex send_mutex_;
    std::condition_variable cv_;
    std::vector<ReceivedFrame> frames_;
    std::vector<std::string> events_;
};

static void testLegacyV2FallbackWithoutFrameRelease() {
    /* Permissive legacy v2 host: replies HANDSHAKE_ACK(flags=0) + SURFACE_DELIVERED, sends no SurfaceAck. */
    {
        int sv[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        MockProtocolHost::Config cfg{};
        cfg.feature_flags = 0u;
        cfg.initial_generation = 5;
        MockProtocolHost host(cfg);
        host.startWithPeerFd(sv[1]);

        MacosFrameSender sender(2);
        assert(sender.connectFd(sv[0], 2000) == 0);
        assert(sender.isConnected());
        assert(!sender.frameReleaseNegotiated());
        assert(sender.generation() == 5);
        assert(host.lastClientPid() == static_cast<uint32_t>(::getpid()));
        assert(host.lastClientRole() == (static_cast<uint32_t>(UMESHU_ROLE_VULKAN_WSI) | UMESHU_ROLE_FLAG_FRAME_RELEASE));

        /* Submit 6 frames (> 2 slots): each must use a fresh unlinked shm fd and never block on acks. */
        uint8_t px[16 * 8 * 4];
        for (int f = 0; f < 6; ++f) {
            for (size_t i = 0; i < sizeof(px); i += 4) {
                px[i + 0] = static_cast<uint8_t>(20 + f * 30);
                px[i + 1] = 0x55;
                px[i + 2] = 0xAA;
                px[i + 3] = 0xFF;
            }
            uint64_t digest = 0;
            umeshu_dirty_rect dirty{0, 0, 4, 4};
            assert(sender.submitRgba(1, px, 16, 8, 16 * 4, &dirty, 1, &digest, 2000) == 0);
            int32_t st = -1;
            assert(sender.waitFrameAck(1, digest, 500, &st) == 0 && st == 0);
        }
        assert(host.waitFrames(6, 2000));
        auto rx = host.frames();
        assert(rx.size() == 6);
        assert(host.registerCount() == 6);
        for (int f = 0; f < 6; ++f) {
            assert(rx[static_cast<size_t>(f)].dirty_count == 0);
            assert(rx[static_cast<size_t>(f)].rgba[0] == static_cast<uint8_t>(20 + f * 30));
        }
        sender.disconnect();
        host.stop();
    }

    /* Strict legacy v2 host: rejects UMESHU_ROLE_FLAG_FRAME_RELEASE by closing before HANDSHAKE_ACK,
     * then accepts plain UMESHU_ROLE_VULKAN_WSI on automatic reconnect. */
    {
        char dir_tmpl[] = "/tmp/umsh_leg_XXXXXX";
        char *dir = ::mkdtemp(dir_tmpl);
        assert(dir != nullptr);
        const std::string sock_path = std::string(dir) + "/host.sock";
        MockProtocolHost::Config cfg{};
        cfg.feature_flags = 0u;
        cfg.reject_role_flag = true;
        cfg.initial_generation = 4;
        MockProtocolHost host(cfg);
        if (host.startListening(sock_path) == 0) {
            MacosFrameSender sender(2);
            const int rc = sender.connect(sock_path.c_str(), 3000);
            if (rc == -EPERM || rc == -EACCES) {
                std::fprintf(stderr, "test_host_present_e2e: SKIP strict legacy AF_UNIX connect (%s)\n",
                             std::strerror(-rc));
            } else {
                assert(rc == 0);
                assert(sender.isConnected() && !sender.frameReleaseNegotiated());
                assert(host.handshakeCount() == 2);
                assert(host.lastClientRole() == UMESHU_ROLE_VULKAN_WSI);
                uint8_t px[16 * 8 * 4];
                std::memset(px, 0x42, sizeof(px));
                assert(sender.submitRgba(1, px, 16, 8, 16 * 4, nullptr, 0, nullptr, 2000) == 0);
                assert(host.waitFrames(1, 2000));
                assert(host.frames()[0].rgba[0] == 0x42);
                sender.disconnect();
            }
            host.stop();
        }
        ::rmdir(dir);
    }
}

static void testAcquiredBackingLifetimeOrderedAcksAndDisconnect() {
    const size_t ps = static_cast<size_t>(::sysconf(_SC_PAGESIZE));

    /* 1. Acquired lease remains mapped across forgetWindow() and unmaps cleanly once lease drops. */
    {
        int sv[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        MockProtocolHost::Config cfg{};
        cfg.initial_generation = 9;
        cfg.send_zero_gen_first = true;
        MockProtocolHost host(cfg);
        host.startWithPeerFd(sv[1]);

        MacosFrameSender sender(2);
        std::atomic<int> release_cb_count{0};
        sender.setBufferReleaseCallback([&](uint64_t, void *data, size_t map_size) {
            assert(data != nullptr && map_size >= ps);
            volatile uint8_t b = static_cast<const uint8_t *>(data)[0];
            (void)b;
            release_cb_count.fetch_add(1, std::memory_order_relaxed);
        });
        assert(sender.connectFd(sv[0], 2000) == 0);
        assert(sender.generation() == 9); /* Zero-generation SURFACE_DELIVERED was ignored! */

        void *saved_ptr = nullptr;
        {
            MacosSlotLease lease{};
            assert(sender.acquireSlot(1, 64, 64, lease, 2000) == 0);
            saved_ptr = lease.data;
            assert(::msync(saved_ptr, ps, MS_ASYNC) == 0);
            std::memset(lease.data, 0x3A, lease.image_bytes);

            /* forgetWindow times out on same-thread Acquired lease, notifies cache, keeps mapping live! */
            sender.forgetWindow(1, 40);
            assert(release_cb_count.load() == 1);
            assert(lease.retired());
            assert(::msync(saved_ptr, ps, MS_ASYNC) == 0);
            static_cast<uint8_t *>(lease.data)[0] = 0x5B;
            assert(static_cast<uint8_t *>(lease.data)[0] == 0x5B);
            assert(sender.presentSlot(lease) < 0);
            sender.cancelSlot(lease);
        }
        /* Once the last MacosSlotLease drops, backing unmaps cleanly (zero leak). */
        errno = 0;
        assert(::msync(saved_ptr, ps, MS_ASYNC) == -1 && errno == ENOMEM);

        /* 2. forgetWindow drains async Acquired -> presentSlot -> InFlight -> SurfaceAck cleanly. */
        MacosSlotLease async_lease{};
        assert(sender.acquireSlot(1, 32, 16, async_lease, 2000) == 0);
        std::thread gpu_sim([&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            std::memset(async_lease.data, 0x99, async_lease.image_bytes);
            assert(sender.presentSlot(async_lease) == 0);
            async_lease = {};
        });
        const auto t0 = std::chrono::steady_clock::now();
        sender.forgetWindow(1, 2000);
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        gpu_sim.join();
        assert(elapsed_ms < 1000);
        assert(host.waitFrames(1, 2000));
        assert(host.frames()[0].rgba[0] == 0x99);

        /* 3. Sign-extended window_id ack match + SURFACE_RELEASE (-ECANCELED) + gen bump (-ESTALE). */
        const uint64_t sext_wid = 0xFFFFFFFF00001234ULL;
        uint8_t px[16 * 8 * 4];
        std::memset(px, 0x22, sizeof(px));
        uint64_t d_sext = 0;
        assert(sender.submitRgba(sext_wid, px, 16, 8, 16 * 4, nullptr, 0, &d_sext, 2000) == 0);
        int32_t st_sext = -1;
        assert(sender.waitFrameAck(sext_wid, d_sext, 2000, &st_sext) == 0 && st_sext == 0);

        sender.disconnect();
        host.stop();
    }

    /* 4. Disconnect / peer close while Acquired + InFlight: waitFrameAck returns -ECONNRESET (never 0)
     *    and held Acquired lease remains mapped until dropped. */
    {
        int sv[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        MockProtocolHost::Config cfg{};
        cfg.auto_ack = false;
        cfg.initial_generation = 12;
        MockProtocolHost host(cfg);
        host.startWithPeerFd(sv[1]);

        MacosFrameSender sender(2);
        assert(sender.connectFd(sv[0], 2000) == 0);

        MacosSlotLease l1{}, l2{};
        assert(sender.acquireSlot(1, 32, 16, l1, 2000) == 0);
        assert(sender.acquireSlot(1, 32, 16, l2, 2000) == 0);
        uint64_t d1 = 0;
        assert(sender.presentSlot(l1, nullptr, 0, &d1) == 0);
        assert(host.waitFrames(1, 2000));

        /* SURFACE_RELEASE cancels InFlight with -ECANCELED and blocks acquireSlot with -EAGAIN. */
        assert(host.sendSurfaceRelease(12));
        int32_t rel_status = 0;
        assert(sender.waitFrameAck(1, d1, 2000, &rel_status) == 0 && rel_status == -ECANCELED);
        MacosSlotLease blocked{};
        assert(sender.acquireSlot(1, 32, 16, blocked, 500) == -EAGAIN);

        /* New generation resumes presenting; another generation bump cancels InFlight with -ESTALE. */
        assert(host.sendNewGeneration(13));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        uint64_t d2 = 0;
        assert(sender.presentSlot(l2, nullptr, 0, &d2) == 0);
        assert(host.waitFrames(2, 2000));
        assert(host.sendNewGeneration(14));
        int32_t stale_status = 0;
        assert(sender.waitFrameAck(1, d2, 2000, &stale_status) == 0 && stale_status == -ESTALE);

        /* Now hold an Acquired lease, submit another frame, and drop the peer connection abruptly. */
        MacosSlotLease l3{}, held{};
        assert(sender.acquireSlot(1, 32, 16, l3, 2000) == 0);
        assert(sender.acquireSlot(1, 32, 16, held, 2000) == 0);
        uint64_t d3 = 0;
        assert(sender.presentSlot(l3, nullptr, 0, &d3) == 0);
        assert(host.waitFrames(3, 2000));

        host.closeActivePeer();
        assert(sender.waitFrameAck(1, d3, 2000) == -ECONNRESET);
        assert(!sender.isConnected());
        /* Calling waitFrameAck AGAIN after disconnect must still return -ECONNRESET, never 0! */
        assert(sender.waitFrameAck(1, d3, 200) == -ECONNRESET);

        /* Held Acquired lease stays mapped even after error-triggered disconnect, unmaps on drop! */
        void *held_ptr = held.data;
        assert(held.retired());
        assert(::msync(held_ptr, ps, MS_ASYNC) == 0);
        static_cast<uint8_t *>(held.data)[0] = 0x7E;
        held = {};
        l1 = {};
        l2 = {};
        l3 = {};
        errno = 0;
        assert(::msync(held_ptr, ps, MS_ASYNC) == -1 && errno == ENOMEM);

        host.stop();
    }
}

static void testSlotReuseBackpressureResizeAndFailureRecovery() {
    int sv[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    MockProtocolHost::Config cfg{};
    cfg.auto_ack = false; /* Control SurfaceAck timing explicitly! */
    cfg.initial_generation = 7;
    MockProtocolHost host(cfg);
    host.startWithPeerFd(sv[1]);

    MacosFrameSender sender(2);
    std::mutex cb_mutex;
    std::vector<uint64_t> released_cookies;
    sender.setBufferReleaseCallback([&](uint64_t cookie, void *data, size_t map_size) {
        /* Backing memory MUST still be valid & readable inside BufferReleaseCallback (before munmap!). */
        assert(data != nullptr && map_size > 0);
        volatile uint8_t probe = static_cast<const uint8_t *>(data)[0];
        (void)probe;
        std::lock_guard<std::mutex> lock(cb_mutex);
        released_cookies.push_back(cookie);
    });

    assert(sender.connectFd(sv[0], 3000) == 0);
    assert(sender.isConnected());
    assert(sender.generation() == 7);
    assert(sender.handshakeAck().feature_flags & UMESHU_FEATURE_FRAME_RELEASE);

    /* Submit Frame 1 (red) and Frame 2 (green) to fill both slots. */
    MacosSlotLease l1{}, l2{};
    assert(sender.acquireSlot(1, 32, 16, l1, 2000) == 0);
    assert(l1.slot_index == 0 && l1.stride_pixels == 64 && l1.bytes_per_row == 256);
    assert((reinterpret_cast<uintptr_t>(l1.data) % static_cast<size_t>(::sysconf(_SC_PAGESIZE))) == 0);
    for (uint32_t y = 0; y < 16; ++y) {
        auto *row = static_cast<uint8_t *>(l1.data) + y * l1.bytes_per_row;
        for (uint32_t x = 0; x < 32; ++x) {
            row[x * 4 + 0] = 200; row[x * 4 + 1] = 20; row[x * 4 + 2] = 10; row[x * 4 + 3] = 255;
        }
    }
    uint64_t d1 = 0, d2 = 0;
    assert(sender.presentSlot(l1, nullptr, 0, &d1) == 0 && d1 == 1);

    assert(sender.acquireSlot(1, 32, 16, l2, 2000) == 0);
    assert(l2.slot_index == 1 && l2.buffer_cookie != l1.buffer_cookie);
    for (uint32_t y = 0; y < 16; ++y) {
        auto *row = static_cast<uint8_t *>(l2.data) + y * l2.bytes_per_row;
        for (uint32_t x = 0; x < 32; ++x) {
            row[x * 4 + 0] = 10; row[x * 4 + 1] = 210; row[x * 4 + 2] = 30; row[x * 4 + 3] = 255;
        }
    }
    assert(sender.presentSlot(l2, nullptr, 0, &d2) == 0 && d2 == 2);
    assert(host.waitFrames(2, 2000));
    assert(host.registerCount() == 2);

    /* Both slots are now InFlight. Frame 3 acquisition MUST block until host sends SurfaceAck! */
    std::atomic<bool> acquired3{false};
    MacosSlotLease l3{};
    std::thread waiter([&]() {
        assert(sender.acquireSlot(1, 32, 16, l3, 3000) == 0);
        acquired3.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    assert(!acquired3.load(std::memory_order_acquire));

    /* Verify Frame 1 & Frame 2 pixels on host before releasing Frame 1. */
    auto rx = host.frames();
    assert(rx.size() == 2);
    assert(rx[0].frame_digest == 1 && rx[0].rgba[0] == 200 && rx[0].rgba[1] == 20 && rx[0].rgba[2] == 10 && rx[0].rgba[3] == 255);
    assert(rx[1].frame_digest == 2 && rx[1].rgba[0] == 10 && rx[1].rgba[1] == 210 && rx[1].rgba[2] == 30 && rx[1].rgba[3] == 255);

    /* Ack Frame 1 -> Frame 3 must immediately unblock and reuse slot 0 with SAME buffer_cookie! */
    assert(host.sendManualAck(rx[0], 0));
    waiter.join();
    assert(acquired3.load(std::memory_order_acquire));
    assert(l3.slot_index == 0 && l3.buffer_cookie == l1.buffer_cookie);
    assert(host.registerCount() == 2); /* Zero re-registration on slot reuse! */

    /* Ack Frame 2 with non-zero status_code (-5) -> must record ack failure and force next frame full-frame! */
    assert(host.sendManualAck(rx[1], -5));
    int32_t status2 = 0;
    assert(sender.waitFrameAck(1, d2, 2000, &status2) == 0 && status2 == -5);
    auto st = sender.stats();
    assert(st.acks_received == 2 && st.ack_failures == 1 && st.last_ack_status == -5);

    /* Present Frame 3 with a small dirty rect -> must be forced full-frame (dirty_count == 0) due to prior failure! */
    umeshu_dirty_rect dirty{0, 0, 4, 4};
    uint64_t d3 = 0;
    assert(sender.presentSlot(l3, &dirty, 1, &d3) == 0 && d3 == 3);
    assert(host.waitFrames(3, 2000));
    rx = host.frames();
    assert(rx[2].frame_digest == 3 && rx[2].dirty_count == 0);
    assert(host.sendManualAck(rx[2], 0));
    assert(sender.waitFrameAck(1, d3, 2000) == 0);

    /* Resize 32x16 -> 80x24: must fire BufferReleaseCallback BEFORE munmap and register a fresh fd! */
    MacosSlotLease l4{};
    assert(sender.acquireSlot(1, 80, 24, l4, 2000) == 0);
    assert(l4.stride_pixels == 128 && l4.bytes_per_row == 512);
    assert(l4.buffer_cookie != l1.buffer_cookie && l4.buffer_cookie != l2.buffer_cookie);
    {
        std::lock_guard<std::mutex> lock(cb_mutex);
        assert(released_cookies.size() == 1);
    }
    std::memset(l4.data, 0x77, l4.image_bytes);
    uint64_t d4 = 0;
    assert(sender.presentSlot(l4, nullptr, 0, &d4) == 0 && d4 == 4);
    assert(host.waitFrames(4, 2000));
    rx = host.frames();
    assert(rx[3].width == 80 && rx[3].height == 24 && rx[3].rgba[0] == 0x77);
    assert(host.sendManualAck(rx[3], 0));

    /* Popup window (window_id = 42) + generation change (7 -> 8). */
    assert(host.sendNewGeneration(8));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    uint8_t popup_px[16 * 8 * 4];
    for (size_t i = 0; i < sizeof(popup_px); i += 4) {
        popup_px[i + 0] = 44; popup_px[i + 1] = 88; popup_px[i + 2] = 132; popup_px[i + 3] = 255;
    }
    uint64_t d5 = 0;
    assert(sender.submitRgba(42, popup_px, 16, 8, 16 * 4, nullptr, 0, &d5) == 0 && d5 == 5);
    assert(host.waitFrames(5, 2000));
    rx = host.frames();
    assert(rx[4].window_id == 42 && rx[4].generation == 8 && rx[4].rgba[0] == 44 && rx[4].rgba[2] == 132);
    assert(host.sendManualAck(rx[4], 0));
    assert(sender.waitFrameAck(42, d5, 2000) == 0);

    sender.disconnect();
    host.stop();
}

static void testWindowIdAndDxmtNativeWsiHostMode() {
    g_mock_driver_enabled.store(true, std::memory_order_release);
    g_mock_driver_main_hwnd.store(0x1001, std::memory_order_release);
    g_mock_driver_popup_hwnd.store(0x2002, std::memory_order_release);
    g_mock_driver_popup_id.store(99, std::memory_order_release);

    bool used_driver = false;
    assert(resolveMacosHostWindowId(uint64_t(0x1001), &used_driver) == 1 && used_driver);
    assert(resolveMacosHostWindowId(uint64_t(0x2002), &used_driver) == 99 && used_driver);
    assert(resolveMacosHostWindowId(uint64_t(0x9999), &used_driver) == 0 && used_driver);
    assert(resolveMacosHostWindowId(uint64_t(0), &used_driver) == 0 && used_driver);

    /* Verify environment gating: BOTH UMESHU_MACOS_PRESENT=host AND non-empty UMESHU_HOST_SOCKET required. */
    unsetenv("UMESHU_MACOS_PRESENT");
    unsetenv("UMESHU_HOST_SOCKET");
    assert(!macosHostPresentEnabled());
    setenv("UMESHU_MACOS_PRESENT", "host", 1);
    assert(!macosHostPresentEnabled());
    setenv("UMESHU_HOST_SOCKET", "", 1);
    assert(!macosHostPresentEnabled());
    setenv("UMESHU_HOST_SOCKET", "/tmp/test.sock", 1);
    assert(macosHostPresentEnabled());
    setenv("UMESHU_MACOS_PRESENT", "native", 1);
    assert(!macosHostPresentEnabled());
    unsetenv("UMESHU_MACOS_PRESENT");
    unsetenv("UMESHU_HOST_SOCKET");
    g_mock_driver_enabled.store(false, std::memory_order_release);
}

#ifdef __APPLE__
struct GpuHost {
    char dir[32] = "/tmp/umsh_gpu_XXXXXX";
    MockProtocolHost host;
    GpuHost() : host(config()) {
        assert(::mkdtemp(dir));
        const auto socket = std::string(dir) + "/host.sock";
        assert(host.startListening(socket) == 0);
        setenv("UMESHU_MACOS_PRESENT", "host", 1);
        setenv("UMESHU_HOST_SOCKET", socket.c_str(), 1);
        g_mock_driver_main_hwnd.store(0x1010);
        g_mock_driver_popup_hwnd.store(0x2020);
        g_mock_driver_popup_id.store(77);
        g_mock_driver_enabled.store(true);
    }
    static MockProtocolHost::Config config() {
        MockProtocolHost::Config cfg{};
        cfg.initial_generation = 11;
        cfg.auto_ack = true;
        return cfg;
    }
    ReceivedFrame firstFrame() {
        assert(host.waitFrames(1, 10000));
        auto frames = host.frames();
        const auto& frame = frames.front();
        assert(frame.width == 64 && frame.height == 64 && frame.window_id == 1);
        return frame;
    }
    ~GpuHost() {
        unsetenv("UMESHU_MACOS_PRESENT");
        unsetenv("UMESHU_HOST_SOCKET");
        g_mock_driver_enabled.store(false);
        host.stop();
        ::rmdir(dir);
    }
};

struct LegacyVertex { float x, y, z, rhw; DWORD diffuse; };
constexpr LegacyVertex greenTriangle[] = {
    {32, 6, .5f, 1, 0xff00ff00}, {58, 58, .5f, 1, 0xff00ff00}, {6, 58, .5f, 1, 0xff00ff00}
};

static void testD3D8Present() {
    GpuHost session;
    auto* d3d = Direct3DCreate8(UMESHU_D3D8_SDK_VERSION);
    assert(d3d);
    UMESHU_D3DPRESENT_PARAMETERS8 pp{};
    pp.BackBufferWidth = 64;
    pp.BackBufferHeight = 64;
    pp.BackBufferFormat = UMESHU_D3D8_FMT_A8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = UMESHU_D3D8_SWAPEFFECT_DISCARD;
    pp.hDeviceWindow = reinterpret_cast<HWND>(0x1010);
    pp.Windowed = TRUE;
    UmeshuIDirect3DDevice8* dev = nullptr;
    assert(d3d->lpVtbl->CreateDevice(d3d, 0, UMESHU_D3D8_DEVTYPE_HAL, pp.hDeviceWindow,
              UMESHU_D3D8_CREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev) == S_OK);
    const auto* api = dev->lpVtbl;
    assert(api->SetRenderState(dev, UMESHU_D3D8_RS_CULLMODE, UMESHU_D3D8_CULL_NONE) == S_OK);
    assert(api->SetRenderState(dev, UMESHU_D3D8_RS_LIGHTING, FALSE) == S_OK);
    assert(api->SetVertexShader(dev, UMESHU_D3D8_FVF_XYZRHW | UMESHU_D3D8_FVF_DIFFUSE) == S_OK);
    assert(api->BeginScene(dev) == S_OK);
    assert(api->Clear(dev, 0, nullptr, UMESHU_D3D8_CLEAR_TARGET, 0xffff00ff, 1, 0) == S_OK);
    assert(api->DrawPrimitiveUP(dev, UMESHU_D3D8_PT_TRIANGLELIST, 1, greenTriangle, sizeof(LegacyVertex)) == S_OK);
    assert(api->EndScene(dev) == S_OK);
    assert(dev->lpVtbl->Present(dev, nullptr, nullptr, nullptr, nullptr) == S_OK);
    const auto frame = session.firstFrame();
    assert(frame.rgba[0] == 255 && frame.rgba[1] == 0 && frame.rgba[2] == 255);
    const auto* center = frame.rgba.data() + 4 * (32 * 64 + 32);
    assert(center[0] == 0 && center[1] == 255 && center[2] == 0);
    dev->lpVtbl->Release(dev);
    d3d->lpVtbl->Release(d3d);
    std::puts("test_host_present_e2e: DXMT D3D8 fixed-function triangle OK");
}

// The two API frontends share the same shader bytecode, vertex data and
// observable output. Each call still goes through its own PE COM proxy.
template<bool v11>
static void testDxbcTriangle() {
    using Device = std::conditional_t<v11, UmeshuID3D11Device, UmeshuID3D10Device>;
    using Context = std::conditional_t<v11, UmeshuID3D11DeviceContext, UmeshuID3D10Device>;
    using Texture = std::conditional_t<v11, UmeshuID3D11Texture2D, UmeshuID3D10Texture2D>;
    using Resource = std::conditional_t<v11, UmeshuID3D11Resource, UmeshuID3D10Resource>;
    using RTV = std::conditional_t<v11, UmeshuID3D11RenderTargetView, UmeshuID3D10RenderTargetView>;
    using VertexShader = std::conditional_t<v11, UmeshuID3D11VertexShader, UmeshuID3D10VertexShader>;
    using PixelShader = std::conditional_t<v11, UmeshuID3D11PixelShader, UmeshuID3D10PixelShader>;
    using InputLayout = std::conditional_t<v11, UmeshuID3D11InputLayout, UmeshuID3D10InputLayout>;
    using Buffer = std::conditional_t<v11, UmeshuID3D11Buffer, UmeshuID3D10Buffer>;
    using BufferDesc = std::conditional_t<v11, UMESHU_D3D11_BUFFER_DESC, UMESHU_D3D10_BUFFER_DESC>;
    using Viewport = std::conditional_t<v11, UMESHU_D3D11_VIEWPORT, UMESHU_D3D10_VIEWPORT>;

    GpuHost session;
    UMESHU_DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc.Width = 64;
    desc.BufferDesc.Height = 64;
    desc.BufferDesc.Format = UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = UMESHU_DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.OutputWindow = reinterpret_cast<HWND>(0x1010);
    desc.Windowed = TRUE;
    UmeshuIDXGISwapChain* chain = nullptr;
    Device* dev = nullptr;
    Context* ctx = nullptr;
    if constexpr (v11) {
        assert(D3D11CreateDeviceAndSwapChain(nullptr, UMESHU_D3D_DRIVER_TYPE_HARDWARE, nullptr,
                  0, nullptr, 0, UMESHU_D3D11_SDK_VERSION, &desc, &chain, &dev, nullptr, &ctx) == S_OK);
    } else {
        assert(D3D10CreateDeviceAndSwapChain(nullptr, UMESHU_D3D10_DRIVER_TYPE_HARDWARE, nullptr,
                  0, UMESHU_D3D10_SDK_VERSION, &desc, &chain, &dev) == S_OK);
        ctx = dev;
    }
    assert(chain && ctx && dev);
    Texture* texture = nullptr;
    auto* iid = v11 ? &UMESHU_IID_ID3D11Texture2D : &UMESHU_IID_ID3D10Texture2D;
    assert(chain->lpVtbl->GetBuffer(chain, 0, iid, (void**)&texture) == S_OK);
    RTV* rtv = nullptr;
    assert(dev->lpVtbl->CreateRenderTargetView(dev, reinterpret_cast<Resource*>(texture), nullptr, &rtv) == S_OK);

    const float vertices[][8] = {
        {0, .8f, 0, 1, 1, 0, 0, 1},
        {.8f, -.8f, 0, 1, 0, 1, 0, 1},
        {-.8f, -.8f, 0, 1, 0, 0, 1, 1},
    };
    const UMESHU_D3D11_SUBRESOURCE_DATA initial{vertices, 0, 0};
    BufferDesc buffer_desc{};
    buffer_desc.ByteWidth = sizeof(vertices);
    buffer_desc.BindFlags = UMESHU_D3D11_BIND_VERTEX_BUFFER;
    Buffer* buffer = nullptr;
    assert(dev->lpVtbl->CreateBuffer(dev, &buffer_desc, &initial, &buffer) == S_OK);
    const UMESHU_D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, UMESHU_DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, 0, 0},
        {"COLOR", 0, UMESHU_DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, 0, 0},
    };
    InputLayout* layout = nullptr;
    assert(dev->lpVtbl->CreateInputLayout(dev, elements, 2, kProbeVertexShaderDxbc,
                                           sizeof(kProbeVertexShaderDxbc), &layout) == S_OK);
    VertexShader* vs = nullptr;
    PixelShader* ps = nullptr;
    if constexpr (v11) {
        assert(dev->lpVtbl->CreateVertexShader(dev, kProbeVertexShaderDxbc, sizeof(kProbeVertexShaderDxbc), nullptr, &vs) == S_OK);
        assert(dev->lpVtbl->CreatePixelShader(dev, kProbePixelShaderDxbc, sizeof(kProbePixelShaderDxbc), nullptr, &ps) == S_OK);
        ctx->lpVtbl->VSSetShader(ctx, vs, nullptr, 0);
        ctx->lpVtbl->PSSetShader(ctx, ps, nullptr, 0);
    } else {
        assert(dev->lpVtbl->CreateVertexShader(dev, kProbeVertexShaderDxbc, sizeof(kProbeVertexShaderDxbc), &vs) == S_OK);
        assert(dev->lpVtbl->CreatePixelShader(dev, kProbePixelShaderDxbc, sizeof(kProbePixelShaderDxbc), &ps) == S_OK);
        ctx->lpVtbl->VSSetShader(ctx, vs);
        ctx->lpVtbl->PSSetShader(ctx, ps);
    }
    const FLOAT color[] = {0, 1, 1, 1};
    ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, color);
    ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, nullptr);
    const Viewport vp{0, 0, 64, 64, 0, 1};
    ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
    const UINT stride = sizeof(vertices[0]), offset = 0;
    ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &buffer, &stride, &offset);
    ctx->lpVtbl->IASetInputLayout(ctx, layout);
    ctx->lpVtbl->IASetPrimitiveTopology(ctx, UMESHU_D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->lpVtbl->Draw(ctx, 3, 0);
    assert(chain->lpVtbl->Present(chain, 0, 0) == S_OK);
    const auto frame = session.firstFrame();
    assert(frame.rgba[0] == 0 && frame.rgba[1] == 255 && frame.rgba[2] == 255);
    auto* center = frame.rgba.data() + 4 * (32 * 64 + 32);
    std::printf("DXMT D3D%d center RGBA %u,%u,%u,%u\n", v11 ? 11 : 10, center[0], center[1], center[2], center[3]);
    assert(std::abs(int(center[0]) - 125) <= 2 && std::abs(int(center[1]) - 67) <= 2 &&
           std::abs(int(center[2]) - 63) <= 2 && center[3] == 255);
    ctx->lpVtbl->ClearState(ctx);
    ps->lpVtbl->Release(ps);
    vs->lpVtbl->Release(vs);
    layout->lpVtbl->Release(layout);
    buffer->lpVtbl->Release(buffer);
    rtv->lpVtbl->Release(rtv);
    texture->lpVtbl->Release(texture);
    chain->lpVtbl->Release(chain);
    if constexpr (v11) ctx->lpVtbl->Release(ctx);
    dev->lpVtbl->Release(dev);
    std::printf("test_host_present_e2e: DXMT D3D%d DXBC triangle OK\n", v11 ? 11 : 10);
}

// A constant pixel shader must override the green vertex colors and leave
// the blue clear visible outside the triangle. No D3D compiler dependency.
static void testD3D9PixelShader() {
    GpuHost session;
    auto* d3d = Direct3DCreate9(UMESHU_D3D_SDK_VERSION);
    assert(d3d);
    UMESHU_D3DPRESENT_PARAMETERS pp{};
    pp.BackBufferWidth = 64;
    pp.BackBufferHeight = 64;
    pp.BackBufferFormat = UMESHU_D3DFMT_A8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = UMESHU_D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = reinterpret_cast<HWND>(0x1010);
    pp.Windowed = TRUE;
    pp.PresentationInterval = UMESHU_D3DPRESENT_INTERVAL_IMMEDIATE;
    UmeshuIDirect3DDevice9* dev = nullptr;
    assert(d3d->lpVtbl->CreateDevice(d3d, 0, UMESHU_D3DDEVTYPE_HAL, pp.hDeviceWindow,
              UMESHU_D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev) == S_OK);
    const auto* api = dev->lpVtbl;
    const DWORD code[] = {
        0xffff0200, // ps_2_0
        0x02000001, 0x800f0800, 0xa0e40000, // mov oC0, c0
        0x0000ffff
    };
    UmeshuIDirect3DPixelShader9* shader = nullptr;
    assert(api->CreatePixelShader(dev, code, &shader) == S_OK && shader);
    assert(api->SetPixelShader(dev, shader) == S_OK);
    const float color[] = {1, 0, 0, 1};
    assert(api->SetPixelShaderConstantF(dev, 0, color, 1) == S_OK);
    assert(api->SetRenderState(dev, UMESHU_D3DRS_LIGHTING, FALSE) == S_OK);
    assert(api->SetRenderState(dev, UMESHU_D3DRS_CULLMODE, UMESHU_D3DCULL_NONE) == S_OK);
    assert(api->SetFVF(dev, UMESHU_D3DFVF_XYZRHW | UMESHU_D3DFVF_DIFFUSE) == S_OK);
    assert(api->BeginScene(dev) == S_OK);
    assert(api->Clear(dev, 0, nullptr, UMESHU_D3DCLEAR_TARGET, 0xff0000ff, 1, 0) == S_OK);
    assert(api->DrawPrimitiveUP(dev, UMESHU_D3DPT_TRIANGLELIST, 1, greenTriangle, sizeof(LegacyVertex)) == S_OK);
    assert(api->EndScene(dev) == S_OK);
    assert(api->Present(dev, nullptr, nullptr, nullptr, nullptr) == S_OK);
    const auto frame = session.firstFrame();
    auto* corner = frame.rgba.data();
    auto* center = corner + 4 * (32 * 64 + 32);
    assert(corner[0] == 0 && corner[1] == 0 && corner[2] == 255);
    assert(center[0] == 255 && center[1] == 0 && center[2] == 0);
    api->SetPixelShader(dev, nullptr);
    shader->lpVtbl->Release(shader);
    api->Release(dev);
    d3d->lpVtbl->Release(d3d);
    std::puts("test_host_present_e2e: DXMT D3D9 ps_2_0 host E2E OK (blue corner, red center)");
}

// Exercise non-power-of-two D3D9 vertex/index buffers (60B / 6B) and a 64x64
// SYSTEMMEM offscreen readback surface (16 KiB) on real Metal hardware.
static void testD3D9BuffersAndReadback() {
    GpuHost session;
    auto* d3d = Direct3DCreate9(UMESHU_D3D_SDK_VERSION);
    assert(d3d);
    UMESHU_D3DPRESENT_PARAMETERS pp{};
    pp.BackBufferWidth = 64;
    pp.BackBufferHeight = 64;
    pp.BackBufferFormat = UMESHU_D3DFMT_A8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = UMESHU_D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = reinterpret_cast<HWND>(0x1010);
    pp.Windowed = TRUE;
    pp.PresentationInterval = UMESHU_D3DPRESENT_INTERVAL_IMMEDIATE;
    UmeshuIDirect3DDevice9* dev = nullptr;
    assert(d3d->lpVtbl->CreateDevice(d3d, 0, UMESHU_D3DDEVTYPE_HAL, pp.hDeviceWindow,
              UMESHU_D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev) == S_OK);
    const auto* api = dev->lpVtbl;
    const DWORD fvf = UMESHU_D3DFVF_XYZRHW | UMESHU_D3DFVF_DIFFUSE;

    UmeshuIDirect3DVertexBuffer9* vb = nullptr;
    assert(api->CreateVertexBuffer(dev, sizeof(greenTriangle), UMESHU_D3DUSAGE_WRITEONLY,
              fvf, UMESHU_D3DPOOL_MANAGED, &vb, nullptr) == S_OK && vb);
    void* vb_data = nullptr;
    assert(vb->lpVtbl->Lock(vb, 0, sizeof(greenTriangle), &vb_data, 0) == S_OK && vb_data);
    std::memcpy(vb_data, greenTriangle, sizeof(greenTriangle));
    assert(vb->lpVtbl->Unlock(vb) == S_OK);

    const uint16_t indices[3] = {0, 1, 2};
    UmeshuIDirect3DIndexBuffer9* ib = nullptr;
    assert(api->CreateIndexBuffer(dev, sizeof(indices), UMESHU_D3DUSAGE_WRITEONLY,
              UMESHU_D3DFMT_INDEX16, UMESHU_D3DPOOL_MANAGED, &ib, nullptr) == S_OK && ib);
    void* ib_data = nullptr;
    assert(ib->lpVtbl->Lock(ib, 0, sizeof(indices), &ib_data, 0) == S_OK && ib_data);
    std::memcpy(ib_data, indices, sizeof(indices));
    assert(ib->lpVtbl->Unlock(ib) == S_OK);

    UmeshuIDirect3DSurface9* backbuffer = nullptr;
    UmeshuIDirect3DSurface9* offscreen = nullptr;
    assert(api->GetBackBuffer(dev, 0, 0, UMESHU_D3DBACKBUFFER_TYPE_MONO, &backbuffer) == S_OK && backbuffer);
    assert(api->CreateOffscreenPlainSurface(dev, 64, 64, UMESHU_D3DFMT_A8R8G8B8,
              UMESHU_D3DPOOL_SYSTEMMEM, &offscreen, nullptr) == S_OK && offscreen);

    assert(api->SetRenderState(dev, UMESHU_D3DRS_LIGHTING, FALSE) == S_OK);
    assert(api->SetRenderState(dev, UMESHU_D3DRS_CULLMODE, UMESHU_D3DCULL_NONE) == S_OK);
    assert(api->SetRenderState(dev, UMESHU_D3DRS_ZENABLE, FALSE) == S_OK);
    assert(api->BeginScene(dev) == S_OK);
    assert(api->Clear(dev, 0, nullptr, UMESHU_D3DCLEAR_TARGET, 0xff1a334d, 1.0f, 0) == S_OK);
    assert(api->SetFVF(dev, fvf) == S_OK);
    assert(api->SetStreamSource(dev, 0, vb, 0, sizeof(LegacyVertex)) == S_OK);
    assert(api->SetIndices(dev, ib) == S_OK);
    assert(api->DrawIndexedPrimitive(dev, UMESHU_D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1) == S_OK);
    assert(api->SetIndices(dev, nullptr) == S_OK);
    assert(api->EndScene(dev) == S_OK);

    assert(api->GetRenderTargetData(dev, backbuffer, offscreen) == S_OK);
    UMESHU_D3DLOCKED_RECT lr{};
    assert(offscreen->lpVtbl->LockRect(offscreen, &lr, nullptr, UMESHU_D3DLOCK_READONLY) == S_OK && lr.pBits);
    const auto* pixels = static_cast<const uint8_t*>(lr.pBits);
    assert(pixels[2] == 26 && pixels[1] == 51 && pixels[0] == 77 && pixels[3] == 255);
    const auto* mid = pixels + 32 * lr.Pitch + 32 * 4;
    assert(mid[2] == 0 && mid[1] == 255 && mid[0] == 0 && mid[3] == 255);
    assert(offscreen->lpVtbl->UnlockRect(offscreen) == S_OK);

    assert(api->Present(dev, nullptr, nullptr, nullptr, nullptr) == S_OK);
    const auto frame = session.firstFrame();
    assert(frame.rgba[0] == 26 && frame.rgba[1] == 51 && frame.rgba[2] == 77 && frame.rgba[3] == 255);
    const auto* center = frame.rgba.data() + 4 * (32 * 64 + 32);
    assert(center[0] == 0 && center[1] == 255 && center[2] == 0 && center[3] == 255);

    offscreen->lpVtbl->Release(offscreen);
    backbuffer->lpVtbl->Release(backbuffer);
    ib->lpVtbl->Release(ib);
    vb->lpVtbl->Release(vb);
    api->Release(dev);
    d3d->lpVtbl->Release(d3d);
    std::puts("test_host_present_e2e: DXMT D3D9 VB/IB + offscreen readback host E2E OK");
}

static void testDxmtHostModeE2E() {
    GpuHost session;
    auto& host = session.host;
    auto backend = createDxmtNativeBackend();
    assert(backend && backend->backendType() == UMESHU_DXMT_BACKEND_DXMT_NATIVE);
    HandleTable table;
    umeshu_dxgi_create_factory_params_t fac{};
    assert(backend->dispatch(UMESHU_DXMT_OP_DXGI_CREATE_FACTORY, &fac, table) == S_OK);

    /* Create D3D11 device + BGRA swapchain (verifies BGRA->RGBA GPU blit conversion!). */
    umeshu_d3d11_create_device_params_t cd{};
    cd.driver_type = 1; /* HARDWARE */
    cd.sdk_version = 7;
    cd.create_swapchain = 1;
    cd.swapchain_desc.sample_desc.count = 1;
    cd.swapchain_desc.buffer_usage = UMESHU_DXGI_USAGE_RENDER_TARGET_OUTPUT;
    cd.swapchain_desc.buffer_desc.width = 64;
    cd.swapchain_desc.buffer_desc.height = 32;
    cd.swapchain_desc.buffer_desc.format = 87; /* DXGI_FORMAT_B8G8R8A8_UNORM */
    cd.swapchain_desc.buffer_count = 1;
    cd.swapchain_desc.output_window = 0x1010;
    cd.swapchain_desc.windowed = 1;
    assert(backend->dispatch(UMESHU_DXMT_OP_D3D11_CREATE_DEVICE, &cd, table) == S_OK);

    umeshu_dxgi_swapchain_get_buffer_params_t gb{};
    gb.swapchain = cd.out_swapchain;
    gb.buffer_index = 0;
    assert(backend->dispatch(UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_BUFFER, &gb, table) == S_OK);

    umeshu_d3d11_create_rtv_params_t rtv{};
    rtv.device = cd.out_device;
    rtv.resource = gb.out_texture2d;
    assert(backend->dispatch(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RTV, &rtv, table) == S_OK);

    auto clearAndPresent = [&](float r, float g, float b, float a) {
        umeshu_d3d11_ctx_clear_rtv_params_t clr{};
        clr.context = cd.out_context;
        clr.rtv = rtv.out_rtv;
        clr.color[0] = r; clr.color[1] = g; clr.color[2] = b; clr.color[3] = a;
        assert(backend->dispatch(UMESHU_DXMT_OP_D3D11_CTX_CLEAR_RTV, &clr, table) == S_OK);

        umeshu_dxgi_swapchain_present_params_t pr{};
        pr.swapchain = cd.out_swapchain;
        assert(backend->dispatch(UMESHU_DXMT_OP_DXGI_SWAPCHAIN_PRESENT, &pr, table) == S_OK);
    };


    /* Frame 1: Distinct R, G, B (R=204, G=51, B=102, A=255) -> verifies exact RGBA8888 channel order! */
    clearAndPresent(0.8f, 0.2f, 0.4f, 1.0f);
    assert(host.waitFrames(1, 3000));
    auto rx = host.frames();
    assert(rx.size() == 1);
    assert(rx[0].window_id == 1 && rx[0].generation == 11 && rx[0].frame_digest == 1);
    assert(rx[0].width == 64 && rx[0].height == 32);
    assert(std::abs(int(rx[0].rgba[0]) - 204) <= 1);
    assert(std::abs(int(rx[0].rgba[1]) - 51)  <= 1);
    assert(std::abs(int(rx[0].rgba[2]) - 102) <= 1);
    assert(rx[0].rgba[3] == 255);

    /* Frame 2..5: Exercise multi-frame slot reuse without excessive re-registration. */
    for (int i = 0; i < 4; ++i) {
        clearAndPresent(0.1f * (i + 1), 0.7f, 0.2f, 1.0f);
    }
    assert(host.waitFrames(5, 3000));
    rx = host.frames();
    assert(rx.size() == 5 && rx[4].frame_digest == 5);
    assert(host.registerCount() <= 3u); /* Slot pool reused cleanly! */

    /* Invalid / hidden window (umeshu_macdrv_window_id returns 0) -> MUST NOT send frame to host. */
    g_mock_driver_main_hwnd.store(0x9999, std::memory_order_release); /* 0x1010 now resolves to 0 */
    clearAndPresent(1.0f, 1.0f, 0.0f, 1.0f);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    assert(host.frames().size() == 5);

    /* Popup window (0x1010 resolves to 77) -> host receives window_id=77! */
    g_mock_driver_popup_hwnd.store(0x1010, std::memory_order_release);
    clearAndPresent(0.2f, 0.4f, 0.9f, 1.0f);
    assert(host.waitFrames(6, 3000));
    rx = host.frames();
    assert(rx[5].window_id == 77 && rx[5].frame_digest == 6);
    assert(std::abs(int(rx[5].rgba[0]) - 51)  <= 1);
    assert(std::abs(int(rx[5].rgba[1]) - 102) <= 1);
    assert(std::abs(int(rx[5].rgba[2]) - 230) <= 1);

    /* ResizeBuffers 64x32 -> 96x48 on popup window_id=77 -> new BUFFER_REGISTER & resized pixels! */
    assert(table.release(rtv.out_rtv, nullptr));
    assert(table.release(gb.out_texture2d, nullptr));
    umeshu_dxgi_swapchain_resize_params_t rs{};
    rs.swapchain = cd.out_swapchain;
    rs.buffer_count = 1;
    rs.width = 96;
    rs.height = 48;
    rs.new_format = 87; /* DXGI_FORMAT_B8G8R8A8_UNORM */
    assert(backend->dispatch(UMESHU_DXMT_OP_DXGI_SWAPCHAIN_RESIZE_BUFFERS, &rs, table) == S_OK);
    gb = {};
    gb.swapchain = cd.out_swapchain;
    gb.buffer_index = 0;
    assert(backend->dispatch(UMESHU_DXMT_OP_DXGI_SWAPCHAIN_GET_BUFFER, &gb, table) == S_OK);
    rtv = {};
    rtv.device = cd.out_device;
    rtv.resource = gb.out_texture2d;
    assert(backend->dispatch(UMESHU_DXMT_OP_D3D11_DEVICE_CREATE_RTV, &rtv, table) == S_OK);
    clearAndPresent(0.4f, 0.8f, 0.2f, 1.0f);
    assert(host.waitFrames(7, 3000));
    rx = host.frames();
    assert(rx[6].window_id == 77 && rx[6].frame_digest == 7 && rx[6].width == 96 && rx[6].height == 48);
    assert(std::abs(int(rx[6].rgba[0]) - 102) <= 1);
    assert(std::abs(int(rx[6].rgba[1]) - 204) <= 1);
    assert(std::abs(int(rx[6].rgba[2]) - 51)  <= 1);

    assert(table.release(rtv.out_rtv, nullptr));
    assert(table.release(gb.out_texture2d, nullptr));
    assert(table.release(cd.out_swapchain, nullptr));
    assert(table.release(cd.out_context, nullptr));
    assert(table.release(cd.out_device, nullptr));
    assert(table.release(fac.out_factory, nullptr));
    backend.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    assert(host.gdiSwitchCount() >= 1);
    {
        /* Verify PRODUCER_SWITCH(GDI) for window 77 arrived strictly AFTER its last frame. */
        auto ev = host.eventLog();
        size_t last_frame_77 = 0, first_gdi_77 = ev.size();
        for (size_t i = 0; i < ev.size(); ++i) {
            if (ev[i].rfind("frame:77:", 0) == 0) last_frame_77 = i;
            if (ev[i] == "gdi:77" && first_gdi_77 == ev.size()) first_gdi_77 = i;
        }
        assert(first_gdi_77 < ev.size() && last_frame_77 < first_gdi_77);
    }

    std::printf("test_host_present_e2e: DXMT D3D11 GPU host E2E OK (frames=7, regs=%u, gdi_switches=%u)\n",
                host.registerCount(), host.gdiSwitchCount());
}
#endif

} // namespace

int main(int argc, char **argv) {
    const bool require_gpu = (argc == 2 && std::strcmp(argv[1], "--require-gpu") == 0);
    testLegacyV2FallbackWithoutFrameRelease();
    testAcquiredBackingLifetimeOrderedAcksAndDisconnect();
    testSlotReuseBackpressureResizeAndFailureRecovery();
    testWindowIdAndDxmtNativeWsiHostMode();
#ifdef __APPLE__
    if (require_gpu) {
        testDxmtHostModeE2E();
        testD3D9PixelShader();
        testD3D9BuffersAndReadback();
        testD3D8Present();
        testDxbcTriangle<true>();
        testDxbcTriangle<false>();
    }
    else std::puts("test_host_present_e2e: DXMT GPU not requested (make gpu-test)");
#else
    if (require_gpu) return 77;
#endif
    std::puts("test_host_present_e2e: OK");
    return 0;
}
