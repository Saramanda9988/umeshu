#include "host_vulkan_probe.hpp"
#include "umeshu_binder.hpp"
#include "umeshu_socket.h"
#ifdef UMESHU_HAS_RUST_HOST
#include "umeshu_host.h"
#endif
#include <cmath>
#include <android/sharedmem.h>
#include <memory>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <type_traits>
#include <unordered_map>

namespace {
struct Peer {
    explicit Peer(int socket) : fd(socket) {}
    struct Slot {
        int fd = -1;
        uint32_t generation = 0, width = 0, height = 0, stride_pixels = 0, ahb_format = 0;
    };
    ~Peer() {
        umeshu_sock_reader_reset_fds(&reader);
        for (auto &slot : slots) if (slot.fd >= 0) close(slot.fd);
        close(fd);
    }
    int fd;
    uint32_t pid = 0, role = 0;
    const int64_t handshake_deadline = umeshu_sock_deadline(3000);
    umeshu_sock_reader reader{};
    Slot slots[UMESHU_MAX_SWAPCHAIN_SLOTS];
    std::mutex receive_lock;
};

struct Session {
    ~Session() {
        if (listener >= 0) close(listener);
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
    uint32_t surface_gen = 0, surface_producer = 0, surface_flags = 0;
    jint view_w = 0, view_h = 0, width = 0, height = 0;
    int32_t vp_rect[4]{};
    bool surface_active = false, needs_full_clear = true;
    unsigned cleared_buffers = 4; // Full redraws remaining after a queue or viewport change.
    uint64_t presented_frames = 0;
    uint32_t active_pid = 0, last_ack_state = 0;
    int32_t last_ack_status = 0;
#ifdef UMESHU_HAS_RUST_HOST
    UmeshuHostSession *geometry = nullptr;
#else
    jint left = 0, top = 0;
    double scale = 0;
#endif
};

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
        if (kind == UMESHU_MSG_INPUT_EVENT && s->primary_peer)
            return send_to(*s->primary_peer, kind, payload);
        if (delivered) s->generation = delivered;
        return broadcast(*s, kind, payload);
    }
    int rc = send_to(*s->peer, kind, payload);
    if (!rc && delivered) s->generation = delivered;
    return rc;
}

bool set_view_size(Session &s, jint w, jint h) {
    s.view_w = w;
    s.view_h = h;
    s.needs_full_clear = true;
    s.cleared_buffers = 4;
#ifdef UMESHU_HAS_RUST_HOST
    return umeshu_host_session_set_view_size(s.geometry, std::max(0, w), std::max(0, h), s.vp_rect);
#else
    if (w <= 0 || h <= 0) { s.scale = 0; return false; }
    s.scale = std::min(double(w) / s.width, double(h) / s.height);
    s.vp_rect[2] = std::clamp(jint(std::round(s.width * s.scale)), 1, w);
    s.vp_rect[3] = std::clamp(jint(std::round(s.height * s.scale)), 1, h);
    s.vp_rect[0] = s.left = (w - s.vp_rect[2]) / 2;
    s.vp_rect[1] = s.top = (h - s.vp_rect[3]) / 2;
    return true;
#endif
}

bool set_content_size(Session &s, uint32_t w, uint32_t h) {
    if (!w || !h || w > INT_MAX || h > INT_MAX) return false;
#ifdef UMESHU_HAS_RUST_HOST
    if (!umeshu_host_session_set_content_size(s.geometry, w, h)) return false;
#endif
    s.width = w;
    s.height = h;
    s.needs_full_clear = true;
    s.cleared_buffers = 4;
    return s.view_w <= 0 || s.view_h <= 0 || set_view_size(s, s.view_w, s.view_h);
}

umeshu_surface_delivered_payload surface_delivery(const Session &s) {
    return {1, s.surface_gen, uint32_t(s.view_w), uint32_t(s.view_h), s.surface_producer,
            UMESHU_DELIVERY_SHARED_AHB_FALLBACK, s.surface_flags};
}

