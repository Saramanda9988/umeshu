// Self-contained Android Vulkan ICD loader and WSI shim for Turnip.
// Runs inside the game process: no signal handlers, no extra runtime dependencies.

#define VK_USE_PLATFORM_ANDROID_KHR
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <android/hardware_buffer.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "umeshu_hwvulkan.h"
#include "umeshu_socket.h"
#include "frame_policy.hpp"

namespace {

constexpr const char *kLogTag = "umeshu_vk_loader";

// ABI-exact internal copies of AOSP native_handle_t, android_native_base_t,
// ANativeWindowBuffer (nativebase.h API 26+), and ANativeWindow (system/window.h).
// Distinct names prevent conflicts with NDK <android/native_window.h>.
struct UmeshuNativeHandle {
    int version;
    int numFds;
    int numInts;
    int data[1];
};

struct UmeshuNativeBase {
    int magic;
    int version;
    void *reserved[4];
    void (*incRef)(UmeshuNativeBase *base);
    void (*decRef)(UmeshuNativeBase *base);
};

struct UmeshuNativeWindowBuffer {
    UmeshuNativeBase common;
    int width;
    int height;
    int stride;
    int format;
    int usage_deprecated;
    uintptr_t layerCount;
    void *reserved[1];
    const UmeshuNativeHandle *handle;
    uint64_t usage;
    void *reserved_proc[8 - (sizeof(uint64_t) / sizeof(void *))];
};

struct UmeshuNativeWindow {
    UmeshuNativeBase common;
    uint32_t flags;
    int minSwapInterval;
    int maxSwapInterval;
    float xdpi;
    float ydpi;
    intptr_t oem[4];
    int (*setSwapInterval)(UmeshuNativeWindow *window, int interval);
    int (*dequeueBuffer_DEPRECATED)(UmeshuNativeWindow *window, UmeshuNativeWindowBuffer **buffer);
    int (*lockBuffer_DEPRECATED)(UmeshuNativeWindow *window, UmeshuNativeWindowBuffer *buffer);
    int (*queueBuffer_DEPRECATED)(UmeshuNativeWindow *window, UmeshuNativeWindowBuffer *buffer);
    int (*query)(const UmeshuNativeWindow *window, int what, int *value);
    int (*perform)(UmeshuNativeWindow *window, int operation, ...);
    int (*cancelBuffer_DEPRECATED)(UmeshuNativeWindow *window, UmeshuNativeWindowBuffer *buffer);
    int (*dequeueBuffer)(UmeshuNativeWindow *window, UmeshuNativeWindowBuffer **buffer, int *fenceFd);
    int (*queueBuffer)(UmeshuNativeWindow *window, UmeshuNativeWindowBuffer *buffer, int fenceFd);
    int (*cancelBuffer)(UmeshuNativeWindow *window, UmeshuNativeWindowBuffer *buffer, int fenceFd);
};

#if defined(__LP64__)
static_assert(sizeof(UmeshuNativeBase) == 56, "android_native_base_t 64-bit size");
static_assert(offsetof(UmeshuNativeWindowBuffer, handle) == 96, "ANativeWindowBuffer::handle offset");
static_assert(offsetof(UmeshuNativeWindowBuffer, usage) == 104, "ANativeWindowBuffer::usage offset");
static_assert(sizeof(UmeshuNativeWindowBuffer) == 168, "ANativeWindowBuffer 64-bit size");
#endif

// AOSP / Mesa VK_ANDROID_native_buffer ABI (spec version 11).
constexpr const char *kAndroidNativeBufferExt = "VK_ANDROID_native_buffer";
// External video AHardwareBuffer sampling extensions & entry points (must pass through untouched).
constexpr const char *kExternalMemoryAhbExt = "VK_ANDROID_external_memory_android_hardware_buffer";
constexpr const char *kSamplerYcbcrConversionExt = "VK_KHR_sampler_ycbcr_conversion";
constexpr const char *kFnGetAhbProperties = "vkGetAndroidHardwareBufferPropertiesANDROID";
constexpr const char *kFnGetMemoryAhb = "vkGetMemoryAndroidHardwareBufferANDROID";

// Bitmask returned by `umeshu_vk_query_external_ahb_support()`.
constexpr uint32_t kAhbSupportExtExternalMemory = 1u << 0;
constexpr uint32_t kAhbSupportExtSamplerYcbcr = 1u << 1;
constexpr uint32_t kAhbSupportFnGetAhbProps = 1u << 2;
constexpr uint32_t kAhbSupportFnGetMemoryAhb = 1u << 3;

constexpr VkStructureType kStructureTypeNativeBufferAndroid =
    static_cast<VkStructureType>(1000010000);

struct UmeshuVkNativeBufferUsage2ANDROID {
    uint64_t consumer;
    uint64_t producer;
};

struct UmeshuVkNativeBufferANDROID {
    VkStructureType sType;
    const void *pNext;
    const UmeshuNativeHandle *handle;
    int stride;
    int format;
    int usage;
    UmeshuVkNativeBufferUsage2ANDROID usage2;
    uint64_t usage3;
    struct AHardwareBuffer *ahb;
};

using PFN_vkGetSwapchainGrallocUsageANDROID = VkResult (VKAPI_PTR *)(
    VkDevice device, VkFormat format, VkImageUsageFlags imageUsage, int *grallocUsage);
using PFN_vkGetSwapchainGrallocUsage2ANDROID = VkResult (VKAPI_PTR *)(
    VkDevice device, VkFormat format, VkImageUsageFlags imageUsage,
    VkFlags swapchainImageUsage, uint64_t *grallocConsumerUsage, uint64_t *grallocProducerUsage);
using PFN_vkAcquireImageANDROID = VkResult (VKAPI_PTR *)(
    VkDevice device, VkImage image, int nativeFenceFd, VkSemaphore semaphore, VkFence fence);
using PFN_vkQueueSignalReleaseImageANDROID = VkResult (VKAPI_PTR *)(
    VkQueue queue, uint32_t waitSemaphoreCount, const VkSemaphore *pWaitSemaphores,
    VkImage image, int *pNativeFenceFd);
using PFN_vk_icdNegotiateLoaderICDInterfaceVersion = VkResult (VKAPI_PTR *)(uint32_t *pSupportedVersion);

// ANativeWindow query / perform opcodes matching system/window.h and umeshu_bridge.c.
constexpr int kNwQueryWidth = 0;
constexpr int kNwQueryHeight = 1;
constexpr int kNwQueryFormat = 2;
constexpr int kNwQueryMinUndequeuedBuffers = 3;
constexpr int kNwQueryDefaultWidth = 6;
constexpr int kNwQueryDefaultHeight = 7;
constexpr int kNwQueryConsumerUsageBits = 10;
constexpr int kNwQueryIsValid = 17;
constexpr int kNwQueryMaxBufferCount = 21;

constexpr int kNwPerformSetUsage = 0;
constexpr int kNwPerformSetBufferCount = 4;
constexpr int kNwPerformSetBuffersDimensions = 8;
constexpr int kNwPerformSetBuffersFormat = 9;
constexpr int kNwPerformApiConnect = 13;
constexpr int kNwPerformApiDisconnect = 14;
constexpr int kNwPerformSetUsage64 = 30;
constexpr int kNwApiEgl = 1;

constexpr int kHalFormatRgba8888 = 1;
constexpr int kHalFormatBgra8888 = 5;

constexpr uint64_t kAhbUsageCpuReadOften = 3ULL;
constexpr uint64_t kAhbUsageCpuWriteRarely = 2ULL << 4;
constexpr uint64_t kAhbUsageGpuSampledImage = 1ULL << 8;
constexpr uint64_t kAhbUsageGpuFramebuffer = 1ULL << 9;
constexpr uint64_t kAhbUsageComposerOverlay = 1ULL << 11;

constexpr uint32_t kMinSwapchainImages = 4;
constexpr uint32_t kMaxSwapchainImages = 8;
constexpr int kFenceTimeoutMs = 1000;
constexpr int64_t kMinSlotReuseNs = 34000000LL; // ~2 display refresh intervals at 60Hz

int64_t monotonic_now_ns() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

void sleep_until_monotonic_ns(int64_t target_ns) {
    const int64_t now = monotonic_now_ns();
    if (target_ns <= now) return;
#if defined(__ANDROID__) || defined(__linux__)
    struct timespec ts{
        static_cast<time_t>(target_ns / 1000000000LL),
        static_cast<long>(target_ns % 1000000000LL),
    };
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
#else
    const int64_t rem = target_ns - now;
    struct timespec ts{
        static_cast<time_t>(rem / 1000000000LL),
        static_cast<long>(rem % 1000000000LL),
    };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
#endif
}

bool parse_target_fps_str(const char *str, uint32_t &out_fps) {
    if (!str || !str[0]) return false;
    char *end = nullptr;
    long parsed = std::strtol(str, &end, 10);
    if (end == str || parsed < 0) return false;
    out_fps = (parsed == 0) ? 0u : static_cast<uint32_t>(std::clamp<long>(parsed, 15, 120));
    return true;
}

uint32_t resolve_target_fps() {
    uint32_t fps = 60;
    const char *env = std::getenv("UMESHU_TARGET_FPS");
    if (parse_target_fps_str(env, fps)) return fps;
    return 60;
}

// Return zero only for a clean signal. Interruptions share one timeout budget.
int wait_sync_fd(int fd, int timeout_ms) {
    if (fd < 0) return -EBADF;
    const int64_t deadline = monotonic_now_ns() + static_cast<int64_t>(timeout_ms) * 1000000;
    struct pollfd pfd{fd, POLLIN, 0};
    for (;;) {
        const int64_t left = deadline - monotonic_now_ns();
        if (left <= 0) return -ETIMEDOUT;
        const int rc = poll(&pfd, 1, static_cast<int>((left + 999999) / 1000000));
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0) return -errno;
        if (rc == 0) return -ETIMEDOUT;
        if (pfd.revents & POLLNVAL) return -EBADF;
        if (pfd.revents & (POLLERR | POLLHUP)) return -EIO;
        return (pfd.revents & POLLIN) ? 0 : -EIO;
    }
}

template <typename Handle, typename Ptr>
Handle to_vk_handle(Ptr *ptr) {
    return reinterpret_cast<Handle>(reinterpret_cast<uintptr_t>(ptr));
}

template <typename Ptr, typename Handle>
Ptr *from_vk_handle(Handle handle) {
    return reinterpret_cast<Ptr *>(static_cast<uintptr_t>(reinterpret_cast<uintptr_t>(handle)));
}

struct InstanceState {
    VkInstance instance = VK_NULL_HANDLE;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkDestroyInstance destroy_instance = nullptr;
    PFN_vkEnumeratePhysicalDevices enumerate_physical_devices = nullptr;
    PFN_vkEnumeratePhysicalDeviceGroups enumerate_physical_device_groups = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties enumerate_device_extension_properties = nullptr;
    PFN_vkCreateDevice create_device = nullptr;
};

struct DeviceState {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    InstanceState *inst = nullptr;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    PFN_vkDestroyDevice destroy_device = nullptr;
    PFN_vkDeviceWaitIdle device_wait_idle = nullptr;
    PFN_vkQueueWaitIdle queue_wait_idle = nullptr;
    PFN_vkGetDeviceQueue get_device_queue = nullptr;
    PFN_vkGetDeviceQueue2 get_device_queue2 = nullptr;
    PFN_vkCreateImage create_image = nullptr;
    PFN_vkDestroyImage destroy_image = nullptr;
    PFN_vkGetSwapchainGrallocUsageANDROID get_gralloc_usage = nullptr;
    PFN_vkGetSwapchainGrallocUsage2ANDROID get_gralloc_usage2 = nullptr;
    PFN_vkAcquireImageANDROID acquire_image_android = nullptr;
    PFN_vkQueueSignalReleaseImageANDROID queue_signal_release_image_android = nullptr;
    uint32_t external_ahb_support_flags = 0;
};

struct UmeshuSurface {
    UmeshuNativeWindow *window = nullptr;
};

struct SwapchainSlot {
    UmeshuNativeWindowBuffer *anb = nullptr;
    VkImage image = VK_NULL_HANDLE;
    int64_t reuse_after_ns = 0;
    bool dequeued = false;
};

