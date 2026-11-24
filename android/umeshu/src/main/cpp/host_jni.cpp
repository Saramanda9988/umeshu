#include "host_vulkan_probe.hpp"
#include "umeshu_binder.hpp"
#include "umeshu_socket.h"
#ifdef UMESHU_HAS_RUST_HOST
#include "umeshu_host.h"
#endif
#include <cmath>
#include <memory>
#include <mutex>
#include <sys/stat.h>
#include <unordered_map>

namespace {
struct Peer {
    explicit Peer(int socket) : fd(socket) {}
    ~Peer() { close(fd); }
    int fd;
    umeshu_sock_reader reader{};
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
    std::shared_ptr<Peer> peer;
    uint32_t generation = 0;
    jint width = 0, height = 0;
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
int transmit(jlong handle, uint16_t kind, const P &payload, uint32_t delivered = 0) {
    auto s = lookup(handle);
    if (!s) return -EBADF;
    std::lock_guard lock(s->mutex);
    if (!s->peer || s->closed) return -ENOTCONN;
    if (delivered && delivered < s->generation) return -ESTALE;
    int rc = umeshu_sock_send(s->peer->fd, kind, &payload, sizeof(payload));
    if (!rc && delivered) s->generation = delivered;
    return rc;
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
    std::lock_guard lock(s->mutex);
    s->closed = true;
    shutdown(s->listener, SHUT_RDWR);
    if (s->peer) shutdown(s->peer->fd, SHUT_RDWR);
}

extern "C" JNIEXPORT jint JNICALL HOST(nativeAcceptRenderer)(JNIEnv *, jobject, jlong handle,
        jint w, jint h, jint mhz, jint timeout) {
    auto s = lookup(handle);
    if (!s) return -EBADF;
    if (w <= 0 || h <= 0 || mhz < 0) return -EINVAL;
    int64_t deadline = umeshu_sock_deadline(timeout);
    int rc = umeshu_sock_wait(s->listener, POLLIN, deadline);
    if (rc <= 0) return rc ? rc : -ETIMEDOUT;
    int fd = accept4(s->listener, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0) return -errno;
    auto peer = std::make_shared<Peer>(fd);
    rc = umeshu_sock_receive(fd, &peer->reader, deadline);
    if (rc <= 0) return rc ? rc : -ETIMEDOUT;
    if (peer->reader.header.kind != UMESHU_MSG_HANDSHAKE) return -EPROTO;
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
    std::lock_guard lock(s->mutex);
    jint rect[4];
#ifdef UMESHU_HAS_RUST_HOST
    if (!umeshu_host_session_set_view_size(s->geometry, std::max(0, w), std::max(0, h), rect)) return false;
#else
    if (w <= 0 || h <= 0) { s->scale = 0; return false; }
    s->scale = std::min(double(w) / s->width, double(h) / s->height);
    rect[2] = std::clamp(jint(std::round(s->width * s->scale)), 1, w);
    rect[3] = std::clamp(jint(std::round(s->height * s->scale)), 1, h);
    rect[0] = s->left = (w - rect[2]) / 2;
    rect[1] = s->top = (h - rect[3]) / 2;
#endif
    env->SetIntArrayRegion(out, 0, 4, rect);
    return !env->ExceptionCheck();
}

extern "C" JNIEXPORT jboolean JNICALL HOST(nativeMapTouch)(JNIEnv *env, jobject, jlong handle,
        jfloat x, jfloat y, jintArray out) {
    auto s = lookup(handle);
    if (!s || !out || env->GetArrayLength(out) < 3) return false;
    std::lock_guard lock(s->mutex);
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
    if (peer->reader.header.kind != UMESHU_MSG_SURFACE_ACK) return -EPROTO;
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
extern "C" JNIEXPORT jlong JNICALL HOST(nativeGetPageSize)(JNIEnv *, jobject) { return sysconf(_SC_PAGESIZE); }