// For a 1:1 window the returned lock rectangle includes any BufferQueue copy-back damage.
bool frame_damage(const Session &s, const umeshu_frame_present_payload &f, ARect &rect) {
    if (s.needs_full_clear || s.vp_rect[0] || s.vp_rect[1] || uint32_t(s.view_w) != f.width ||
        uint32_t(s.view_h) != f.height || !f.dirty_count || f.dirty_count > UMESHU_MAX_DIRTY_RECTS) return false;
    rect = {s.view_w, s.view_h, 0, 0};
    for (uint32_t i = 0; i < f.dirty_count; ++i) {
        const auto &d = f.dirty_rects[i];
        if (!d.width || !d.height || d.x >= f.width || d.y >= f.height ||
            d.width > f.width - d.x || d.height > f.height - d.y) return false;
        rect.left = std::min(rect.left, int32_t(d.x));
        rect.top = std::min(rect.top, int32_t(d.y));
        rect.right = std::max(rect.right, int32_t(d.x + d.width));
        rect.bottom = std::max(rect.bottom, int32_t(d.y + d.height));
    }
    return true;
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
        std::fill(dst + area.left, dst + x0, black);
        std::fill(dst + x1, dst + area.right, black);
        const size_t sy = scaled ? uint64_t(y - vp[1]) * slot.height / vp[3] : y - vp[1];
        auto *row = src + sy * slot.stride_pixels;
        if (scaled) {
            for (int x = x0; x < x1; ++x) dst[x] = row[sx[x - x0]];
        } else {
            memcpy(dst + x0, row + (x0 - vp[0]), size_t(x1 - x0) * sizeof(*dst));
        }
    }
}

void present_shared_frame(Session &s, const Peer::Slot &slot, const umeshu_frame_present_payload &f) {
    if (slot.fd < 0 || slot.generation != f.generation || slot.width != f.width || slot.height != f.height ||
        slot.ahb_format != WINDOW_FORMAT_RGBA_8888 || slot.stride_pixels > SIZE_MAX / sizeof(uint32_t) / slot.height) return;
    const size_t size = size_t(slot.stride_pixels) * slot.height * sizeof(uint32_t);
    struct stat st{};
    if (fstat(slot.fd, &st) < 0) return;
    // Older Android ashmem drivers expose the region size through an ioctl instead of st_size.
    if (S_ISREG(st.st_mode) ? uint64_t(st.st_size) < size : ASharedMemory_getSize(slot.fd) < size) return;
    void *mapping = mmap(nullptr, size, PROT_READ, MAP_SHARED, slot.fd, 0);
    if (mapping == MAP_FAILED) return;
    {
        std::lock_guard lock(s.render_mutex);
        if (s.host_window && s.surface_active && s.surface_gen == f.generation) {
            ARect area{};
            bool partial = frame_damage(s, f, area);
            ANativeWindow_Buffer buf{};
            if (ANativeWindow_lock(s.host_window, &buf, partial ? &area : nullptr) == 0) {
                if (!partial) area = {0, 0, buf.width, buf.height};
                bool valid = buf.bits && buf.format == WINDOW_FORMAT_RGBA_8888 && buf.stride >= buf.width &&
                    area.left >= 0 && area.top >= 0 && area.right <= buf.width && area.bottom <= buf.height &&
                    area.left < area.right && area.top < area.bottom && s.vp_rect[2] > 0 && s.vp_rect[3] > 0;
                if (valid) blit(buf, s.vp_rect, slot, static_cast<const uint32_t *>(mapping), area);
                if (ANativeWindow_unlockAndPost(s.host_window) == 0 && valid) {
                    ++s.presented_frames;
                    if (s.cleared_buffers && --s.cleared_buffers == 0) s.needs_full_clear = false;
                }
            }
        }
    }
    munmap(mapping, size);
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
    return 0;
}