struct FramePacer {
    uint32_t target_fps = 60;
    int64_t frame_interval_ns = 0;
    int64_t next_present_ns = 0;
    std::string target_fps_file;
    int64_t last_fps_check_ns = 0;

    void init() {
        target_fps = resolve_target_fps();
        frame_interval_ns = target_fps > 0 ? (1000000000LL / target_fps) : 0;
        next_present_ns = 0;
        last_fps_check_ns = 0;
        if (const char *fps_file = std::getenv("UMESHU_TARGET_FPS_FILE"); fps_file && fps_file[0]) {
            target_fps_file = fps_file;
            refresh_from_file(monotonic_now_ns());
        } else {
            target_fps_file.clear();
        }
    }

    void refresh_from_file(int64_t now_ns) {
        if (target_fps_file.empty()) return;
        // The host atomically replaces this tiny file. A seconds-only mtime
        // cache loses rapid updates, including transitions to unlimited FPS.
        constexpr int64_t kPollIntervalNs = 250000000LL;
        if (last_fps_check_ns != 0 && (now_ns - last_fps_check_ns) < kPollIntervalNs) return;
        last_fps_check_ns = now_ns;
        int fd = open(target_fps_file.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) return;
        char buf[32]{};
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) return;
        uint32_t fps = target_fps;
        if (parse_target_fps_str(buf, fps) && fps != target_fps) {
            target_fps = fps;
            frame_interval_ns = fps > 0 ? (1000000000LL / fps) : 0;
            next_present_ns = 0;
            __android_log_print(ANDROID_LOG_INFO, kLogTag, "updated live target_fps=%u", fps);
        }
    }

    // Computes the monotonic deadline to sleep until (or 0 if no sleep is needed)
    // and advances next_present_ns. Call under any state lock, then sleep after unlocking.
    int64_t next_deadline_ns(int64_t now_ns) {
        refresh_from_file(now_ns);
        if (frame_interval_ns <= 0) return 0;
        // Pace frames natively in the kernel (0% busy-wait) instead of DXVK's
        // x86 spin-wait FpsLimiter.
        if (next_present_ns == 0 || now_ns > next_present_ns + frame_interval_ns) {
            next_present_ns = now_ns + frame_interval_ns;
            return 0;
        }
        const int64_t deadline = (now_ns < next_present_ns) ? next_present_ns : 0;
        next_present_ns += frame_interval_ns;
        return deadline;
    }

    void pace(int64_t now_ns) {
        const int64_t deadline = next_deadline_ns(now_ns);
        if (deadline > 0) {
            sleep_until_monotonic_ns(deadline);
        }
    }
};

struct UmeshuSwapchain {
    DeviceState *dev = nullptr;
    UmeshuNativeWindow *window = nullptr;
    bool owns_window_ref = false;
    bool api_connected = false;
    bool retired = false;
    std::atomic<bool> sync_failed{false};
    uint32_t width = 0;
    uint32_t height = 0;
    FramePacer pacer;
    std::vector<SwapchainSlot> slots;
};

using PFN_ANativeWindowBuffer_getHardwareBuffer =
    struct AHardwareBuffer *(*)(UmeshuNativeWindowBuffer *anwb);
using PFN_AHardwareBuffer_to_ANativeWindowBuffer =
    UmeshuNativeWindowBuffer *(*)(const AHardwareBuffer *buffer);
using PFN_AHardwareBuffer_getNativeHandle =
    const UmeshuNativeHandle *(*)(const AHardwareBuffer *buffer);

std::once_flag g_nativewindow_once;
std::once_flag g_icd_once;
void *g_icd_handle = nullptr;
UmeshuHwVulkanDevice *g_hal_device = nullptr;
PFN_vkGetInstanceProcAddr g_icd_gipa = nullptr;
PFN_ANativeWindowBuffer_getHardwareBuffer g_anb_get_ahb = nullptr;
PFN_AHardwareBuffer_to_ANativeWindowBuffer g_ahb_to_anb = nullptr;
PFN_AHardwareBuffer_getNativeHandle g_ahb_get_native_handle = nullptr;

AHardwareBuffer *lookup_socket_window_ahb(UmeshuNativeWindow *win, UmeshuNativeWindowBuffer *anb);
bool is_socket_native_window(const UmeshuNativeWindow *win);

std::mutex g_state_mutex;
std::unordered_map<VkInstance, InstanceState *> g_instances;
std::unordered_map<VkPhysicalDevice, InstanceState *> g_phys_to_inst;
std::unordered_map<VkDevice, DeviceState *> g_devices;
std::unordered_map<VkQueue, DeviceState *> g_queue_to_dev;
std::atomic<uint32_t> g_external_ahb_support_flags{0};

bool is_external_ahb_device_proc(const char *name) {
    return std::strcmp(name, kFnGetAhbProperties) == 0 ||
           std::strcmp(name, kFnGetMemoryAhb) == 0;
}

uint32_t query_physical_device_external_ahb_exts(InstanceState *inst, VkPhysicalDevice phys) {
    if (!inst || !inst->enumerate_device_extension_properties) return 0;
    std::vector<VkExtensionProperties> exts;
    for (int attempt = 0; attempt < 8; ++attempt) {
        uint32_t count = 0;
        VkResult rc = inst->enumerate_device_extension_properties(phys, nullptr, &count, nullptr);
        if (rc != VK_SUCCESS) return 0;
        exts.resize(count);
        if (count == 0) break;
        rc = inst->enumerate_device_extension_properties(phys, nullptr, &count, exts.data());
        if (rc == VK_INCOMPLETE) continue;
        if (rc != VK_SUCCESS) return 0;
        exts.resize(count);
        break;
    }
    uint32_t flags = 0;
    for (const auto &ext : exts) {
        if (std::strcmp(ext.extensionName, kExternalMemoryAhbExt) == 0) {
            flags |= kAhbSupportExtExternalMemory;
        } else if (std::strcmp(ext.extensionName, kSamplerYcbcrConversionExt) == 0) {
            flags |= kAhbSupportExtSamplerYcbcr;
        }
    }
    return flags;
}

void init_nativewindow_symbols() {
    std::call_once(g_nativewindow_once, []() {
        if (void *nw = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL)) {
            g_anb_get_ahb = reinterpret_cast<PFN_ANativeWindowBuffer_getHardwareBuffer>(
                dlsym(nw, "ANativeWindowBuffer_getHardwareBuffer"));
            g_ahb_get_native_handle = reinterpret_cast<PFN_AHardwareBuffer_getNativeHandle>(
                dlsym(nw, "AHardwareBuffer_getNativeHandle"));
            g_ahb_to_anb = reinterpret_cast<PFN_AHardwareBuffer_to_ANativeWindowBuffer>(
                dlsym(nw, "AHardwareBuffer_to_ANativeWindowBuffer"));
            if (!g_ahb_to_anb) {
                g_ahb_to_anb = reinterpret_cast<PFN_AHardwareBuffer_to_ANativeWindowBuffer>(
                    dlsym(nw, "_ZN7android38AHardwareBuffer_to_ANativeWindowBufferEP15AHardwareBuffer"));
            }
            if (!g_ahb_to_anb) {
                g_ahb_to_anb = reinterpret_cast<PFN_AHardwareBuffer_to_ANativeWindowBuffer>(
                    dlsym(nw, "_ZN7android38AHardwareBuffer_to_ANativeWindowBufferEPK15AHardwareBuffer"));
            }
        }
    });
}

void init_icd() {
    init_nativewindow_symbols();
    std::call_once(g_icd_once, []() {
        const char *env_path = std::getenv("UMESHU_VULKAN_DRIVER");
        const char *path = (env_path && env_path[0]) ? env_path : "libvulkan_freedreno.so";
        g_icd_handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!g_icd_handle) {
            const char *err = dlerror();
            __android_log_print(ANDROID_LOG_ERROR, kLogTag, "dlopen(%s) failed: %s",
                                path, err ? err : "unknown error");
            return;
        }

        auto negotiate = reinterpret_cast<PFN_vk_icdNegotiateLoaderICDInterfaceVersion>(
            dlsym(g_icd_handle, "vk_icdNegotiateLoaderICDInterfaceVersion"));
        if (negotiate) {
            uint32_t ver = 5;
            VkResult rc = negotiate(&ver);
            __android_log_print(ANDROID_LOG_INFO, kLogTag,
                                "negotiated ICD interface version=%u rc=%d", ver, static_cast<int>(rc));
        }

        g_icd_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            dlsym(g_icd_handle, "vk_icdGetInstanceProcAddr"));
        if (!g_icd_gipa) {
            g_icd_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                dlsym(g_icd_handle, "vkGetInstanceProcAddr"));
        }
        if (!g_icd_gipa) {
            auto *hal_mod = reinterpret_cast<UmeshuHwVulkanModule *>(dlsym(g_icd_handle, "HMI"));
            if (hal_mod && hal_mod->common.methods && hal_mod->common.methods->open) {
                UmeshuHwDevice *raw_dev = nullptr;
                int open_rc = hal_mod->common.methods->open(&hal_mod->common, "vk0", &raw_dev);
                if (open_rc == 0 && raw_dev) {
                    auto *vk_dev = reinterpret_cast<UmeshuHwVulkanDevice *>(raw_dev);
                    g_hal_device = vk_dev;
                    g_icd_gipa = vk_dev->GetInstanceProcAddr;
                    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                                        "opened Android Vulkan HAL '%s' (%s)",
                                        hal_mod->common.name ? hal_mod->common.name : "?",
                                        path);
                } else {
                    __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                        "Android Vulkan HAL HMI open(vk0) failed for %s: rc=%d",
                                        path, open_rc);
                }
            }
        }
        if (!g_icd_gipa) {
            __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                "ICD %s exports neither vk_icdGetInstanceProcAddr, vkGetInstanceProcAddr, nor HMI",
                                path);
        } else {
            __android_log_print(ANDROID_LOG_INFO, kLogTag, "loaded Vulkan ICD %s", path);
        }
    });
}

InstanceState *find_instance(VkInstance instance) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    auto it = g_instances.find(instance);
    return it == g_instances.end() ? nullptr : it->second;
}

InstanceState *find_instance_for_phys(VkPhysicalDevice phys) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    auto it = g_phys_to_inst.find(phys);
    return it == g_phys_to_inst.end() ? nullptr : it->second;
}

DeviceState *find_device(VkDevice device) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    auto it = g_devices.find(device);
    return it == g_devices.end() ? nullptr : it->second;
}

DeviceState *find_device_for_queue(VkQueue queue) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    auto it = g_queue_to_dev.find(queue);
    return it == g_queue_to_dev.end() ? nullptr : it->second;
}

void append_extension_if_missing(std::vector<VkExtensionProperties> &exts,
                                 const char *name,
                                 uint32_t spec_version) {
    for (const auto &ext : exts) {
        if (std::strcmp(ext.extensionName, name) == 0) return;
    }
    VkExtensionProperties prop{};
    std::strncpy(prop.extensionName, name, VK_MAX_EXTENSION_NAME_SIZE - 1);
    prop.extensionName[VK_MAX_EXTENSION_NAME_SIZE - 1] = '\0';
    prop.specVersion = spec_version;
    exts.push_back(prop);
}

VkResult query_icd_instance_extensions(std::vector<VkExtensionProperties> &out) {
    out.clear();
    if (!g_icd_gipa) return VK_ERROR_INITIALIZATION_FAILED;
    auto fn = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        g_icd_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    if (!fn) return VK_SUCCESS;
    for (int attempt = 0; attempt < 8; ++attempt) {
        uint32_t count = 0;
        VkResult rc = fn(nullptr, &count, nullptr);
        if (rc != VK_SUCCESS) return rc;
        out.resize(count);
        if (count == 0) return VK_SUCCESS;
        rc = fn(nullptr, &count, out.data());
        if (rc == VK_INCOMPLETE) continue;
        if (rc == VK_SUCCESS) out.resize(count);
        return rc;
    }
    return VK_INCOMPLETE;
}

bool is_synthetic_instance_extension(const char *name) {
    return std::strcmp(name, VK_KHR_SURFACE_EXTENSION_NAME) == 0 ||
           std::strcmp(name, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME) == 0 ||
           std::strcmp(name, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME) == 0 ||
           std::strcmp(name, "VK_EXT_surface_maintenance1") == 0;
}

