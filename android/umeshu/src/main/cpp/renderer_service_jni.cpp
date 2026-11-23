#include "stage0_binder.hpp"
#include "stage0_socket.h"
#include "cpu_producer.h"
#include "vk_producer.h"
#include "umeshu_stage0_tiles.h"
#include <memory>
#include <mutex>
#include <pthread.h>
#include <string>

namespace {
using ReadWindow = binder_status_t (*)(const AParcel *, ANativeWindow **);
ReadWindow read_window_api() {
    return reinterpret_cast<ReadWindow>(window_parcel_symbol("ANativeWindow_readFromParcel"));
}

template<class T> T payload(const stage0_reader &r) {
    T p;
    memcpy(&p, r.payload, sizeof(p));
    return p;
}

struct Renderer {
    explicit Renderer(int socket, std::string path) : fd(socket), turnip(std::move(path)) {}
    ~Renderer() { close(fd); }
    const int fd;
    const std::string turnip;
    pthread_t worker{};
    std::mutex mutex;
    bool stopped = false, foreground = true, announced = false, released = false;
    uint32_t generation = 0, backend = 0, flags = 0, epoch = 0;
    int32_t width = 0, height = 0, tile = -1;
    uint32_t content_width = 0, content_height = 0;
    uint64_t frame = 0;
    ANativeWindow *window = nullptr;
    cpu_producer *cpu = nullptr;
    vk_producer *vk = nullptr;