int handle_packet(Session &s, const std::shared_ptr<Peer> &peer) {
    auto &reader = peer->reader;
    if (!peer->pid) return admit_peer(s, peer);
    if (reader.fd_count != (reader.header.kind == UMESHU_MSG_BUFFER_REGISTER ? 1 : 0)) return -EPROTO;
    switch (reader.header.kind) {
    case UMESHU_MSG_BUFFER_REGISTER: {
        auto r = read_payload<umeshu_buffer_register_payload>(*peer);
        if (r.slot_index >= UMESHU_MAX_SWAPCHAIN_SLOTS || !r.width || !r.height || r.stride_pixels < r.width) {
            umeshu_sock_reader_reset_fds(&reader);
            break;
        }
        auto &slot = peer->slots[r.slot_index];
        if (slot.fd >= 0) close(slot.fd);
        slot = {reader.fds[0], r.generation, r.width, r.height, r.stride_pixels, r.ahb_format};
        reader.fd_count = 0;
        break;
    }
    case UMESHU_MSG_WINDOW_GEOMETRY: {
        auto g = read_payload<umeshu_window_geometry_payload>(*peer);
        if (g.state != UMESHU_WINDOW_VISIBLE_PRIMARY || !g.width || !g.height) break;
        std::lock_guard lock(s.mutex);
        std::lock_guard render(s.render_mutex);
        if (set_content_size(s, g.width, g.height)) {
            s.primary_peer = peer;
            s.active_pid = peer->pid;
        }
        break;
    }
    case UMESHU_MSG_FRAME_PRESENT: {
        auto f = read_payload<umeshu_frame_present_payload>(*peer);
        {
            std::lock_guard lock(s.mutex);
            std::lock_guard render(s.render_mutex);
            if (!s.surface_active || s.surface_gen != f.generation) break;
            s.primary_peer = peer;
            s.active_pid = peer->pid;
            if ((uint32_t(s.width) != f.width || uint32_t(s.height) != f.height) &&
                !set_content_size(s, f.width, f.height)) break;
        }
        if (f.slot_index < UMESHU_MAX_SWAPCHAIN_SLOTS) present_shared_frame(s, peer->slots[f.slot_index], f);
        break;
    }
    case UMESHU_MSG_SURFACE_ACK: {
        auto ack = read_payload<umeshu_surface_ack_payload>(*peer);
        std::lock_guard render(s.render_mutex);
        if (ack.surface_generation != s.surface_gen) break;
        s.last_ack_state = ack.state;
        s.last_ack_status = ack.status_code;
        if (ack.renderer_pid) s.active_pid = ack.renderer_pid;
        break;
    }
    }
    return 0;
}

