#include "umeshu_macos.h"
#include "umeshu_socket.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <vector>

namespace {
constexpr uint32_t iosf = 0x494F5346u;
constexpr uint32_t rgba8888 = 1;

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
    uint64_t window = 1;
    int64_t deadline = umeshu_sock_deadline(5000);
    umeshu_sock_reader reader{};
    std::array<Slot, UMESHU_MAX_SWAPCHAIN_SLOTS> slots;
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

    // Only the worker reads packets and owns mappings. Serialize admission,
    // removal and all sends so input cannot precede SURFACE_DELIVERED.
    std::mutex mutex;
    std::vector<std::unique_ptr<Peer>> peers;
    uint32_t activePid = 0;
    umeshu_lifecycle_cmd_payload lifecycle{};

    ~HostServer() {
        if (worker.joinable()) {
            while (write(wake[1], "!", 1) < 0 && errno == EINTR) {
            }
            worker.join();
        }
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
        auto role = hello.client_role;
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
        return true;
    }

    void activate(Peer &p, uint64_t window) {
        std::lock_guard lock(mutex);
        activePid = p.pid;
        p.window = window;
    }

    bool handle(Peer &p) {
        if (!p.pid) return admit(p);
        auto kind = p.reader.header.kind;
        if (kind != UMESHU_MSG_BUFFER_REGISTER && p.reader.fd_count) return false;
        switch (kind) {
        case UMESHU_MSG_BUFFER_REGISTER: {
            auto r = p.read<umeshu_buffer_register_payload>();
            if (r.generation != generation) return true;
            return r.slot_index < p.slots.size() && p.slots[r.slot_index].load(r, p.reader);
        }
        case UMESHU_MSG_WINDOW_GEOMETRY: {
            auto g = p.read<umeshu_window_geometry_payload>();
            if (g.state == UMESHU_WINDOW_DESTROYED) {
                std::lock_guard lock(mutex);
                if (activePid == p.pid && p.window == g.window_id) {
                    activePid = 0;
                    for (auto &other : peers) {
                        if (other.get() != &p && other->pid && other->role != UMESHU_ROLE_VULKAN_WSI) {
                            activePid = other->pid;
                        }
                    }
                }
                return true;
            }
            if ((g.state == UMESHU_WINDOW_VISIBLE_PRIMARY || g.state == UMESHU_WINDOW_RESIZED) && g.width &&
                g.height) {
                activate(p, g.window_id);
                host->resize_content(g.width, g.height);
            }
            return true;
        }
        case UMESHU_MSG_FRAME_PRESENT: {
            auto f = p.read<umeshu_frame_present_payload>();
            if (f.generation != generation) return true;
            if (f.slot_index >= p.slots.size() || f.dirty_count > UMESHU_MAX_DIRTY_RECTS) return false;
            auto &slot = p.slots[f.slot_index];
            auto &r = slot.info;
            if (r.generation != f.generation || r.width != f.width || r.height != f.height ||
                r.window_id != f.window_id)
                return true;
            if (f.backend != UMESHU_BACKEND_GDI_SURFACE && f.backend != UMESHU_BACKEND_VULKAN_SWAPCHAIN)
                return false;
            activate(p, f.window_id);
            if (r.ahb_format == iosf) {
                if (f.backend != UMESHU_BACKEND_VULKAN_SWAPCHAIN) return false;
                umeshu_macos_host_present_iosurface(host, r.stride_pixels, f.width, f.height, f.dirty_rects,
                                                    f.dirty_count);
            } else {
                umeshu_macos_host_present_rgba(host, static_cast<const uint8_t *>(slot.mapping), f.width,
                                               f.height, r.stride_pixels, f.dirty_rects, f.dirty_count);
            }
            return true;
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
            int timeout = -1;
            for (auto &p : peers) {
                fds.push_back({p->fd, POLLIN, 0});
                if (p->pid) continue;
                int left = int(std::max<int64_t>(0, p->deadline - umeshu_sock_now_ms()));
                timeout = timeout < 0 ? left : std::min(timeout, left);
            }
            int rc = poll(fds.data(), fds.size(), timeout);
            if (rc < 0 && errno == EINTR) continue;
            if (rc < 0 || fds[0].revents) return;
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
                    }
                } else if (fds[i].revents) drop = true;
                if (drop || (!p.pid && umeshu_sock_now_ms() >= p.deadline)) {
                    std::lock_guard lock(mutex);
                    const uint32_t droppedPid = p.pid;
                    peers.erase(peers.begin() + (i - 2));
                    if (droppedPid && activePid == droppedPid) {
                        const bool stillPresent = std::any_of(
                            peers.begin(), peers.end(),
                            [droppedPid](const auto &other) { return other->pid == droppedPid; });
                        if (!stillPresent) {
                            activePid = 0;
                            for (auto &other : peers) {
                                if (other->pid && other->role != UMESHU_ROLE_VULKAN_WSI) {
                                    activePid = other->pid;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
};

#ifdef UMESHU_MACOS_TEST
// Exercise the real poll loop with pre-connected local peers on hosts where
// the test process lacks permission to bind a filesystem socket.
void startSocketPairs(UmeshuMacHost *host, const std::array<int, 3> &fds) {
    auto s = std::make_shared<HostServer>();
    s->host = host;
    s->generation = ++host->generation;
    s->display = {640, 480, 120000, 0};
    if (pipe(s->wake)) abort();
    for (int fd : fds)
        s->peers.push_back(std::make_unique<Peer>(fd));
    host->server = s;
    s->worker = std::thread(&HostServer::loop, s.get());
}
#endif

int32_t umeshu_macos_host_start_socket(UmeshuMacHost *host, const char *path, uint32_t w, uint32_t h,
                                       uint32_t mhz) {
    if (!host || !w || !h) return -EINVAL;
    std::lock_guard lock(host->socket_mutex);
    if (host->server) return -EALREADY;
    if (host->generation == UINT32_MAX) return -EOVERFLOW;
    try {
        auto server = std::make_shared<HostServer>();
        server->host = host;
        server->display = {w, h, mhz, 0};
        server->generation = host->generation + 1;
        int rc = server->start(path);
        if (rc) return rc;
        host->server = server;
        ++host->generation;
        return 0;
    } catch (const std::system_error &e) {
        return -e.code().value();
    } catch (const std::bad_alloc &) {
        return -ENOMEM;
    }
}

void umeshu_macos_host_stop_socket(UmeshuMacHost *host) {
    if (!host) return;
    std::lock_guard lock(host->socket_mutex);
    host->server.reset();
}

int32_t umeshu_macos_host_send_input(UmeshuMacHost *host, uint8_t kind, int32_t x, int32_t y, uint32_t code,
                                     int32_t value) {
    if (!host || kind < UMESHU_INPUT_POINTER_MOVE || kind > UMESHU_INPUT_UNICODE_CHAR) return -EINVAL;
    std::lock_guard control(host->socket_mutex);
    if (!host->server) return -ENOTCONN;
    auto &s = *host->server;
    std::lock_guard lock(s.mutex);
    Peer *target = nullptr;
    for (auto &p : s.peers) {
        if (!p->pid || p->role == UMESHU_ROLE_VULKAN_WSI) continue;
        if (!target || p->pid == s.activePid ||
            (target->pid != s.activePid && p->role == UMESHU_ROLE_WINEANDROID_DRV))
            target = p.get();
    }
    if (!target) return 0;
    return target->send(UMESHU_MSG_INPUT_EVENT,
                        umeshu_input_event_payload{target->window, x, y, code, value, kind, {}});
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

int32_t umeshu_macos_write_display_config(const char *path, uint32_t mode, int32_t dedup, int32_t hud) {
    static const char *names[] = {"off", "fsr1", "anime4k_fast"};
    if (!path || !*path || mode >= std::size(names)) return -EINVAL;
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path) >= int(sizeof(tmp))) return -ENAMETOOLONG;
    int fd = mkstemp(tmp);
    if (fd < 0) return -errno;
    int rc =
        dprintf(fd, "upscaler=%s\ndedup=%d\ndamage_overlay=%d\n", names[mode], !!dedup, !!hud) < 0 ? -errno : 0;
    if (close(fd) && !rc) rc = -errno;
    if (!rc && rename(tmp, path)) rc = -errno;
    if (rc) unlink(tmp);
    return rc;
}