    // All window ownership, drawing and outgoing packets are serialized by mutex.
    void drop_producer() {
        cpu_producer_destroy(cpu);
        vk_producer_destroy(vk);
        cpu = nullptr;
        vk = nullptr;
    }
    void detach() {
        drop_producer();
        if (window) ANativeWindow_release(window);
        window = nullptr;
    }
    int ack(uint32_t state, int status = 0) {
        umeshu_surface_ack_payload a{1, frame, generation, state, backend, uint32_t(getpid()), tile, status};
        return stage0_send(fd, UMESHU_MSG_SURFACE_ACK, &a, sizeof(a));
    }
    int failure(int status) {
        detach();
        ack(UMESHU_SURFACE_ACK_FAILED, status);
        return status;
    }
    int draw() {
        if (!foreground || !announced || !window) return 0;
        const char *tag = cpu ? "CPU" : (flags & UMESHU_SURFACE_FLAG_USE_TURNIP) ? "VKT" : "VK";
        umeshu_stage0_frame info{tag, uint32_t(getpid()), generation, frame + 1, tile, content_width, content_height};
        int rc = cpu ? cpu_producer_render(cpu, &info) : vk_producer_render(vk, &info);
        if (rc) return failure(rc);
        ++frame;
        return ack(UMESHU_SURFACE_ACK_FRAME_PRESENTED);
    }
    int configure() {
        if (backend == UMESHU_BACKEND_GDI_SURFACE) return cpu_producer_create(&cpu, window, width, height);
        if (backend != UMESHU_BACKEND_VULKAN_SWAPCHAIN) return -EINVAL;
        bool custom = flags & UMESHU_SURFACE_FLAG_USE_TURNIP;
        if (custom && turnip.empty()) return -ENOENT;
        return vk_producer_create(&vk, window, width, height, custom ? turnip.c_str() : nullptr);
    }
    void advance(uint32_t gen) {
        detach();
        generation = gen;
        released = announced = false;
        frame = 0;
        tile = -1;
    }
    int attached() {
        int rc = ack(UMESHU_SURFACE_ACK_ATTACHED);
        return rc ? rc : draw();
    }
    int attach(ANativeWindow *incoming, int32_t gen, int32_t w, int32_t h, int32_t producer, int32_t options) {
        if (!incoming || gen <= 0 || w <= 0 || h <= 0) return -EINVAL;
        std::lock_guard lock(mutex);
        if (stopped) return -ENOTCONN;
        if (uint32_t(gen) < generation || (uint32_t(gen) == generation && released)) return -ESTALE;
        if (uint32_t(gen) > generation) advance(gen);
        if (announced && (w != width || h != height || uint32_t(producer) != backend || uint32_t(options) != flags)) return -EPROTO;
        detach();
        ANativeWindow_acquire(incoming);
        window = incoming;
        width = w; height = h; backend = producer; flags = options;
        int rc = configure();
        if (rc) return failure(rc);
        return announced ? attached() : 0;
    }
    int release(uint32_t gen) {
        if (!gen || gen != generation) return -ESTALE;
        if (released) return 0;
        released = true;
        detach();
        return ack(UMESHU_SURFACE_ACK_RELEASED);
    }
    void delivered(const umeshu_surface_delivered_payload &p) {
        if (p.window_id != 1 || !p.surface_generation || p.surface_generation < generation) return;
        if (p.surface_generation > generation) advance(p.surface_generation);
        if (released || announced) return;
        if (!p.width || p.width > INT32_MAX || !p.height || p.height > INT32_MAX ||
            (window && (p.width != uint32_t(width) || p.height != uint32_t(height) || p.producer != backend || p.flags != flags))) {
            failure(-EPROTO);
            return;
        }
        width = p.width; height = p.height; backend = p.producer; flags = p.flags;
        announced = true;
        if (window) attached();
    }
    bool dispatch(const stage0_reader &r) {
        switch (r.header.kind) {
        case UMESHU_MSG_WINDOW_GEOMETRY: {
            auto p = payload<umeshu_window_geometry_payload>(r);
            if (p.window_id != 1) break;
            content_width = p.width;
            content_height = p.height;
            break;
        }
        case UMESHU_MSG_SURFACE_DELIVERED:
            delivered(payload<umeshu_surface_delivered_payload>(r));
            break;
        case UMESHU_MSG_SURFACE_RELEASE: {
            auto p = payload<umeshu_surface_release_payload>(r);
            if (p.window_id == 1) release(p.surface_generation);
            break;
        }
        case UMESHU_MSG_PRODUCER_SWITCH: {
            auto p = payload<umeshu_producer_switch_payload>(r);
            if (p.window_id != 1 || p.surface_generation != generation || !window || released) break;
            if (backend == p.target_producer && flags == p.flags) break;
            drop_producer();
            backend = p.target_producer;
            flags = p.flags;
            int rc = configure();
            if (rc) failure(rc); else if (announced) attached();
            break;
        }
        case UMESHU_MSG_INPUT_EVENT: {
            auto p = payload<umeshu_input_event_payload>(r);
            if ((p.window_id == 0 || p.window_id == 1) && foreground && announced && window &&
                (p.kind == UMESHU_INPUT_MOUSE_DOWN || p.kind == UMESHU_INPUT_MOUSE_UP || p.kind == UMESHU_INPUT_POINTER_MOVE)) {
                int next = umeshu_stage0_tile_at(p.x, p.y, content_width ? content_width : uint32_t(width),
                                                        content_height ? content_height : uint32_t(height));
                if (tile != next || p.kind == UMESHU_INPUT_MOUSE_DOWN) { tile = next; draw(); }
            }
            break;
        }
        case UMESHU_MSG_LIFECYCLE_CMD: {
            auto p = payload<umeshu_lifecycle_cmd_payload>(r);
            if (p.epoch < epoch) break;
            epoch = p.epoch;
            if (p.command == UMESHU_LIFECYCLE_REQUEST_SHUTDOWN) {
                if (window) release(generation);
                return false;
            }
            if (p.command == UMESHU_LIFECYCLE_PREPARE_BACKGROUND) foreground = false;
            if (p.command == UMESHU_LIFECYCLE_RESUME_FOREGROUND && !foreground) { foreground = true; draw(); }
            break;
        }
        default: return false;
        }
        return true;
    }
    static void *run(void *arg) {
        auto &s = *static_cast<Renderer *>(arg);
        stage0_reader r{};
        // Kotlin calls accept only after startSession returns to the host process.
        if (stage0_receive(s.fd, &r, stage0_deadline(5000)) == 1 && r.header.kind == UMESHU_MSG_HANDSHAKE_ACK) {
            while (stage0_receive(s.fd, &r, -1) == 1) {
                std::lock_guard lock(s.mutex);
                if (s.stopped || !s.dispatch(r)) break;
            }
        }
        std::lock_guard lock(s.mutex);
        s.stopped = true;
        s.detach();
        shutdown(s.fd, SHUT_RDWR);
        return nullptr;
    }
};

std::mutex session_lock;
std::shared_ptr<Renderer> current;
std::shared_ptr<Renderer> session() { std::lock_guard lock(session_lock); return current; }

using Endpoint = std::weak_ptr<Renderer>;
binder_status_t transact(AIBinder *binder, transaction_code_t code, const AParcel *in, AParcel *out) {
    auto read_window = read_window_api();
    if (code == TX_PING_RENDERER) {
        binder_status_t rc = AParcel_writeInt32(out, getpid());
        return rc == STATUS_OK ? AParcel_writeInt32(out, read_window != nullptr) : rc;
    }
    if (code != TX_DELIVER_NATIVE_WINDOW) return STATUS_UNKNOWN_TRANSACTION;
    int32_t v[5];
    binder_status_t rc = read_window_parameters(in, v);
    if (rc != STATUS_OK) return rc;
    int status = -ENOTSUP;
    if (read_window) {
        ANativeWindow *window = nullptr;
        rc = read_window(in, &window);
        if (rc != STATUS_OK) return rc;
        auto s = static_cast<Endpoint *>(AIBinder_getUserData(binder))->lock();
        status = s ? s->attach(window, v[0], v[1], v[2], v[3], v[4]) : -ENOTCONN;
        if (window) ANativeWindow_release(window);
    }
    rc = AParcel_writeInt32(out, status);
    return rc == STATUS_OK ? AParcel_writeInt32(out, getpid()) : rc;
}
}