void host_loop_main(Session &s) {
    // This thread owns the readers and slots. Pending handshakes have their own deadline
    // and stay out of s.peers until the ACK and initial state have been sent in order.
    std::vector<std::shared_ptr<Peer>> connections;
    for (;;) {
        { std::lock_guard lock(s.mutex); if (s.closed) return; }
        std::vector<pollfd> fds{{s.wake_pipe[0], POLLIN, 0}, {s.listener, POLLIN, 0}};
        int timeout = -1;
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
                // Limit each turn so a busy renderer cannot starve other peers or shutdown.
                for (int n = 0; n < 32; ++n) {
                    status = umeshu_sock_receive(peer->fd, &peer->reader, umeshu_sock_deadline(0));
                    if (status <= 0) break;
                    status = handle_packet(s, peer);
                    if (status < 0) break;
                }
            }
            bool disconnected = !(fds[i].revents & POLLIN) && (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL));
            if (status < 0 || disconnected || (!peer->pid && umeshu_sock_now_ms() >= peer->handshake_deadline)) {
                std::lock_guard lock(s.mutex);
                if (s.primary_peer == peer) s.primary_peer.reset();
                {
                    std::lock_guard render(s.render_mutex);
                    if (s.active_pid == peer->pid) s.active_pid = s.primary_peer ? s.primary_peer->pid : 0;
                }
                s.peers.erase(std::remove(s.peers.begin(), s.peers.end(), peer), s.peers.end());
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
    if (s->host_window) ANativeWindow_release(s->host_window);
    s->host_window = nullptr;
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
    env->SetIntArrayRegion(out, 0, 4, s->vp_rect);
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
    if (!s->scale || !std::isfinite(x) || !std::isfinite(y)) return false;
    p[0] = jint(std::clamp(std::floor((double(x) - s->left) / s->scale), 0., double(s->width - 1)));
    p[1] = jint(std::clamp(std::floor((double(y) - s->top) / s->scale), 0., double(s->height - 1)));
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
    int rc = ANativeWindow_setBuffersGeometry(win, w, h, WINDOW_FORMAT_RGBA_8888);
    if (rc || !set_view_size(*s, w, h)) {
        ANativeWindow_release(win);
        return rc ? rc : -EINVAL;
    }
    if (s->host_window) ANativeWindow_release(s->host_window);
    s->host_window = win;
    s->surface_active = true;
    s->surface_gen = gen;
    s->surface_producer = producer;
    s->surface_flags = flags;
    s->last_ack_state = s->last_ack_status = 0;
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
    broadcast(*s, UMESHU_MSG_SURFACE_RELEASE, umeshu_surface_release_payload{1, uint32_t(gen), uint32_t(reason)});
    ANativeWindow_release(s->host_window);
    s->host_window = nullptr;
    s->surface_active = false;
    return 0;
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeGetHostSnapshot)(JNIEnv *env, jobject, jlong handle, jlongArray out) {
    auto s = lookup(handle);
    if (!s || !out || env->GetArrayLength(out) < 8) return false;
    std::lock_guard lock(s->mutex);
    std::lock_guard render(s->render_mutex);
    jlong stats[] = {jlong(s->presented_frames), s->width, s->height, s->active_pid, jlong(s->peers.size()),
                     s->surface_gen, s->last_ack_state, s->last_ack_status};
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
    if (kind < UMESHU_INPUT_POINTER_MOVE || kind > UMESHU_INPUT_KEY_UP) return -EINVAL;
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
    if (!dir) return nullptr;
    // Rust paths and JSON are standard UTF-8. JNI's modified UTF-8 splits supplementary characters.
    auto string_class = env->GetObjectClass(dir);
    if (!string_class) return nullptr;
    auto encode = env->GetMethodID(string_class, "getBytes", "(Ljava/lang/String;)[B");
    if (!encode) return nullptr;
    auto decode = env->GetMethodID(string_class, "<init>", "([BLjava/lang/String;)V");
    if (!decode) return nullptr;
    auto utf8 = env->NewStringUTF("UTF-8");
    if (!utf8) return nullptr;
    auto bytes = static_cast<jbyteArray>(env->CallObjectMethod(dir, encode, utf8));
    if (env->ExceptionCheck() || !bytes) return nullptr;
    std::string path(env->GetArrayLength(bytes), '\0');
    env->GetByteArrayRegion(bytes, 0, path.size(), reinterpret_cast<jbyte *>(path.data()));
    if (env->ExceptionCheck() || path.find('\0') != std::string::npos) return nullptr;
    char *json = nullptr;
    if (umeshu_profile_detect_dir_json(path.c_str(), &json) || !json) return nullptr;
    std::unique_ptr<char, decltype(&umeshu_host_free_string)> owned(json, umeshu_host_free_string);
    size_t size = strlen(json);
    if (size > INT_MAX) return nullptr;
    auto result = env->NewByteArray(jsize(size));
    if (!result) return nullptr;
    env->SetByteArrayRegion(result, 0, jsize(size), reinterpret_cast<const jbyte *>(json));
    if (env->ExceptionCheck()) return nullptr;
    return static_cast<jstring>(env->NewObject(string_class, decode, result, utf8));
#else
    (void)env;
    (void)dir;
    return nullptr;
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