bool is_synthetic_device_extension(const char *name) {
    return std::strcmp(name, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0 ||
           std::strcmp(name, VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_EXTENSION_NAME) == 0;
}

int vk_format_to_hal_format(VkFormat format) {
    switch (format) {
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
        return kHalFormatBgra8888;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    default:
        return kHalFormatRgba8888;
    }
}

void query_window_extent(const UmeshuNativeWindow *window, uint32_t &out_w, uint32_t &out_h) {
    int w = 0, h = 0;
    if (window && window->query) {
        if (window->query(window, kNwQueryDefaultWidth, &w) != 0 || w <= 0) {
            window->query(window, kNwQueryWidth, &w);
        }
        if (window->query(window, kNwQueryDefaultHeight, &h) != 0 || h <= 0) {
            window->query(window, kNwQueryHeight, &h);
        }
    }
    out_w = w > 0 ? static_cast<uint32_t>(w) : 1280u;
    out_h = h > 0 ? static_cast<uint32_t>(h) : 720u;
}

void fill_surface_capabilities(const UmeshuSurface *surf, VkSurfaceCapabilitiesKHR *caps) {
    uint32_t w = 1280, h = 720;
    int min_undequeued = 1;
    int max_buffers = static_cast<int>(kMaxSwapchainImages);
    if (surf && surf->window) {
        query_window_extent(surf->window, w, h);
        if (surf->window->query) {
            int val = 0;
            if (surf->window->query(surf->window, kNwQueryMinUndequeuedBuffers, &val) == 0 && val >= 0) {
                min_undequeued = val;
            }
            if (surf->window->query(surf->window, kNwQueryMaxBufferCount, &val) == 0 && val > 0) {
                max_buffers = val;
            }
        }
    }
    const uint32_t min_images = std::max<uint32_t>(kMinSwapchainImages, static_cast<uint32_t>(min_undequeued + 1));
    const uint32_t max_images = std::max<uint32_t>(min_images, static_cast<uint32_t>(max_buffers));

    caps->minImageCount = min_images;
    caps->maxImageCount = max_images;
    caps->currentExtent = {w, h};
    caps->minImageExtent = {1, 1};
    caps->maxImageExtent = {std::max<uint32_t>(w, 4096u), std::max<uint32_t>(h, 4096u)};
    caps->maxImageArrayLayers = 1;
    caps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    caps->supportedCompositeAlpha =
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR | VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    caps->supportedUsageFlags =
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
        VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_STORAGE_BIT |
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
}

const VkImageFormatListCreateInfo *find_format_list_info(const void *pNext) {
    const auto *cur = static_cast<const VkBaseInStructure *>(pNext);
    while (cur) {
        if (cur->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO) {
            return reinterpret_cast<const VkImageFormatListCreateInfo *>(cur);
        }
        cur = cur->pNext;
    }
    return nullptr;
}

// ---------- Instance / Global Shims ----------

VKAPI_ATTR VkResult VKAPI_CALL shim_vkEnumerateInstanceLayerProperties(
    uint32_t *pPropertyCount, VkLayerProperties * /*pProperties*/) {
    if (!pPropertyCount) return VK_ERROR_INITIALIZATION_FAILED;
    *pPropertyCount = 0;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkEnumerateDeviceLayerProperties(
    VkPhysicalDevice /*physicalDevice*/, uint32_t *pPropertyCount, VkLayerProperties * /*pProperties*/) {
    if (!pPropertyCount) return VK_ERROR_INITIALIZATION_FAILED;
    *pPropertyCount = 0;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkEnumerateInstanceExtensionProperties(
    const char *pLayerName, uint32_t *pPropertyCount, VkExtensionProperties *pProperties) {
    init_icd();
    if (!pPropertyCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (!g_icd_gipa) return VK_ERROR_INITIALIZATION_FAILED;

    if (pLayerName != nullptr) {
        auto fn = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
            g_icd_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
        return fn ? fn(pLayerName, pPropertyCount, pProperties) : VK_ERROR_LAYER_NOT_PRESENT;
    }

    std::vector<VkExtensionProperties> exts;
    VkResult rc = query_icd_instance_extensions(exts);
    if (rc != VK_SUCCESS) return rc;

    append_extension_if_missing(exts, VK_KHR_SURFACE_EXTENSION_NAME, 25);
    append_extension_if_missing(exts, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME, 6);
    append_extension_if_missing(exts, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME, 1);

    if (!pProperties) {
        *pPropertyCount = static_cast<uint32_t>(exts.size());
        return VK_SUCCESS;
    }
    const uint32_t capacity = *pPropertyCount;
    const uint32_t to_copy = std::min<uint32_t>(capacity, static_cast<uint32_t>(exts.size()));
    if (to_copy > 0) {
        std::memcpy(pProperties, exts.data(), to_copy * sizeof(VkExtensionProperties));
    }
    *pPropertyCount = to_copy;
    return to_copy < exts.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkCreateInstance(
    const VkInstanceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkInstance *pInstance) {
    init_icd();
    if (!g_icd_gipa || !pCreateInfo || !pInstance) return VK_ERROR_INITIALIZATION_FAILED;

    auto icd_create = reinterpret_cast<PFN_vkCreateInstance>(
        g_icd_gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!icd_create) return VK_ERROR_INITIALIZATION_FAILED;

    std::vector<VkExtensionProperties> icd_exts;
    query_icd_instance_extensions(icd_exts);
    std::unordered_set<std::string> native_exts;
    native_exts.reserve(icd_exts.size());
    for (const auto &ext : icd_exts) native_exts.emplace(ext.extensionName);

    std::vector<const char *> filtered_exts;
    filtered_exts.reserve(pCreateInfo->enabledExtensionCount);
    for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {
        const char *name = pCreateInfo->ppEnabledExtensionNames[i];
        if (!name) continue;
        if (is_synthetic_instance_extension(name) && native_exts.find(name) == native_exts.end()) {
            continue;
        }
        filtered_exts.push_back(name);
    }

    VkInstanceCreateInfo ci = *pCreateInfo;
    ci.enabledLayerCount = 0;
    ci.ppEnabledLayerNames = nullptr;
    ci.enabledExtensionCount = static_cast<uint32_t>(filtered_exts.size());
    ci.ppEnabledExtensionNames = filtered_exts.empty() ? nullptr : filtered_exts.data();

    VkResult rc = icd_create(&ci, pAllocator, pInstance);
    if (rc != VK_SUCCESS) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ICD vkCreateInstance failed: %d", static_cast<int>(rc));
        return rc;
    }

    auto *state = new InstanceState();
    state->instance = *pInstance;
    state->gipa = g_icd_gipa;
    state->destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(
        g_icd_gipa(*pInstance, "vkDestroyInstance"));
    state->enumerate_physical_devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        g_icd_gipa(*pInstance, "vkEnumeratePhysicalDevices"));
    state->enumerate_physical_device_groups = reinterpret_cast<PFN_vkEnumeratePhysicalDeviceGroups>(
        g_icd_gipa(*pInstance, "vkEnumeratePhysicalDeviceGroups"));
    if (!state->enumerate_physical_device_groups) {
        state->enumerate_physical_device_groups = reinterpret_cast<PFN_vkEnumeratePhysicalDeviceGroups>(
            g_icd_gipa(*pInstance, "vkEnumeratePhysicalDeviceGroupsKHR"));
    }
    state->enumerate_device_extension_properties = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        g_icd_gipa(*pInstance, "vkEnumerateDeviceExtensionProperties"));
    state->create_device = reinterpret_cast<PFN_vkCreateDevice>(
        g_icd_gipa(*pInstance, "vkCreateDevice"));

    {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_instances[*pInstance] = state;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL shim_vkDestroyInstance(
    VkInstance instance, const VkAllocationCallbacks *pAllocator) {
    if (instance == VK_NULL_HANDLE) return;
    InstanceState *state = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        auto it = g_instances.find(instance);
        if (it != g_instances.end()) {
            state = it->second;
            g_instances.erase(it);
            for (auto pit = g_phys_to_inst.begin(); pit != g_phys_to_inst.end(); ) {
                if (pit->second == state) pit = g_phys_to_inst.erase(pit);
                else ++pit;
            }
        }
    }
    if (state) {
        if (state->destroy_instance) state->destroy_instance(instance, pAllocator);
        delete state;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkEnumeratePhysicalDevices(
    VkInstance instance, uint32_t *pPhysicalDeviceCount, VkPhysicalDevice *pPhysicalDevices) {
    InstanceState *inst = find_instance(instance);
    if (!inst || !inst->enumerate_physical_devices) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult rc = inst->enumerate_physical_devices(instance, pPhysicalDeviceCount, pPhysicalDevices);
    if ((rc == VK_SUCCESS || rc == VK_INCOMPLETE) && pPhysicalDevices && pPhysicalDeviceCount) {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        for (uint32_t i = 0; i < *pPhysicalDeviceCount; ++i) {
            g_phys_to_inst[pPhysicalDevices[i]] = inst;
        }
    }
    return rc;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkEnumeratePhysicalDeviceGroups(
    VkInstance instance,
    uint32_t *pPhysicalDeviceGroupCount,
    VkPhysicalDeviceGroupProperties *pPhysicalDeviceGroupProperties) {
    InstanceState *inst = find_instance(instance);
    if (!inst || !inst->enumerate_physical_device_groups) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult rc = inst->enumerate_physical_device_groups(
        instance, pPhysicalDeviceGroupCount, pPhysicalDeviceGroupProperties);
    if ((rc == VK_SUCCESS || rc == VK_INCOMPLETE) &&
        pPhysicalDeviceGroupProperties && pPhysicalDeviceGroupCount) {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        for (uint32_t g = 0; g < *pPhysicalDeviceGroupCount; ++g) {
            const auto &group = pPhysicalDeviceGroupProperties[g];
            for (uint32_t i = 0; i < group.physicalDeviceCount; ++i) {
                g_phys_to_inst[group.physicalDevices[i]] = inst;
            }
        }
    }
    return rc;
}

// ---------- Device Shims ----------

VKAPI_ATTR VkResult VKAPI_CALL shim_vkEnumerateDeviceExtensionProperties(
    VkPhysicalDevice physicalDevice,
    const char *pLayerName,
    uint32_t *pPropertyCount,
    VkExtensionProperties *pProperties) {
    if (!pPropertyCount) return VK_ERROR_INITIALIZATION_FAILED;
    InstanceState *inst = find_instance_for_phys(physicalDevice);
    if (!inst || !inst->enumerate_device_extension_properties) return VK_ERROR_INITIALIZATION_FAILED;

    if (pLayerName != nullptr) {
        return inst->enumerate_device_extension_properties(
            physicalDevice, pLayerName, pPropertyCount, pProperties);
    }

    std::vector<VkExtensionProperties> exts;
    for (int attempt = 0; attempt < 8; ++attempt) {
        uint32_t count = 0;
        VkResult rc = inst->enumerate_device_extension_properties(physicalDevice, nullptr, &count, nullptr);
        if (rc != VK_SUCCESS) return rc;
        exts.resize(count);
        if (count == 0) break;
        rc = inst->enumerate_device_extension_properties(physicalDevice, nullptr, &count, exts.data());
        if (rc == VK_INCOMPLETE) continue;
        if (rc != VK_SUCCESS) return rc;
        exts.resize(count);
        break;
    }

    append_extension_if_missing(exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME, 70);
    append_extension_if_missing(exts, VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_EXTENSION_NAME, 1);

    if (!pProperties) {
        *pPropertyCount = static_cast<uint32_t>(exts.size());
        return VK_SUCCESS;
    }
    const uint32_t capacity = *pPropertyCount;
    const uint32_t to_copy = std::min<uint32_t>(capacity, static_cast<uint32_t>(exts.size()));
    if (to_copy > 0) {
        std::memcpy(pProperties, exts.data(), to_copy * sizeof(VkExtensionProperties));
    }
    *pPropertyCount = to_copy;
    return to_copy < exts.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkCreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkDevice *pDevice) {
    InstanceState *inst = find_instance_for_phys(physicalDevice);
    if (!inst || !inst->create_device || !pCreateInfo || !pDevice) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    bool swapchain_requested = false;
    bool anb_present = false;
    bool external_ahb_requested = false;
    bool ycbcr_requested = false;
    std::vector<const char *> filtered_exts;
    filtered_exts.reserve(pCreateInfo->enabledExtensionCount + 1);
    for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {
        const char *name = pCreateInfo->ppEnabledExtensionNames[i];
        if (!name) continue;
        if (is_synthetic_device_extension(name)) {
            swapchain_requested = true;
            continue;
        }
        if (std::strcmp(name, kAndroidNativeBufferExt) == 0) {
            if (anb_present) continue;
            anb_present = true;
        } else if (std::strcmp(name, kExternalMemoryAhbExt) == 0) {
            external_ahb_requested = true;
        } else if (std::strcmp(name, kSamplerYcbcrConversionExt) == 0) {
            ycbcr_requested = true;
        }
        filtered_exts.push_back(name);
    }
    if (swapchain_requested && !anb_present) {
        filtered_exts.push_back(kAndroidNativeBufferExt);
    }

    VkDeviceCreateInfo ci = *pCreateInfo;
    ci.enabledLayerCount = 0;
    ci.ppEnabledLayerNames = nullptr;
    ci.enabledExtensionCount = static_cast<uint32_t>(filtered_exts.size());
    ci.ppEnabledExtensionNames = filtered_exts.empty() ? nullptr : filtered_exts.data();

    VkResult rc = inst->create_device(physicalDevice, &ci, pAllocator, pDevice);
    if (rc != VK_SUCCESS) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "ICD vkCreateDevice failed: %d", static_cast<int>(rc));
        return rc;
    }

    auto *dev = new DeviceState();
    dev->device = *pDevice;
    dev->phys = physicalDevice;
    dev->inst = inst;
    dev->gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        inst->gipa(inst->instance, "vkGetDeviceProcAddr"));

    auto resolve = [&](const char *name) -> PFN_vkVoidFunction {
        PFN_vkVoidFunction fn = dev->gdpa ? dev->gdpa(dev->device, name) : nullptr;
        if (!fn && inst->gipa) fn = inst->gipa(inst->instance, name);
        return fn;
    };

    dev->destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(resolve("vkDestroyDevice"));
    dev->device_wait_idle = reinterpret_cast<PFN_vkDeviceWaitIdle>(resolve("vkDeviceWaitIdle"));
    dev->queue_wait_idle = reinterpret_cast<PFN_vkQueueWaitIdle>(resolve("vkQueueWaitIdle"));
    dev->get_device_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(resolve("vkGetDeviceQueue"));
    dev->get_device_queue2 = reinterpret_cast<PFN_vkGetDeviceQueue2>(resolve("vkGetDeviceQueue2"));
    dev->create_image = reinterpret_cast<PFN_vkCreateImage>(resolve("vkCreateImage"));
    dev->destroy_image = reinterpret_cast<PFN_vkDestroyImage>(resolve("vkDestroyImage"));
    dev->get_gralloc_usage = reinterpret_cast<PFN_vkGetSwapchainGrallocUsageANDROID>(
        resolve("vkGetSwapchainGrallocUsageANDROID"));
    dev->get_gralloc_usage2 = reinterpret_cast<PFN_vkGetSwapchainGrallocUsage2ANDROID>(
        resolve("vkGetSwapchainGrallocUsage2ANDROID"));
    dev->acquire_image_android = reinterpret_cast<PFN_vkAcquireImageANDROID>(
        resolve("vkAcquireImageANDROID"));
    dev->queue_signal_release_image_android = reinterpret_cast<PFN_vkQueueSignalReleaseImageANDROID>(
        resolve("vkQueueSignalReleaseImageANDROID"));

    uint32_t ahb_flags = query_physical_device_external_ahb_exts(inst, physicalDevice);
    if (external_ahb_requested) ahb_flags |= kAhbSupportExtExternalMemory;
    if (ycbcr_requested) ahb_flags |= kAhbSupportExtSamplerYcbcr;
    if (resolve(kFnGetAhbProperties) != nullptr) ahb_flags |= kAhbSupportFnGetAhbProps;
    if (resolve(kFnGetMemoryAhb) != nullptr) ahb_flags |= kAhbSupportFnGetMemoryAhb;
    dev->external_ahb_support_flags = ahb_flags;
    g_external_ahb_support_flags.store(ahb_flags, std::memory_order_release);
    if (external_ahb_requested &&
        ((ahb_flags & (kAhbSupportFnGetAhbProps | kAhbSupportFnGetMemoryAhb)) !=
         (kAhbSupportFnGetAhbProps | kAhbSupportFnGetMemoryAhb))) {
        __android_log_print(ANDROID_LOG_WARN, kLogTag,
                            "ICD enabled %s but missing AHB entry points (flags=0x%x)",
                            kExternalMemoryAhbExt, ahb_flags);
    } else if (external_ahb_requested || ycbcr_requested) {
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "external AHB passthrough active (flags=0x%x)", ahb_flags);
    }

    {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_devices[*pDevice] = dev;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL shim_vkDestroyDevice(
    VkDevice device, const VkAllocationCallbacks *pAllocator) {
    if (device == VK_NULL_HANDLE) return;
    DeviceState *dev = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        auto it = g_devices.find(device);
        if (it != g_devices.end()) {
            dev = it->second;
            g_devices.erase(it);
            for (auto qit = g_queue_to_dev.begin(); qit != g_queue_to_dev.end(); ) {
                if (qit->second == dev) qit = g_queue_to_dev.erase(qit);
                else ++qit;
            }
        }
    }
    if (dev) {
        if (dev->destroy_device) dev->destroy_device(device, pAllocator);
        delete dev;
    }
}

VKAPI_ATTR void VKAPI_CALL shim_vkGetDeviceQueue(
    VkDevice device, uint32_t queueFamilyIndex, uint32_t queueIndex, VkQueue *pQueue) {
    DeviceState *dev = find_device(device);
    if (!dev || !dev->get_device_queue) return;
    dev->get_device_queue(device, queueFamilyIndex, queueIndex, pQueue);
    if (pQueue && *pQueue != VK_NULL_HANDLE) {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_queue_to_dev[*pQueue] = dev;
    }
}

VKAPI_ATTR void VKAPI_CALL shim_vkGetDeviceQueue2(
    VkDevice device, const VkDeviceQueueInfo2 *pQueueInfo, VkQueue *pQueue) {
    DeviceState *dev = find_device(device);
    if (!dev || !dev->get_device_queue2) return;
    dev->get_device_queue2(device, pQueueInfo, pQueue);
    if (pQueue && *pQueue != VK_NULL_HANDLE) {
        std::lock_guard<std::mutex> lock(g_state_mutex);
        g_queue_to_dev[*pQueue] = dev;
    }
}

// ---------- Surface Shims ----------

VKAPI_ATTR VkResult VKAPI_CALL shim_vkCreateAndroidSurfaceKHR(
    VkInstance /*instance*/,
    const VkAndroidSurfaceCreateInfoKHR *pCreateInfo,
    const VkAllocationCallbacks * /*pAllocator*/,
    VkSurfaceKHR *pSurface) {
    if (!pCreateInfo || !pCreateInfo->window || !pSurface) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto *win = reinterpret_cast<UmeshuNativeWindow *>(pCreateInfo->window);
    if (win->common.incRef) win->common.incRef(&win->common);
    auto *surf = new UmeshuSurface();
    surf->window = win;
    *pSurface = to_vk_handle<VkSurfaceKHR>(surf);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL shim_vkDestroySurfaceKHR(
    VkInstance /*instance*/, VkSurfaceKHR surface, const VkAllocationCallbacks * /*pAllocator*/) {
    if (surface == VK_NULL_HANDLE) return;
    auto *surf = from_vk_handle<UmeshuSurface>(surface);
    if (surf->window && surf->window->common.decRef) {
        surf->window->common.decRef(&surf->window->common);
    }
    delete surf;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkGetPhysicalDeviceSurfaceSupportKHR(
    VkPhysicalDevice /*physicalDevice*/,
    uint32_t /*queueFamilyIndex*/,
    VkSurfaceKHR /*surface*/,
    VkBool32 *pSupported) {
    if (pSupported) *pSupported = VK_TRUE;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
    VkPhysicalDevice /*physicalDevice*/,
    VkSurfaceKHR surface,
    VkSurfaceCapabilitiesKHR *pSurfaceCapabilities) {
    if (!pSurfaceCapabilities || surface == VK_NULL_HANDLE) return VK_ERROR_SURFACE_LOST_KHR;
    const auto *surf = from_vk_handle<UmeshuSurface>(surface);
    fill_surface_capabilities(surf, pSurfaceCapabilities);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkGetPhysicalDeviceSurfaceCapabilities2KHR(
    VkPhysicalDevice /*physicalDevice*/,
    const VkPhysicalDeviceSurfaceInfo2KHR *pSurfaceInfo,
    VkSurfaceCapabilities2KHR *pSurfaceCapabilities) {
    if (!pSurfaceInfo || pSurfaceInfo->surface == VK_NULL_HANDLE || !pSurfaceCapabilities) {
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    const auto *surf = from_vk_handle<UmeshuSurface>(pSurfaceInfo->surface);
    fill_surface_capabilities(surf, &pSurfaceCapabilities->surfaceCapabilities);
    return VK_SUCCESS;
}

constexpr VkSurfaceFormatKHR kSurfaceFormats[] = {
    {VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
    {VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
};
constexpr uint32_t kSurfaceFormatCount = sizeof(kSurfaceFormats) / sizeof(kSurfaceFormats[0]);

VKAPI_ATTR VkResult VKAPI_CALL shim_vkGetPhysicalDeviceSurfaceFormatsKHR(
    VkPhysicalDevice /*physicalDevice*/,
    VkSurfaceKHR /*surface*/,
    uint32_t *pSurfaceFormatCount,
    VkSurfaceFormatKHR *pSurfaceFormats) {
    if (!pSurfaceFormatCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (!pSurfaceFormats) {
        *pSurfaceFormatCount = kSurfaceFormatCount;
        return VK_SUCCESS;
    }
    const uint32_t to_copy = std::min<uint32_t>(*pSurfaceFormatCount, kSurfaceFormatCount);
    for (uint32_t i = 0; i < to_copy; ++i) pSurfaceFormats[i] = kSurfaceFormats[i];
    *pSurfaceFormatCount = to_copy;
    return to_copy < kSurfaceFormatCount ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkGetPhysicalDeviceSurfaceFormats2KHR(
    VkPhysicalDevice /*physicalDevice*/,
    const VkPhysicalDeviceSurfaceInfo2KHR * /*pSurfaceInfo*/,
    uint32_t *pSurfaceFormatCount,
    VkSurfaceFormat2KHR *pSurfaceFormats) {
    if (!pSurfaceFormatCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (!pSurfaceFormats) {
        *pSurfaceFormatCount = kSurfaceFormatCount;
        return VK_SUCCESS;
    }
    const uint32_t to_copy = std::min<uint32_t>(*pSurfaceFormatCount, kSurfaceFormatCount);
    for (uint32_t i = 0; i < to_copy; ++i) {
        pSurfaceFormats[i].sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR;
        pSurfaceFormats[i].surfaceFormat = kSurfaceFormats[i];
    }
    *pSurfaceFormatCount = to_copy;
    return to_copy < kSurfaceFormatCount ? VK_INCOMPLETE : VK_SUCCESS;
}

constexpr VkPresentModeKHR kPresentModes[] = {
    VK_PRESENT_MODE_FIFO_KHR,
    VK_PRESENT_MODE_IMMEDIATE_KHR,
    VK_PRESENT_MODE_MAILBOX_KHR,
};
constexpr uint32_t kPresentModeCount = sizeof(kPresentModes) / sizeof(kPresentModes[0]);

VKAPI_ATTR VkResult VKAPI_CALL shim_vkGetPhysicalDeviceSurfacePresentModesKHR(
    VkPhysicalDevice /*physicalDevice*/,
    VkSurfaceKHR /*surface*/,
    uint32_t *pPresentModeCount,
    VkPresentModeKHR *pPresentModes) {
    if (!pPresentModeCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (!pPresentModes) {
        *pPresentModeCount = kPresentModeCount;
        return VK_SUCCESS;
    }
    const uint32_t to_copy = std::min<uint32_t>(*pPresentModeCount, kPresentModeCount);
    for (uint32_t i = 0; i < to_copy; ++i) pPresentModes[i] = kPresentModes[i];
    *pPresentModeCount = to_copy;
    return to_copy < kPresentModeCount ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkGetPhysicalDevicePresentRectanglesKHR(
    VkPhysicalDevice /*physicalDevice*/,
    VkSurfaceKHR surface,
    uint32_t *pRectCount,
    VkRect2D *pRects) {
    if (!pRectCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (!pRects) {
        *pRectCount = 1;
        return VK_SUCCESS;
    }
    if (*pRectCount == 0) return VK_INCOMPLETE;
    uint32_t w = 1280, h = 720;
    if (surface != VK_NULL_HANDLE) {
        const auto *surf = from_vk_handle<UmeshuSurface>(surface);
        query_window_extent(surf->window, w, h);
    }
    pRects[0] = {{0, 0}, {w, h}};
    *pRectCount = 1;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkGetDeviceGroupPresentCapabilitiesKHR(
    VkDevice /*device*/, VkDeviceGroupPresentCapabilitiesKHR *pDeviceGroupPresentCapabilities) {
    if (!pDeviceGroupPresentCapabilities) return VK_ERROR_INITIALIZATION_FAILED;
    std::memset(pDeviceGroupPresentCapabilities->presentMask, 0,
                sizeof(pDeviceGroupPresentCapabilities->presentMask));
    pDeviceGroupPresentCapabilities->presentMask[0] = 1u;
    pDeviceGroupPresentCapabilities->modes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkGetDeviceGroupSurfacePresentModesKHR(
    VkDevice /*device*/, VkSurfaceKHR /*surface*/, VkDeviceGroupPresentModeFlagsKHR *pModes) {
    if (!pModes) return VK_ERROR_INITIALIZATION_FAILED;
    *pModes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return VK_SUCCESS;
}

// ---------- Swapchain Shims ----------

void cleanup_swapchain_partial(UmeshuSwapchain *sc,
                               VkDevice device,
                               const VkAllocationCallbacks *pAllocator) {
    for (auto &slot : sc->slots) {
        if (slot.image != VK_NULL_HANDLE && sc->dev && sc->dev->destroy_image) {
            sc->dev->destroy_image(device, slot.image, pAllocator);
            slot.image = VK_NULL_HANDLE;
        }
        if (slot.dequeued && sc->window && sc->window->cancelBuffer) {
            sc->window->cancelBuffer(sc->window, slot.anb, -1);
            slot.dequeued = false;
        }
    }
    if (sc->api_connected && sc->window && sc->window->perform) {
        sc->window->perform(sc->window, kNwPerformApiDisconnect, kNwApiEgl);
        sc->api_connected = false;
    }
    if (sc->owns_window_ref && sc->window && sc->window->common.decRef) {
        sc->window->common.decRef(&sc->window->common);
        sc->owns_window_ref = false;
    }
    delete sc;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkCreateSwapchainKHR(
    VkDevice device,
    const VkSwapchainCreateInfoKHR *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkSwapchainKHR *pSwapchain) {
    DeviceState *dev = find_device(device);
    if (!dev || !dev->create_image || !dev->acquire_image_android ||
        !dev->queue_signal_release_image_android || !pCreateInfo || !pSwapchain) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pCreateInfo->surface == VK_NULL_HANDLE ||
        pCreateInfo->imageExtent.width == 0 || pCreateInfo->imageExtent.height == 0) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    auto *surf = from_vk_handle<UmeshuSurface>(pCreateInfo->surface);
    UmeshuNativeWindow *window = surf ? surf->window : nullptr;
    if (!window || !window->perform || !window->dequeueBuffer ||
        !window->queueBuffer || !window->cancelBuffer) {
        return VK_ERROR_SURFACE_LOST_KHR;
    }

    // Retire oldSwapchain before reconnecting the ANativeWindow so its slots are
    // released cleanly and its later vkDestroySwapchainKHR won't disconnect us.
    if (pCreateInfo->oldSwapchain != VK_NULL_HANDLE) {
        auto *old_sc = from_vk_handle<UmeshuSwapchain>(pCreateInfo->oldSwapchain);
        const VkResult idle = dev->device_wait_idle ? dev->device_wait_idle(device) : VK_ERROR_DEVICE_LOST;
        if (idle != VK_SUCCESS) return idle;
        for (auto &slot : old_sc->slots) {
            if (slot.dequeued && old_sc->window && old_sc->window->cancelBuffer) {
                old_sc->window->cancelBuffer(old_sc->window, slot.anb, -1);
                slot.dequeued = false;
            }
        }
        if (old_sc->api_connected && old_sc->window == window) {
            window->perform(window, kNwPerformApiDisconnect, kNwApiEgl);
            old_sc->api_connected = false;
        }
        old_sc->retired = true;
    }

    const uint32_t width = pCreateInfo->imageExtent.width;
    const uint32_t height = pCreateInfo->imageExtent.height;
    const int hal_fmt = vk_format_to_hal_format(pCreateInfo->imageFormat);

    uint64_t consumer_usage = 0;
    uint64_t producer_usage = 0;
    if (dev->get_gralloc_usage2) {
        VkResult urc = dev->get_gralloc_usage2(
            device, pCreateInfo->imageFormat, pCreateInfo->imageUsage, 0,
            &consumer_usage, &producer_usage);
        if (urc != VK_SUCCESS) {
            __android_log_print(ANDROID_LOG_WARN, kLogTag,
                                "vkGetSwapchainGrallocUsage2ANDROID returned %d; using fallback usage",
                                static_cast<int>(urc));
        }
    } else if (dev->get_gralloc_usage) {
        int gralloc0 = 0;
        VkResult urc = dev->get_gralloc_usage(
            device, pCreateInfo->imageFormat, pCreateInfo->imageUsage, &gralloc0);
        if (urc == VK_SUCCESS) {
            producer_usage = static_cast<uint64_t>(static_cast<uint32_t>(gralloc0));
        }
    }

    // Request CPU_READ_OFTEN | CPU_WRITE_RARELY so Qualcomm Gralloc4 guarantees an
    // uncompressed linear AHB (no UBWC flag-hint mismatch when SurfaceFlinger falls
    // back to RenderEngine/CLIENT composition for mirroring, recents, or overlays).
    const uint64_t combined_usage =
        consumer_usage | producer_usage |
        kAhbUsageGpuSampledImage |
        kAhbUsageGpuFramebuffer |
        kAhbUsageComposerOverlay |
        kAhbUsageCpuReadOften |
        kAhbUsageCpuWriteRarely;

    const uint32_t image_count = std::clamp<uint32_t>(
        pCreateInfo->minImageCount, kMinSwapchainImages, kMaxSwapchainImages);

    auto *sc = new UmeshuSwapchain();
    sc->dev = dev;
    sc->window = window;
    sc->width = width;
    sc->height = height;
    sc->pacer.init();
    if (window->common.incRef) {
        window->common.incRef(&window->common);
        sc->owns_window_ref = true;
    }

    if (window->perform(window, kNwPerformApiConnect, kNwApiEgl) != 0) {
        cleanup_swapchain_partial(sc, device, pAllocator);
        return VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
    }
    sc->api_connected = true;

    window->perform(window, kNwPerformSetBuffersDimensions,
                    static_cast<int>(width), static_cast<int>(height));
    window->perform(window, kNwPerformSetBuffersFormat, hal_fmt);
    if (window->perform(window, kNwPerformSetUsage64, combined_usage) != 0) {
        window->perform(window, kNwPerformSetUsage, static_cast<int>(combined_usage & 0xffffffffULL));
    }
    window->perform(window, kNwPerformSetBufferCount, static_cast<size_t>(image_count));
    if (window->setSwapInterval) {
        const int interval =
            (pCreateInfo->presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR ||
             pCreateInfo->presentMode == VK_PRESENT_MODE_MAILBOX_KHR) ? 0 : 1;
        window->setSwapInterval(window, interval);
    }

    const bool mutable_format =
        (pCreateInfo->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) != 0;
    const VkImageFormatListCreateInfo *format_list =
        mutable_format ? find_format_list_info(pCreateInfo->pNext) : nullptr;
    VkImageFormatListCreateInfo format_list_copy{};
    if (format_list) {
        format_list_copy = *format_list;
        format_list_copy.pNext = nullptr;
    }

    VkImageCreateFlags img_flags = 0;
    if (mutable_format) {
        img_flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    }
    if (pCreateInfo->flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR) {
        img_flags |= VK_IMAGE_CREATE_PROTECTED_BIT;
    }

    sc->slots.resize(image_count);

    // Dequeue all image_count buffers before cancelling any so every slot gets a distinct buffer.
    for (uint32_t i = 0; i < image_count; ++i) {
        UmeshuNativeWindowBuffer *anb = nullptr;
        int fence_fd = -1;
        int drc = window->dequeueBuffer(window, &anb, &fence_fd);
        if (drc != 0 || !anb || !anb->handle) {
            if (drc == 0 && anb) window->cancelBuffer(window, anb, fence_fd);
            else if (fence_fd >= 0) close(fence_fd);
            __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                "dequeueBuffer[%u/%u] failed: %d (anb=%p)",
                                i, image_count, drc, static_cast<void *>(anb));
            cleanup_swapchain_partial(sc, device, pAllocator);
            return VK_ERROR_SURFACE_LOST_KHR;
        }
        // Do not discard the consumer fence when probing the initial buffers.
        if (fence_fd >= 0) {
            const int rc = wait_sync_fd(fence_fd, kFenceTimeoutMs);
            if (rc != 0) {
                __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                    "initial slot %u fence wait failed: %s", i, std::strerror(-rc));
                window->cancelBuffer(window, anb, fence_fd);
                cleanup_swapchain_partial(sc, device, pAllocator);
                return VK_ERROR_OUT_OF_DATE_KHR;
            }
            close(fence_fd);
        }
        sc->slots[i].anb = anb;
        sc->slots[i].dequeued = true;

        if (i == 0 && anb->handle->numInts >= 2) {
            const uint32_t magic = static_cast<uint32_t>(anb->handle->data[anb->handle->numFds]);
            const uint32_t qflags = static_cast<uint32_t>(anb->handle->data[anb->handle->numFds + 1]);
            const bool ubwc = (magic == 0x676d736du) && ((qflags & 0x08000000u) != 0);
            __android_log_print(ANDROID_LOG_INFO, kLogTag,
                                "swapchain slot0 handle: numFds=%d numInts=%d magic=0x%08x qflags=0x%08x ubwc=%d stride=%d",
                                anb->handle->numFds, anb->handle->numInts, magic, qflags, ubwc ? 1 : 0, anb->stride);
        }

        UmeshuVkNativeBufferANDROID nat_buf{};
        nat_buf.sType = kStructureTypeNativeBufferAndroid;
        nat_buf.pNext = format_list ? &format_list_copy : nullptr;
        nat_buf.handle = anb->handle;
        nat_buf.stride = anb->stride;
        nat_buf.format = anb->format;
        nat_buf.usage = anb->usage_deprecated
                            ? anb->usage_deprecated
                            : static_cast<int>(combined_usage & 0xffffffffULL);
        nat_buf.usage2.consumer = consumer_usage;
        nat_buf.usage2.producer = producer_usage;
        nat_buf.usage3 = anb->usage ? anb->usage : combined_usage;
        AHardwareBuffer *slot_ahb = lookup_socket_window_ahb(window, anb);
        nat_buf.ahb = slot_ahb ? slot_ahb : (g_anb_get_ahb ? g_anb_get_ahb(anb) : nullptr);

        VkImageCreateInfo img_ci{};
        img_ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        img_ci.pNext = &nat_buf;
        img_ci.flags = img_flags;
        img_ci.imageType = VK_IMAGE_TYPE_2D;
        img_ci.format = pCreateInfo->imageFormat;
        img_ci.extent = {width, height, 1};
        img_ci.mipLevels = 1;
        img_ci.arrayLayers = pCreateInfo->imageArrayLayers ? pCreateInfo->imageArrayLayers : 1;
        img_ci.samples = VK_SAMPLE_COUNT_1_BIT;
        img_ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        img_ci.usage = pCreateInfo->imageUsage;
        img_ci.sharingMode = pCreateInfo->imageSharingMode;
        img_ci.queueFamilyIndexCount = pCreateInfo->queueFamilyIndexCount;
        img_ci.pQueueFamilyIndices = pCreateInfo->pQueueFamilyIndices;
        img_ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VkResult irc = dev->create_image(device, &img_ci, pAllocator, &sc->slots[i].image);
        if (irc != VK_SUCCESS) {
            __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                "ICD vkCreateImage(ANB) slot %u failed: %d", i, static_cast<int>(irc));
            cleanup_swapchain_partial(sc, device, pAllocator);
            return irc;
        }
    }

    for (uint32_t i = 0; i < image_count; ++i) {
        window->cancelBuffer(window, sc->slots[i].anb, -1);
        sc->slots[i].dequeued = false;
    }

    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "created swapchain %ux%u format=%d images=%u usage=0x%llx target_fps=%u",
                        width, height, static_cast<int>(pCreateInfo->imageFormat), image_count,
                        static_cast<unsigned long long>(combined_usage), sc->pacer.target_fps);
    *pSwapchain = to_vk_handle<VkSwapchainKHR>(sc);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL shim_vkDestroySwapchainKHR(
    VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks *pAllocator) {
    if (swapchain == VK_NULL_HANDLE) return;
    auto *sc = from_vk_handle<UmeshuSwapchain>(swapchain);
    const bool idle = sc->dev && sc->dev->device_wait_idle && sc->dev->device_wait_idle(device) == VK_SUCCESS;
    // On device loss disconnect the queue without recycling potentially busy slots.

    for (auto &slot : sc->slots) {
        if (slot.image != VK_NULL_HANDLE && sc->dev && sc->dev->destroy_image) {
            sc->dev->destroy_image(device, slot.image, pAllocator);
            slot.image = VK_NULL_HANDLE;
        }
        if (idle && slot.dequeued && !sc->retired && sc->window && sc->window->cancelBuffer) {
            sc->window->cancelBuffer(sc->window, slot.anb, -1);
            slot.dequeued = false;
        }
    }
    if (!sc->retired && sc->api_connected && sc->window && sc->window->perform) {
        sc->window->perform(sc->window, kNwPerformApiDisconnect, kNwApiEgl);
        sc->api_connected = false;
    }
    if (sc->owns_window_ref && sc->window && sc->window->common.decRef) {
        sc->window->common.decRef(&sc->window->common);
        sc->owns_window_ref = false;
    }
    delete sc;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkGetSwapchainImagesKHR(
    VkDevice /*device*/,
    VkSwapchainKHR swapchain,
    uint32_t *pSwapchainImageCount,
    VkImage *pSwapchainImages) {
    if (swapchain == VK_NULL_HANDLE || !pSwapchainImageCount) return VK_ERROR_INITIALIZATION_FAILED;
    const auto *sc = from_vk_handle<UmeshuSwapchain>(swapchain);
    const uint32_t count = static_cast<uint32_t>(sc->slots.size());
    if (!pSwapchainImages) {
        *pSwapchainImageCount = count;
        return VK_SUCCESS;
    }
    const uint32_t to_copy = std::min<uint32_t>(*pSwapchainImageCount, count);
    for (uint32_t i = 0; i < to_copy; ++i) pSwapchainImages[i] = sc->slots[i].image;
    *pSwapchainImageCount = to_copy;
    return to_copy < count ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult acquire_next_image_impl(VkDevice device,
                                 VkSwapchainKHR swapchain,
                                 VkSemaphore semaphore,
                                 VkFence fence,
                                 uint32_t *pImageIndex) {
    if (swapchain == VK_NULL_HANDLE || !pImageIndex) return VK_ERROR_INITIALIZATION_FAILED;
    auto *sc = from_vk_handle<UmeshuSwapchain>(swapchain);
    if (!sc->dev || !sc->dev->acquire_image_android || !sc->window || sc->retired || sc->sync_failed) {
        return VK_ERROR_OUT_OF_DATE_KHR;
    }

    UmeshuNativeWindowBuffer *anb = nullptr;
    int fence_fd = -1;
    int drc = sc->window->dequeueBuffer(sc->window, &anb, &fence_fd);
    if (drc != 0 || !anb) {
        if (fence_fd >= 0) close(fence_fd);
        return (drc == -EAGAIN) ? VK_NOT_READY : VK_ERROR_OUT_OF_DATE_KHR;
    }

    uint32_t matched = static_cast<uint32_t>(sc->slots.size());
    for (uint32_t i = 0; i < sc->slots.size(); ++i) {
        if (sc->slots[i].anb == anb) {
            matched = i;
            break;
        }
    }
    if (matched >= sc->slots.size()) {
        sc->window->cancelBuffer(sc->window, anb, fence_fd);
        return VK_ERROR_OUT_OF_DATE_KHR;
    }

    // An actual consumer fence is passed to the ICD below. The timer is
    // only the fallback for a presentation without explicit synchronization.
    if (fence_fd < 0 && sc->slots[matched].reuse_after_ns)
        sleep_until_monotonic_ns(sc->slots[matched].reuse_after_ns);

    // The ICD consumes its fd even on error. Keep the original consumer
    // fence for cancelBuffer if acquisition fails. Virtual windows return -1.
    const int acquire_fd = fence_fd >= 0 ? fcntl(fence_fd, F_DUPFD_CLOEXEC, 0) : -1;
    if (fence_fd >= 0 && acquire_fd < 0) {
        sc->window->cancelBuffer(sc->window, anb, fence_fd);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    sc->slots[matched].dequeued = true;
    VkResult rc = sc->dev->acquire_image_android(
        device, sc->slots[matched].image, acquire_fd, semaphore, fence);
    if (rc != VK_SUCCESS) {
        sc->window->cancelBuffer(sc->window, anb, fence_fd);
        sc->slots[matched].dequeued = false;
        return rc;
    }

    if (fence_fd >= 0) close(fence_fd);
    *pImageIndex = matched;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkAcquireNextImageKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    uint64_t /*timeout*/,
    VkSemaphore semaphore,
    VkFence fence,
    uint32_t *pImageIndex) {
    return acquire_next_image_impl(device, swapchain, semaphore, fence, pImageIndex);
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkAcquireNextImage2KHR(
    VkDevice device, const VkAcquireNextImageInfoKHR *pAcquireInfo, uint32_t *pImageIndex) {
    if (!pAcquireInfo) return VK_ERROR_INITIALIZATION_FAILED;
    return acquire_next_image_impl(
        device, pAcquireInfo->swapchain, pAcquireInfo->semaphore, pAcquireInfo->fence, pImageIndex);
}

VKAPI_ATTR VkResult VKAPI_CALL shim_vkQueuePresentKHR(
    VkQueue queue, const VkPresentInfoKHR *pPresentInfo) {
    DeviceState *dev = find_device_for_queue(queue);
    if (!dev || !dev->queue_signal_release_image_android || !pPresentInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    VkResult overall = VK_SUCCESS;
    uint32_t wait_count = pPresentInfo->waitSemaphoreCount;
    for (uint32_t k = 0; k < pPresentInfo->swapchainCount; ++k) {
        VkResult r = VK_SUCCESS;
        auto *sc = from_vk_handle<UmeshuSwapchain>(pPresentInfo->pSwapchains[k]);
        const uint32_t idx = pPresentInfo->pImageIndices[k];
        if (!sc || sc->retired || sc->sync_failed || !sc->window || idx >= sc->slots.size()) {
            r = VK_ERROR_OUT_OF_DATE_KHR;
        } else {
            int release_fence = -1;
            // A skipped, invalid swapchain has not consumed the batch waits.
            r = dev->queue_signal_release_image_android(
                queue, wait_count, wait_count ? pPresentInfo->pWaitSemaphores : nullptr,
                sc->slots[idx].image, &release_fence);
            if (r == VK_SUCCESS) wait_count = 0;
            if (r == VK_SUCCESS && release_fence >= 0) {
                const int rc = wait_sync_fd(release_fence, kFenceTimeoutMs);
                if (rc != 0) {
                    __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                        "slot %u release fence wait failed: %s", idx, std::strerror(-rc));
                    r = VK_ERROR_OUT_OF_DATE_KHR;
                }
            } else if (r == VK_SUCCESS) {
                r = dev->queue_wait_idle ? dev->queue_wait_idle(queue) : VK_ERROR_DEVICE_LOST;
            }
            if (release_fence >= 0) close(release_fence);
            if (r == VK_SUCCESS) {
                // Publish before queueBuffer can make this slot available
                // to another thread. A failed fence wait never reaches here.
                sc->slots[idx].reuse_after_ns = release_fence >= 0 ? 0 : monotonic_now_ns() + kMinSlotReuseNs;
                sc->slots[idx].dequeued = false;
                int qrc = sc->window->queueBuffer(sc->window, sc->slots[idx].anb, -1);
                const int64_t now = monotonic_now_ns();
                if (qrc != 0) {
                    r = VK_ERROR_OUT_OF_DATE_KHR;
                } else if (!is_socket_native_window(sc->window)) {
                    sc->pacer.pace(now);
                }
            } else {
                // The virtual windows make cancelled slots immediately reusable.
                // Keep this one dequeued until device-idle swapchain teardown.
                sc->sync_failed = true;
                __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                    "dropping slot %u, swapchain synchronization failed (%d)", idx, r);
            }
        }
        if (pPresentInfo->pResults) pPresentInfo->pResults[k] = r;
        if (overall == VK_SUCCESS && r != VK_SUCCESS) overall = r;
    }
    return overall;
}

PFN_vkVoidFunction lookup_device_shim(const char *pName) {
    if (std::strcmp(pName, "vkDestroyDevice") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkDestroyDevice);
    }
    if (std::strcmp(pName, "vkGetDeviceQueue") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetDeviceQueue);
    }
    if (std::strcmp(pName, "vkGetDeviceQueue2") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetDeviceQueue2);
    }
    if (std::strcmp(pName, "vkCreateSwapchainKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkCreateSwapchainKHR);
    }
    if (std::strcmp(pName, "vkDestroySwapchainKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkDestroySwapchainKHR);
    }
    if (std::strcmp(pName, "vkGetSwapchainImagesKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetSwapchainImagesKHR);
    }
    if (std::strcmp(pName, "vkAcquireNextImageKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkAcquireNextImageKHR);
    }
    if (std::strcmp(pName, "vkAcquireNextImage2KHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkAcquireNextImage2KHR);
    }
    if (std::strcmp(pName, "vkQueuePresentKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkQueuePresentKHR);
    }
    if (std::strcmp(pName, "vkGetDeviceGroupPresentCapabilitiesKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetDeviceGroupPresentCapabilitiesKHR);
    }
    if (std::strcmp(pName, "vkGetDeviceGroupSurfacePresentModesKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetDeviceGroupSurfacePresentModesKHR);
    }
    return nullptr;
}

}  // namespace

extern "C" {

__attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *pName) {
    if (!device || !pName) return nullptr;
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
    }
    if (PFN_vkVoidFunction fn = lookup_device_shim(pName)) return fn;

    DeviceState *dev = find_device(device);
    if (!dev || !dev->gdpa) return nullptr;
    PFN_vkVoidFunction fn = dev->gdpa(device, pName);
    if (!fn && is_external_ahb_device_proc(pName) && dev->inst && dev->inst->gipa) {
        fn = dev->inst->gipa(dev->inst->instance, pName);
    }
    return fn;
}

// Query external video AHardwareBuffer sampling support observed by the loader.
// Bits: 0=VK_ANDROID_external_memory_android_hardware_buffer, 1=VK_KHR_sampler_ycbcr_conversion,
//       2=vkGetAndroidHardwareBufferPropertiesANDROID, 3=vkGetMemoryAndroidHardwareBufferANDROID.
__attribute__((visibility("default")))
uint32_t umeshu_vk_query_external_ahb_support(void) {
    uint32_t flags = g_external_ahb_support_flags.load(std::memory_order_acquire);
    if (flags != 0) return flags;
    init_icd();
    if (!g_icd_gipa) return 0;
    // Before a VkDevice exists, check whether the ICD exposes the core AHB entry points globally.
    if (g_icd_gipa(VK_NULL_HANDLE, kFnGetAhbProperties) != nullptr) {
        flags |= kAhbSupportFnGetAhbProps;
    }
    if (g_icd_gipa(VK_NULL_HANDLE, kFnGetMemoryAhb) != nullptr) {
        flags |= kAhbSupportFnGetMemoryAhb;
    }
    return flags;
}

__attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *pName) {
    init_icd();
    if (!pName) return nullptr;

    if (std::strcmp(pName, "vkGetInstanceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(vkGetInstanceProcAddr);
    }
    if (std::strcmp(pName, "vkEnumerateInstanceExtensionProperties") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkEnumerateInstanceExtensionProperties);
    }
    if (std::strcmp(pName, "vkEnumerateInstanceLayerProperties") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkEnumerateInstanceLayerProperties);
    }
    if (std::strcmp(pName, "vkCreateInstance") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkCreateInstance);
    }

    if (instance == VK_NULL_HANDLE) {
        return g_icd_gipa ? g_icd_gipa(VK_NULL_HANDLE, pName) : nullptr;
    }

    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
    }
    if (std::strcmp(pName, "vkDestroyInstance") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkDestroyInstance);
    }
    if (std::strcmp(pName, "vkEnumeratePhysicalDevices") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkEnumeratePhysicalDevices);
    }
    if (std::strcmp(pName, "vkEnumeratePhysicalDeviceGroups") == 0 ||
        std::strcmp(pName, "vkEnumeratePhysicalDeviceGroupsKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkEnumeratePhysicalDeviceGroups);
    }
    if (std::strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkEnumerateDeviceExtensionProperties);
    }
    if (std::strcmp(pName, "vkEnumerateDeviceLayerProperties") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkEnumerateDeviceLayerProperties);
    }
    if (std::strcmp(pName, "vkCreateDevice") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkCreateDevice);
    }
    if (std::strcmp(pName, "vkCreateAndroidSurfaceKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkCreateAndroidSurfaceKHR);
    }
    if (std::strcmp(pName, "vkDestroySurfaceKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkDestroySurfaceKHR);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceSupportKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetPhysicalDeviceSurfaceSupportKHR);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceCapabilities2KHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetPhysicalDeviceSurfaceCapabilities2KHR);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceFormatsKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetPhysicalDeviceSurfaceFormatsKHR);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceFormats2KHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetPhysicalDeviceSurfaceFormats2KHR);
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceSurfacePresentModesKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetPhysicalDeviceSurfacePresentModesKHR);
    }
    if (std::strcmp(pName, "vkGetPhysicalDevicePresentRectanglesKHR") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(shim_vkGetPhysicalDevicePresentRectanglesKHR);
    }
    if (PFN_vkVoidFunction fn = lookup_device_shim(pName)) return fn;

    return g_icd_gipa ? g_icd_gipa(instance, pName) : nullptr;
}

}  // extern "C"

namespace {

int send_packet_with_fd(int sock, uint16_t kind, const void *payload, size_t size, int attach_fd) {
    if (sock < 0 || !payload || !size || size != umeshu_sock_payload_size(kind)) return -EINVAL;
    struct umeshu_packet_header hdr{
        UMESHU_PROTOCOL_MAGIC,
        UMESHU_PROTOCOL_VERSION,
        kind,
        static_cast<uint16_t>(attach_fd >= 0 ? 1u : 0u),
        static_cast<uint32_t>(size),
    };
    unsigned char bytes[sizeof(hdr) + sizeof(struct umeshu_frame_present_payload)];
    if (size > sizeof(bytes) - sizeof(hdr)) return -EINVAL;
    std::memcpy(bytes, &hdr, sizeof(hdr));
    std::memcpy(bytes + sizeof(hdr), payload, size);

    const size_t total = sizeof(hdr) + size;
    size_t sent = 0;
    bool fd_sent = (attach_fd < 0);
    const int64_t deadline = umeshu_sock_deadline(3000);
    while (sent < total) {
        struct iovec iov{bytes + sent, total - sent};
        struct msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        union {
            struct cmsghdr align;
            char buf[CMSG_SPACE(sizeof(int))];
        } ctrl{};
        if (!fd_sent) {
            msg.msg_control = ctrl.buf;
            msg.msg_controllen = sizeof(ctrl.buf);
            struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(c), &attach_fd, sizeof(int));
        }
        ssize_t n = sendmsg(sock, &msg, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            fd_sent = true;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        int rc = (n == 0) ? -EPIPE : -errno;
        if (rc == -EAGAIN || rc == -EWOULDBLOCK) {
            rc = umeshu_sock_wait(sock, POLLOUT, deadline);
            if (rc > 0) continue;
            if (!rc) rc = -ETIMEDOUT;
        }
        shutdown(sock, SHUT_RDWR);
        return rc;
    }
    return 0;
}

struct UmeshuSocketWindowSlot {
    AHardwareBuffer *ahb = nullptr;
    UmeshuNativeWindowBuffer anb_storage{};
    UmeshuNativeWindowBuffer *anb = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t registered_gen = 0;
    bool dequeued = false;
};

struct UmeshuSocketNativeWindow {
    UmeshuNativeWindow base{};
    std::atomic<int32_t> refcount{1};
    std::mutex mutex;
    uint64_t hwnd = 0;
    uint32_t width = 1280;
    uint32_t height = 720;
    int hal_format = kHalFormatRgba8888;
    uint64_t usage =
        kAhbUsageGpuSampledImage | kAhbUsageGpuFramebuffer |
        kAhbUsageComposerOverlay | kAhbUsageCpuReadOften | kAhbUsageCpuWriteRarely;
    uint32_t buffer_count = kMinSwapchainImages;
    uint32_t next_slot = 0;
    bool slots_dirty = true;
    int sock_fd = -1;
    struct umeshu_sock_reader reader{};
    bool surface_active = false;
    uint32_t surface_gen = 0;
    FramePacer pacer;
    std::vector<UmeshuSocketWindowSlot> slots;

    void releaseSlotsLocked() {
        for (auto &slot : slots) {
            if (slot.ahb) {
                AHardwareBuffer_release(slot.ahb);
                slot.ahb = nullptr;
            }
            slot.anb = nullptr;
            slot.dequeued = false;
            slot.registered_gen = 0;
        }
        slots.clear();
        next_slot = 0;
        slots_dirty = true;
    }

    void closeSocketLocked() {
        if (sock_fd >= 0) {
            umeshu_sock_reader_reset_fds(&reader);
            close(sock_fd);
            sock_fd = -1;
        }
        surface_active = false;
        surface_gen = 0;
    }

    void drainControlLocked(int timeout_ms) {
        if (sock_fd < 0) return;
        const int64_t deadline = umeshu_sock_deadline(timeout_ms);
        for (int iter = 0; iter < 16; ++iter) {
            int rc = umeshu_sock_receive(sock_fd, &reader, iter == 0 ? deadline : umeshu_sock_deadline(0));
            if (rc == 0) break;
            if (rc < 0) {
                __android_log_print(ANDROID_LOG_WARN, kLogTag, "dxvk wsi host socket closed: rc=%d", rc);
                closeSocketLocked();
                break;
            }
            switch (reader.header.kind) {
            case UMESHU_MSG_HANDSHAKE_ACK: {
                struct umeshu_handshake_ack_payload ack{};
                std::memcpy(&ack, reader.payload, sizeof(ack));
                if (width == 0 && ack.display_width > 0) width = ack.display_width;
                if (height == 0 && ack.display_height > 0) height = ack.display_height;
                break;
            }
            case UMESHU_MSG_SURFACE_DELIVERED: {
                struct umeshu_surface_delivered_payload d{};
                std::memcpy(&d, reader.payload, sizeof(d));
                surface_gen = d.surface_generation;
                surface_active = true;
                break;
            }
            case UMESHU_MSG_SURFACE_RELEASE: {
                struct umeshu_surface_release_payload r{};
                std::memcpy(&r, reader.payload, sizeof(r));
                if (r.surface_generation == surface_gen) {
                    surface_active = false;
                }
                break;
            }
            default:
                break;
            }
            umeshu_sock_reader_reset_fds(&reader);
        }
    }

    void connectHostLocked() {
        const char *path = std::getenv("UMESHU_HOST_SOCKET");
        if (!path || !path[0]) return;
        int fd = umeshu_sock_connect(path);
        if (fd < 0) {
            __android_log_print(ANDROID_LOG_WARN, kLogTag,
                                "dxvk wsi connect(%s) failed: %d (continuing headless)", path, fd);
            return;
        }
        struct umeshu_handshake_payload hello{static_cast<uint32_t>(getpid()), UMESHU_ROLE_VULKAN_WSI};
        if (umeshu_sock_send(fd, UMESHU_MSG_HANDSHAKE, &hello, sizeof(hello)) < 0) {
            close(fd);
            return;
        }
        sock_fd = fd;
        std::memset(&reader, 0, sizeof(reader));
        // Read HANDSHAKE_ACK and any immediately queued SURFACE_DELIVERED message.
        drainControlLocked(200);
        __android_log_print(ANDROID_LOG_INFO, kLogTag,
                            "dxvk wsi connected to host socket: active=%d gen=%u size=%ux%u",
                            surface_active ? 1 : 0, surface_gen, width, height);
    }

    bool ensureSlotsLocked() {
        if (!slots_dirty && !slots.empty()) return true;
        init_nativewindow_symbols();
        if (!g_ahb_get_native_handle && !g_ahb_to_anb) {
            __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                "Neither AHardwareBuffer_getNativeHandle nor AHardwareBuffer_to_ANativeWindowBuffer available in libnativewindow.so");
            return false;
        }
        releaseSlotsLocked();
        const uint32_t w = std::max<uint32_t>(width, 1u);
        const uint32_t h = std::max<uint32_t>(height, 1u);
        const uint32_t count = std::clamp<uint32_t>(buffer_count, 2u, UMESHU_MAX_SWAPCHAIN_SLOTS);
        slots.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            AHardwareBuffer_Desc desc{};
            desc.width = w;
            desc.height = h;
            desc.layers = 1;
            desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
            desc.usage = usage | kAhbUsageGpuFramebuffer | kAhbUsageGpuSampledImage |
                         kAhbUsageCpuReadOften | kAhbUsageCpuWriteRarely;
            AHardwareBuffer *ahb = nullptr;
            int rc = AHardwareBuffer_allocate(&desc, &ahb);
            if (rc != 0 || !ahb) {
                __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                    "AHardwareBuffer_allocate(%ux%u) slot=%u failed: %d", w, h, i, rc);
                releaseSlotsLocked();
                return false;
            }
            AHardwareBuffer_Desc actual{};
            AHardwareBuffer_describe(ahb, &actual);
            UmeshuNativeWindowBuffer *anb = nullptr;
            if (g_ahb_get_native_handle) {
                const UmeshuNativeHandle *nh = g_ahb_get_native_handle(ahb);
                if (nh) {
                    auto &s = slots[i].anb_storage;
                    std::memset(&s, 0, sizeof(s));
                    s.common.magic = 0x5f626672; // '_bfr'
                    s.common.version = sizeof(UmeshuNativeWindowBuffer);
                    s.width = static_cast<int>(actual.width);
                    s.height = static_cast<int>(actual.height);
                    s.stride = static_cast<int>(actual.stride ? actual.stride : actual.width);
                    s.format = hal_format;
                    s.usage_deprecated = static_cast<int>(actual.usage & 0xffffffffULL);
                    s.layerCount = 1;
                    s.handle = nh;
                    s.usage = actual.usage;
                    anb = &s;
                }
            }
            if (!anb && g_ahb_to_anb) {
                anb = g_ahb_to_anb(ahb);
            }
            if (!anb || !anb->handle) {
                __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                    "Failed to obtain native_handle_t for AHardwareBuffer slot=%u", i);
                AHardwareBuffer_release(ahb);
                releaseSlotsLocked();
                return false;
            }
            slots[i].ahb = ahb;
            slots[i].anb = anb;
            slots[i].width = actual.width;
            slots[i].height = actual.height;
            slots[i].stride = actual.stride ? actual.stride : actual.width;
            slots[i].registered_gen = 0;
            slots[i].dequeued = false;
        }
        slots_dirty = false;
        return true;
    }

    bool registerSlotLocked(uint32_t idx) {
        if (sock_fd < 0 || !surface_active || idx >= slots.size() || !slots[idx].ahb) return false;
        if (slots[idx].registered_gen == surface_gen) return true;
        int pair[2] = {-1, -1};
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) return false;
        int send_rc = AHardwareBuffer_sendHandleToUnixSocket(slots[idx].ahb, pair[0]);
        if (send_rc != 0) {
            close(pair[0]);
            close(pair[1]);
            return false;
        }
        struct umeshu_buffer_register_payload reg{};
        reg.window_id = hwnd;
        reg.slot_index = idx;
        reg.generation = surface_gen;
        reg.width = slots[idx].width;
        reg.height = slots[idx].height;
        reg.stride_pixels = slots[idx].stride;
        reg.ahb_format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
        int pkt_rc = send_packet_with_fd(sock_fd, UMESHU_MSG_BUFFER_REGISTER, &reg, sizeof(reg), pair[1]);
        close(pair[0]);
        close(pair[1]);
        if (pkt_rc != 0) {
            closeSocketLocked();
            return false;
        }
        slots[idx].registered_gen = surface_gen;
        return true;
    }
};

void sock_win_inc_ref(UmeshuNativeBase *base) {
    auto *w = reinterpret_cast<UmeshuSocketNativeWindow *>(base);
    w->refcount.fetch_add(1, std::memory_order_relaxed);
}

void sock_win_dec_ref(UmeshuNativeBase *base) {
    auto *w = reinterpret_cast<UmeshuSocketNativeWindow *>(base);
    if (w->refcount.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        {
            std::lock_guard<std::mutex> lock(w->mutex);
            w->releaseSlotsLocked();
            w->closeSocketLocked();
        }
        delete w;
    }
}

int sock_win_set_swap_interval(UmeshuNativeWindow *, int) { return 0; }

int sock_win_query(const UmeshuNativeWindow *win, int what, int *value) {
    if (!win || !value) return -EINVAL;
    auto *w = const_cast<UmeshuSocketNativeWindow *>(
        reinterpret_cast<const UmeshuSocketNativeWindow *>(win));
    std::lock_guard<std::mutex> lock(w->mutex);
    switch (what) {
    case kNwQueryWidth:
    case kNwQueryDefaultWidth:
        *value = static_cast<int>(w->width);
        return 0;
    case kNwQueryHeight:
    case kNwQueryDefaultHeight:
        *value = static_cast<int>(w->height);
        return 0;
    case kNwQueryFormat:
        *value = w->hal_format;
        return 0;
    case kNwQueryMinUndequeuedBuffers:
        *value = 1;
        return 0;
    case kNwQueryConsumerUsageBits:
        *value = static_cast<int>(w->usage & 0xffffffffULL);
        return 0;
    case kNwQueryIsValid:
        *value = 1;
        return 0;
    case kNwQueryMaxBufferCount:
        *value = static_cast<int>(UMESHU_MAX_SWAPCHAIN_SLOTS);
        return 0;
    default:
        *value = 0;
        return 0;
    }
}

bool is_socket_native_window(const UmeshuNativeWindow *win) {
    return win && win->query == sock_win_query;
}

AHardwareBuffer *lookup_socket_window_ahb(UmeshuNativeWindow *win, UmeshuNativeWindowBuffer *anb) {
    if (!win || !anb || win->query != sock_win_query) return nullptr;
    auto *w = reinterpret_cast<UmeshuSocketNativeWindow *>(win);
    std::lock_guard<std::mutex> lock(w->mutex);
    for (const auto &slot : w->slots) {
        if (slot.anb == anb) return slot.ahb;
    }
    return nullptr;
}

int sock_win_perform(UmeshuNativeWindow *win, int op, ...) {
    if (!win) return -EINVAL;
    auto *w = reinterpret_cast<UmeshuSocketNativeWindow *>(win);
    std::lock_guard<std::mutex> lock(w->mutex);
    va_list ap;
    va_start(ap, op);
    switch (op) {
    case kNwPerformSetBuffersDimensions: {
        int nw = va_arg(ap, int);
        int nh = va_arg(ap, int);
        if (nw > 0 && nh > 0 &&
            (static_cast<uint32_t>(nw) != w->width || static_cast<uint32_t>(nh) != w->height)) {
            w->width = static_cast<uint32_t>(nw);
            w->height = static_cast<uint32_t>(nh);
            w->slots_dirty = true;
        }
        break;
    }
    case kNwPerformSetBuffersFormat: {
        int fmt = va_arg(ap, int);
        if (fmt != w->hal_format) {
            w->hal_format = fmt;
            w->slots_dirty = true;
        }
        break;
    }
    case kNwPerformSetUsage: {
        uint64_t u = static_cast<uint32_t>(va_arg(ap, int));
        if (u != w->usage) {
            w->usage = u;
            w->slots_dirty = true;
        }
        break;
    }
    case kNwPerformSetUsage64: {
        uint64_t u = va_arg(ap, uint64_t);
        if (u != w->usage) {
            w->usage = u;
            w->slots_dirty = true;
        }
        break;
    }
    case kNwPerformSetBufferCount: {
        size_t cnt = va_arg(ap, size_t);
        uint32_t clamped = std::clamp<uint32_t>(static_cast<uint32_t>(cnt), 2u, UMESHU_MAX_SWAPCHAIN_SLOTS);
        if (clamped != w->buffer_count) {
            w->buffer_count = clamped;
            w->slots_dirty = true;
        }
        break;
    }
    case kNwPerformApiDisconnect:
        w->releaseSlotsLocked();
        break;
    default:
        break;
    }
    va_end(ap);
    return 0;
}

int sock_win_dequeue(UmeshuNativeWindow *win, UmeshuNativeWindowBuffer **out_buf, int *out_fence) {
    if (!win || !out_buf || !out_fence) return -EINVAL;
    auto *w = reinterpret_cast<UmeshuSocketNativeWindow *>(win);
    std::lock_guard<std::mutex> lock(w->mutex);
    if (!w->ensureSlotsLocked()) return -ENOMEM;
    const uint32_t n = static_cast<uint32_t>(w->slots.size());
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t idx = (w->next_slot + i) % n;
        if (!w->slots[idx].dequeued) {
            w->slots[idx].dequeued = true;
            w->next_slot = (idx + 1u) % n;
            *out_buf = w->slots[idx].anb;
            *out_fence = -1;
            return 0;
        }
    }
    return -EAGAIN;
}

int sock_win_cancel(UmeshuNativeWindow *win, UmeshuNativeWindowBuffer *buf, int fence_fd) {
    if (fence_fd >= 0) close(fence_fd);
    if (!win) return -EINVAL;
    auto *w = reinterpret_cast<UmeshuSocketNativeWindow *>(win);
    std::lock_guard<std::mutex> lock(w->mutex);
    for (auto &slot : w->slots) {
        if (slot.anb == buf) {
            slot.dequeued = false;
            return 0;
        }
    }
    return 0;
}

int sock_win_queue(UmeshuNativeWindow *win, UmeshuNativeWindowBuffer *buf, int fence_fd) {
    if (!win) {
        if (fence_fd >= 0) close(fence_fd);
        return -EINVAL;
    }
    auto *w = reinterpret_cast<UmeshuSocketNativeWindow *>(win);
    int64_t sleep_target_ns = 0;
    {
        std::lock_guard<std::mutex> lock(w->mutex);
        uint32_t idx = UINT32_MAX;
        for (uint32_t i = 0; i < w->slots.size(); ++i) {
            if (w->slots[i].anb == buf) {
                w->slots[i].dequeued = false;
                idx = i;
                break;
            }
        }
        if (idx < w->slots.size() && w->sock_fd >= 0) {
            w->drainControlLocked(0);
            if (w->surface_active && w->registerSlotLocked(idx)) {
                struct umeshu_frame_present_payload fp{};
                fp.window_id = w->hwnd;
                fp.slot_index = idx;
                fp.generation = w->surface_gen;
                fp.width = w->slots[idx].width;
                fp.height = w->slots[idx].height;
                fp.backend = UMESHU_BACKEND_VULKAN_SWAPCHAIN;
                fp.dirty_count = 0;
                if (send_packet_with_fd(w->sock_fd, UMESHU_MSG_FRAME_PRESENT, &fp, sizeof(fp), fence_fd) < 0) {
                    w->closeSocketLocked();
                }
            }
        }
        if (fence_fd >= 0) close(fence_fd);
        if (idx < w->slots.size()) {
            sleep_target_ns = w->pacer.next_deadline_ns(monotonic_now_ns());
        }
    }
    if (sleep_target_ns > 0) {
        sleep_until_monotonic_ns(sleep_target_ns);
    }
    return 0;
}

UmeshuSocketNativeWindow *create_socket_native_window(uint64_t hwnd, uint32_t width, uint32_t height) {
    auto *w = new UmeshuSocketNativeWindow();
    w->hwnd = umeshu_host::window_id(hwnd);
    w->width = width ? width : 1280u;
    w->height = height ? height : 720u;
    w->pacer.init();
    w->base.common.magic = 0x5f77696e; // '_win'
    w->base.common.version = sizeof(UmeshuNativeWindow);
    w->base.common.incRef = sock_win_inc_ref;
    w->base.common.decRef = sock_win_dec_ref;
    w->base.minSwapInterval = 0;
    w->base.maxSwapInterval = 1;
    w->base.xdpi = 160.0f;
    w->base.ydpi = 160.0f;
    w->base.setSwapInterval = sock_win_set_swap_interval;
    w->base.query = sock_win_query;
    w->base.perform = sock_win_perform;
    w->base.dequeueBuffer = sock_win_dequeue;
    w->base.queueBuffer = sock_win_queue;
    w->base.cancelBuffer = sock_win_cancel;
    {
        std::lock_guard<std::mutex> lock(w->mutex);
        w->connectHostLocked();
    }
    return w;
}

}  // namespace

extern "C" {

// Bridge exported for ARM64 native DXVK (libwine_dxvk_native.so -> UmeshuWsiDriver::createSurface).
// Creates an ANativeWindow backed by AHardwareBuffer + UMESHU_HOST_SOCKET (or headless when unset)
// and wraps it into a VkSurfaceKHR via vkCreateAndroidSurfaceKHR.
__attribute__((visibility("default")))
int32_t umeshu_dxvk_create_vulkan_surface(
    uint64_t hwnd,
    uint32_t width,
    uint32_t height,
    void *pfn_vk_get_instance_proc_addr,
    void *vk_instance,
    uint64_t *out_vk_surface) {
    // Only resolve libnativewindow.so AHB helpers here; never call init_icd()
    // so system Vulkan (libvulkan.so) does not attempt to dlopen Turnip.
    init_nativewindow_symbols();
    if (!out_vk_surface || !vk_instance) return static_cast<int32_t>(VK_ERROR_INITIALIZATION_FAILED);
    *out_vk_surface = 0;

    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(pfn_vk_get_instance_proc_addr);
    auto instance = reinterpret_cast<VkInstance>(vk_instance);
    PFN_vkCreateAndroidSurfaceKHR create_surface = nullptr;
    if (gipa) {
        create_surface = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(
            gipa(instance, "vkCreateAndroidSurfaceKHR"));
    }
    if (!create_surface) {
        if (find_instance(instance) != nullptr) {
            create_surface = shim_vkCreateAndroidSurfaceKHR;
        } else {
            __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                "vkCreateAndroidSurfaceKHR missing for external VkInstance");
            return static_cast<int32_t>(VK_ERROR_EXTENSION_NOT_PRESENT);
        }
    }

    UmeshuSocketNativeWindow *win = create_socket_native_window(hwnd, width, height);
    VkAndroidSurfaceCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    ci.window = reinterpret_cast<ANativeWindow *>(&win->base);

    VkSurfaceKHR surf = VK_NULL_HANDLE;
    VkResult res = create_surface(instance, &ci, nullptr, &surf);
    // Release our initial ref; VkSurfaceKHR now owns its own reference when res == VK_SUCCESS.
    win->base.common.decRef(&win->base.common);
    if (res != VK_SUCCESS || surf == VK_NULL_HANDLE) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                            "umeshu_dxvk_create_vulkan_surface(hwnd=0x%llx, %ux%u) failed: %d",
                            static_cast<unsigned long long>(hwnd), width, height, static_cast<int>(res));
        return static_cast<int32_t>(res != VK_SUCCESS ? res : VK_ERROR_SURFACE_LOST_KHR);
    }
    *out_vk_surface = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(surf));
    return static_cast<int32_t>(VK_SUCCESS);
}

}  // extern "C"