#define RENDERER(method) Java_io_umeshu_runtime_Stage0RendererNative_##method
extern "C" JNIEXPORT jint JNICALL RENDERER(nativeGetPid)(JNIEnv *, jobject) { return getpid(); }
extern "C" JNIEXPORT jobject JNICALL RENDERER(nativeCreateAIBinderEndpoint)(JNIEnv *env, jobject, jstring, jstring) {
    auto s = session();
    if (!s) return nullptr;
    static const auto *clazz = AIBinder_Class_define(RECEIVER_DESCRIPTOR, [](void *p) -> void * { return p; },
        [](void *p) { delete static_cast<Endpoint *>(p); }, transact);
    if (!clazz) return nullptr;
    auto data = std::make_unique<Endpoint>(s);
    AIBinder *binder = AIBinder_new(clazz, data.get());
    if (!binder) return nullptr;
    data.release(); // Owned by the Binder class destructor.
    jobject result = AIBinder_toJavaBinder(env, binder);
    AIBinder_decStrong(binder);
    return result;
}
extern "C" JNIEXPORT jboolean JNICALL RENDERER(nativeStartControlLoop)(JNIEnv *env, jobject, jstring socket, jstring driver) {
    if (!socket) return false;
    std::lock_guard lock(session_lock);
    if (current) return false;
    const char *path = env->GetStringUTFChars(socket, nullptr);
    if (!path) return false;
    int fd = stage0_connect(path);
    env->ReleaseStringUTFChars(socket, path);
    if (fd < 0) return false;
    std::string turnip;
    if (driver) {
        const char *chars = env->GetStringUTFChars(driver, nullptr);
        if (!chars) { close(fd); return false; }
        turnip = chars;
        env->ReleaseStringUTFChars(driver, chars);
    }
    auto s = std::make_shared<Renderer>(fd, std::move(turnip));
    umeshu_handshake_payload hello{uint32_t(getpid()), UMESHU_ROLE_STAGE0_RENDERER};
    if (stage0_send(fd, UMESHU_MSG_HANDSHAKE, &hello, sizeof(hello))) return false;
    if (pthread_create(&s->worker, nullptr, Renderer::run, s.get())) return false;
    current = s;
    return true;
}
extern "C" JNIEXPORT jint JNICALL RENDERER(nativeDeliverJavaSurface)(JNIEnv *env, jobject, jobject surface,
        jint gen, jint w, jint h, jint producer, jint flags) {
    auto s = session();
    if (!s || !surface) return -EINVAL;
    auto *window = ANativeWindow_fromSurface(env, surface);
    if (!window) return -EINVAL;
    int rc = s->attach(window, gen, w, h, producer, flags);
    ANativeWindow_release(window);
    return rc;
}
extern "C" JNIEXPORT jint JNICALL RENDERER(nativeReleaseSurface)(JNIEnv *, jobject, jint generation, jint) {
    auto s = session();
    if (!s) return -ENOTCONN;
    std::lock_guard lock(s->mutex);
    return s->release(generation);
}
extern "C" JNIEXPORT void JNICALL RENDERER(nativeShutdown)(JNIEnv *, jobject) {
    std::lock_guard lock(session_lock);
    if (!current) return;
    shutdown(current->fd, SHUT_RDWR);
    pthread_join(current->worker, nullptr);
    current.reset();
}
