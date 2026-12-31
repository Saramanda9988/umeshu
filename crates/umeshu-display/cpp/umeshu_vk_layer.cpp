#ifdef __APPLE__
#ifndef VK_USE_PLATFORM_METAL_EXT
#define VK_USE_PLATFORM_METAL_EXT 1
#endif
#ifndef VK_USE_PLATFORM_MACOS_MVK
#define VK_USE_PLATFORM_MACOS_MVK 1
#endif
#endif
#include "umeshu_vk_display_core.hpp"
#include "macos_host_present.hpp"
#include "umeshu_diagnostic_unix.h"
#include <vulkan/vk_layer.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#define EXPORT extern "C" __attribute__((visibility("default"))) VKAPI_ATTR
EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char *);
EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice, const char *);

namespace {
constexpr char name[] = "VK_LAYER_UMESHU_display";
constexpr auto rgba = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto transfer = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr auto all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
constexpr auto general = VK_IMAGE_LAYOUT_GENERAL;
constexpr auto dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
constexpr auto src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr auto present = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
using umeshu_display::DamageRegions;
using Rect = umeshu_display_rect;
using Clock = std::chrono::steady_clock;
using Lock = std::lock_guard<std::mutex>;

template<class T> T info(VkStructureType type) {
    T value{};
    value.sType = type;
    return value;
}

template<class H> H make_virtual_handle(const void *ptr) {
    if constexpr (std::is_pointer_v<H>) return reinterpret_cast<H>(const_cast<void *>(ptr));
    else return static_cast<H>(reinterpret_cast<uintptr_t>(ptr));
}

bool equal(const char *a, const char *b) { return a && !std::strcmp(a, b); }

struct Config {
    uint32_t mode = 0;
    uint32_t style = UMESHU_DISPLAY_STYLE_NONE;
    bool dedup = true, hud = false, dedither = false;
    bool enabled() const { return mode || dedup || hud || dedither || style; }

    void set(const char *key, const char *value) {
        if (equal(key, "UMESHU_DISPLAY_UPSCALER") || equal(key, "upscaler"))
            mode = equal(value, "fsr1") ? UMESHU_DISPLAY_UPSCALER_FSR1 :
                   equal(value, "anime4k_fast") ? UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST : 0;
        if (equal(key, "UMESHU_DISPLAY_DEDUP") || equal(key, "dedup"))
            dedup = !(equal(value, "0") || equal(value, "off") || equal(value, "false"));
        if (equal(key, "dedither")) dedither = equal(value, "1");
        if (equal(key, "style"))
            style = equal(value, "crt") ? UMESHU_DISPLAY_STYLE_CRT :
                    equal(value, "lcd") ? UMESHU_DISPLAY_STYLE_LCD :
                    equal(value, "warm_paper") ? UMESHU_DISPLAY_STYLE_WARM_PAPER : UMESHU_DISPLAY_STYLE_NONE;
        if (equal(key, "UMESHU_DISPLAY_DAMAGE_OVERLAY") || equal(key, "damage_overlay"))
            hud = equal(value, "1") || equal(value, "on") || equal(value, "true");
    }
};

struct Settings {
    Config base, current;
    std::string file;
    Clock::time_point next{};
    bool allow_scale = true;

    Settings() {
        for (auto key : {"UMESHU_DISPLAY_UPSCALER", "UMESHU_DISPLAY_DEDUP", "UMESHU_DISPLAY_DAMAGE_OVERLAY"})
            base.set(key, std::getenv(key));
        if (auto path = std::getenv("UMESHU_DISPLAY_CONFIG_FILE")) file = path;
        current = base;
        reload();
    }

    bool reload() {
        if (file.empty() || Clock::now() < next) return false;
        next = Clock::now() + std::chrono::seconds(1);
        auto stream = std::fopen(file.c_str(), "r");
        if (!stream) return false;
        Config c = base;
        char line[256], key[64], value[64];
        while (std::fgets(line, sizeof(line), stream))
            if (std::sscanf(line, " %63[A-Za-z_] = %63s", key, value) == 2) c.set(key, value);
        std::fclose(stream);
        if (!allow_scale) c.mode = 0;
        bool recreate = bool(c.mode) != bool(current.mode) || c.enabled() != current.enabled();
        current = c;
        return recreate;
    }
};

struct Instance {
    VkInstance handle{};
    PFN_vkGetInstanceProcAddr get{};
    PFN_GetPhysicalDeviceProcAddr physical{};
    template<class T> T proc(const char *entry) const { return reinterpret_cast<T>(get(handle, entry)); }
};

#define DEVICE_PROCS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(GetDeviceQueue2) X(QueueSubmit) X(QueueWaitIdle) \
    X(QueueBindSparse) X(DeviceWaitIdle) X(CreateSwapchainKHR) X(DestroySwapchainKHR) \
    X(GetSwapchainImagesKHR) X(AcquireNextImageKHR) X(AcquireNextImage2KHR) X(QueuePresentKHR) \
    X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(ResetCommandPool) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdPipelineBarrier) X(CmdCopyImage) X(CmdBlitImage) \
    X(CmdCopyImageToBuffer) X(CreateSemaphore) X(DestroySemaphore) X(CreateFence) X(DestroyFence) \
    X(WaitForFences) X(ResetFences) X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) \
    X(BindImageMemory) X(CreateImageView) X(DestroyImageView) X(CreateBuffer) X(DestroyBuffer) \
    X(GetBufferMemoryRequirements) X(BindBufferMemory) X(AllocateMemory) X(FreeMemory) \
    X(MapMemory) X(UnmapMemory)

struct Chain;
struct Device;
struct SurfaceRecord {
    VkInstance owner{};
    umeshu_display::macos_host::SurfaceBinding binding{};
};
std::mutex dispatch_mutex;
std::unordered_map<void *, Instance> instances;
std::unordered_map<void *, std::shared_ptr<Device>> devices;
std::unordered_map<VkSurfaceKHR, SurfaceRecord> surfaces;
struct QueueData {
    Device *owner;
    uint32_t family;
};
std::unordered_map<VkQueue, QueueData> queues;

struct Device {
    VkDevice handle{};
    VkPhysicalDevice gpu{};
    PFN_vkGetDeviceProcAddr get{};
    PFN_vkSetDeviceLoaderData set_loader{};
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR caps{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkPhysicalDeviceLimits limits{};
    uint32_t family = VK_QUEUE_FAMILY_IGNORED;
    VkQueue queue{};
    std::mutex mutex, queue_mutex;
    std::unordered_map<VkSwapchainKHR, std::shared_ptr<Chain>> chains;

#define DECLARE(f) PFN_vk##f f{};
    DEVICE_PROCS(DECLARE)
#undef DECLARE
    template<class T> T proc(const char *entry) const { return reinterpret_cast<T>(get(handle, entry)); }
    std::shared_ptr<Chain> find(VkSwapchainKHR swap) {
        Lock lock(mutex);
        auto it = chains.find(swap);
        return it == chains.end() ? nullptr : it->second;
    }
    void remember(VkQueue q, uint32_t index) {
        Lock lock(dispatch_mutex);
        if (q) queues[q] = {this, index};
    }
    // Acquire submits on a queue that the application may use concurrently.
    std::unique_lock<std::mutex> guard(VkQueue q) {
        std::unique_lock<std::mutex> lock(queue_mutex, std::defer_lock);
        if (q == queue) lock.lock();
        return lock;
    }
    VkResult submit(VkQueue q, uint32_t n, const VkSubmitInfo *submits, VkFence fence) {
        auto lock = guard(q);
        return QueueSubmit(q, n, submits, fence);
    }
    VkResult show(VkQueue q, const VkPresentInfoKHR *p) {
        auto lock = guard(q);
        return QueuePresentKHR(q, p);
    }
    bool allocate_memory(VkDeviceMemory &out, VkDeviceSize size, uint32_t bits,
                         VkMemoryPropertyFlags required) const {
        if (!AllocateMemory) return false;
        auto choose = [&](VkMemoryPropertyFlags flags) -> uint32_t {
            for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
                if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags)
                    return i;
            return UINT32_MAX;
        };
        uint32_t index = choose(required);
        if (index == UINT32_MAX && required == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) index = choose(0);
        if (index == UINT32_MAX) return false;
        auto ai = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        ai.allocationSize = size;
        ai.memoryTypeIndex = index;
        return AllocateMemory(handle, &ai, nullptr, &out) == VK_SUCCESS;
    }
};

template<class H> void *key(H h) { return h ? *reinterpret_cast<void **>(h) : nullptr; }
template<class H> Instance instance(H h) {
    Lock lock(dispatch_mutex);
    auto it = instances.find(key(h));
    return it == instances.end() ? Instance{} : it->second;
}
template<class H> std::shared_ptr<Device> device(H h) {
    Lock lock(dispatch_mutex);
    auto it = devices.find(key(h));
    return it == devices.end() ? nullptr : it->second;
}

Device *device(VkQueue q, uint32_t *family = nullptr) {
    Lock lock(dispatch_mutex);
    auto it = queues.find(q);
    if (it != queues.end()) {
        if (family) *family = it->second.family;
        return it->second.owner;
    }
    auto d = devices.find(key(q));
    return d == devices.end() ? nullptr : d->second.get();
}

template<class T> T *loader_info(const void *next, VkStructureType type, VkLayerFunction fn) {
    for (auto p = static_cast<const VkBaseInStructure *>(next); p; p = p->pNext)
        if (p->sType == type && reinterpret_cast<const T *>(p)->function == fn)
            return const_cast<T *>(reinterpret_cast<const T *>(p));
    return nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkCreateInstance(const VkInstanceCreateInfo *ci,
        const VkAllocationCallbacks *alloc, VkInstance *out) {
    auto link = loader_info<VkLayerInstanceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
                                                        VK_LAYER_LINK_INFO);
    if (!link || !link->u.pLayerInfo || !link->u.pLayerInfo->pfnNextGetInstanceProcAddr)
        return VK_ERROR_INITIALIZATION_FAILED;
    auto entry = link->u.pLayerInfo;
    Instance i{{}, entry->pfnNextGetInstanceProcAddr, entry->pfnNextGetPhysicalDeviceProcAddr};
    link->u.pLayerInfo = entry->pNext;
    auto create = i.proc<PFN_vkCreateInstance>("vkCreateInstance");
    if (!create) return VK_ERROR_INITIALIZATION_FAILED;
    auto result = create(ci, alloc, out);
    if (result != VK_SUCCESS) return result;
    i.handle = *out;
    try {
        Lock lock(dispatch_mutex);
        instances[key(*out)] = i;
        return VK_SUCCESS;
    } catch (...) {
        i.proc<PFN_vkDestroyInstance>("vkDestroyInstance")(*out, alloc);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
}

VKAPI_ATTR void VKAPI_CALL layer_vkDestroyInstance(VkInstance handle, const VkAllocationCallbacks *alloc) {
    auto i = instance(handle);
    if (!i.get) return;
    std::vector<umeshu_display::macos_host::SurfaceBinding> removed;
    {
        Lock lock(dispatch_mutex);
        for (auto it = surfaces.begin(); it != surfaces.end();) {
            if (it->second.owner == handle) {
                removed.push_back(std::move(it->second.binding));
                it = surfaces.erase(it);
            } else {
                ++it;
            }
        }
        instances.erase(key(handle));
    }
    i.proc<PFN_vkDestroyInstance>("vkDestroyInstance")(handle, alloc);
}

bool find_surface_binding(VkSurfaceKHR surface, umeshu_display::macos_host::SurfaceBinding &out) {
    if (!surface) return false;
    Lock lock(dispatch_mutex);
    auto it = surfaces.find(surface);
    if (it == surfaces.end()) return false;
    out = it->second.binding;
    return true;
}

void remember_surface(VkInstance inst, VkSurfaceKHR surface, const void *metal_layer) {
    auto binding = umeshu_display::macos_host::bind_surface(metal_layer);
    try {
        Lock lock(dispatch_mutex);
        surfaces[surface] = {inst, std::move(binding)};
    } catch (...) { /* Surface remains usable without metadata; binding releases on unwind. */ }
}

#ifdef VK_EXT_metal_surface
VKAPI_ATTR VkResult VKAPI_CALL layer_vkCreateMetalSurfaceEXT(VkInstance h,
        const VkMetalSurfaceCreateInfoEXT *ci, const VkAllocationCallbacks *alloc, VkSurfaceKHR *out) {
    auto i = instance(h);
    auto next = i.proc<PFN_vkCreateMetalSurfaceEXT>("vkCreateMetalSurfaceEXT");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    auto r = next(h, ci, alloc, out);
    if (r == VK_SUCCESS && out && *out) remember_surface(h, *out, ci ? ci->pLayer : nullptr);
    return r;
}
#endif

#ifdef VK_MVK_macos_surface
VKAPI_ATTR VkResult VKAPI_CALL layer_vkCreateMacOSSurfaceMVK(VkInstance h,
        const VkMacOSSurfaceCreateInfoMVK *ci, const VkAllocationCallbacks *alloc, VkSurfaceKHR *out) {
    auto i = instance(h);
    auto next = i.proc<PFN_vkCreateMacOSSurfaceMVK>("vkCreateMacOSSurfaceMVK");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    auto r = next(h, ci, alloc, out);
    if (r == VK_SUCCESS && out && *out) remember_surface(h, *out, ci ? ci->pView : nullptr);
    return r;
}
#endif

VKAPI_ATTR void VKAPI_CALL layer_vkDestroySurfaceKHR(VkInstance h, VkSurfaceKHR surface,
        const VkAllocationCallbacks *alloc) {
    auto i = instance(h);
    umeshu_display::macos_host::SurfaceBinding removed;
    {
        Lock lock(dispatch_mutex);
        auto it = surfaces.find(surface);
        if (it != surfaces.end()) {
            removed = std::move(it->second.binding);
            surfaces.erase(it);
        }
    }
    if (auto next = i.proc<PFN_vkDestroySurfaceKHR>("vkDestroySurfaceKHR"))
        next(h, surface, alloc);
}

template<class NextFn>
VkResult query_surface_capabilities(VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR *caps, NextFn &&call_next) {
    umeshu_display::macos_host::SurfaceBinding binding{};
    const bool known = find_surface_binding(surface, binding);
    const bool host_enabled = umeshu_display::macos_host::host_swapchain_enabled(known ? &binding : nullptr);
    if (host_enabled && known && binding.wine_managed) {
        // Synchronize the underlying offscreen CAMetalLayer with the real Win32
        // client rect before MoltenVK queries capabilities so currentExtent and
        // any MoltenVK fallback swapchain stay consistent without faking sizes.
        const int sync_rc = umeshu_display::macos_host::sync_surface_extent(binding, nullptr, nullptr);
        if (sync_rc == -ENOENT) return VK_ERROR_SURFACE_LOST_KHR;
    }
    auto r = call_next();
    if (r == VK_SUCCESS && host_enabled && caps) {
        caps->maxImageExtent.width =
            std::min(caps->maxImageExtent.width, umeshu_display::macos_host::kMaxDimension);
        caps->maxImageExtent.height =
            std::min(caps->maxImageExtent.height, umeshu_display::macos_host::kMaxDimension);
        caps->minImageExtent.width =
            std::min(caps->minImageExtent.width, caps->maxImageExtent.width);
        caps->minImageExtent.height =
            std::min(caps->minImageExtent.height, caps->maxImageExtent.height);
        if (caps->currentExtent.width != UINT32_MAX)
            caps->currentExtent.width =
                std::min(caps->currentExtent.width, caps->maxImageExtent.width);
        if (caps->currentExtent.height != UINT32_MAX)
            caps->currentExtent.height =
                std::min(caps->currentExtent.height, caps->maxImageExtent.height);
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice gpu,
        VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR *caps) {
    auto i = instance(gpu);
    auto next = i.proc<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>("vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    return query_surface_capabilities(surface, caps, [&] { return next(gpu, surface, caps); });
}

#ifdef VK_KHR_get_surface_capabilities2
VKAPI_ATTR VkResult VKAPI_CALL layer_vkGetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice gpu,
        const VkPhysicalDeviceSurfaceInfo2KHR *surface_info, VkSurfaceCapabilities2KHR *caps) {
    auto i = instance(gpu);
    auto next = i.proc<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>("vkGetPhysicalDeviceSurfaceCapabilities2KHR");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    return query_surface_capabilities(
        surface_info ? surface_info->surface : VK_NULL_HANDLE,
        caps ? &caps->surfaceCapabilities : nullptr,
        [&] { return next(gpu, surface_info, caps); });
}
#endif

VKAPI_ATTR VkResult VKAPI_CALL layer_vkCreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *ci,
        const VkAllocationCallbacks *alloc, VkDevice *out) {
    auto i = instance(gpu);
    auto link = loader_info<VkLayerDeviceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
                                                     VK_LAYER_LINK_INFO);
    if (!i.get || !link || !link->u.pLayerInfo || !link->u.pLayerInfo->pfnNextGetInstanceProcAddr)
        return VK_ERROR_INITIALIZATION_FAILED;
    auto callback = loader_info<VkLayerDeviceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
                                                         VK_LOADER_DATA_CALLBACK);
    auto entry = link->u.pLayerInfo;
    auto create = reinterpret_cast<PFN_vkCreateDevice>(entry->pfnNextGetInstanceProcAddr(i.handle, "vkCreateDevice"));
    auto get = entry->pfnNextGetDeviceProcAddr;
    auto set_loader = callback ? callback->u.pfnSetDeviceLoaderData : nullptr;
    link->u.pLayerInfo = entry->pNext;
    if (!create || !get) return VK_ERROR_INITIALIZATION_FAILED;
    auto result = create(gpu, ci, alloc, out);
    if (result != VK_SUCCESS) return result;
    try {
        auto d = std::make_shared<Device>();
        d->handle = *out;
        d->gpu = gpu;
        d->get = get;
        d->set_loader = set_loader;
#define LOAD(f) d->f = d->proc<PFN_vk##f>("vk" #f);
        DEVICE_PROCS(LOAD)
#undef LOAD
#undef DEVICE_PROCS
        d->caps = i.proc<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>("vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        auto properties = i.proc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties");
        auto memory = i.proc<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties");
        auto families = i.proc<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties");
        if (properties && memory && families && d->GetDeviceQueue && d->CreateSwapchainKHR) {
            VkPhysicalDeviceProperties props{};
            properties(gpu, &props);
            d->limits = props.limits;
            memory(gpu, &d->memory);
            uint32_t count = 0;
            families(gpu, &count, nullptr);
            std::vector<VkQueueFamilyProperties> props_by_family(count);
            families(gpu, &count, props_by_family.data());
            constexpr auto required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            for (uint32_t j = 0; j < ci->queueCreateInfoCount; ++j) {
                auto &q = ci->pQueueCreateInfos[j];
                auto f = q.queueFamilyIndex;
                if (q.flags || !q.queueCount || f >= count || (props_by_family[f].queueFlags & required) != required) continue;
                d->family = f;
                d->GetDeviceQueue(*out, f, 0, &d->queue);
                if (d->queue && set_loader && set_loader(*out, d->queue) != VK_SUCCESS) d->queue = {};
                break;
            }
        }
        Lock lock(dispatch_mutex);
        devices[key(*out)] = d;
        try {
            if (d->queue) queues[d->queue] = {d.get(), d->family};
        } catch (...) {
            devices.erase(key(*out));
            throw;
        }
        return VK_SUCCESS;
    } catch (...) {
        reinterpret_cast<PFN_vkDestroyDevice>(get(*out, "vkDestroyDevice"))(*out, alloc);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
}

VKAPI_ATTR void VKAPI_CALL layer_vkDestroyDevice(VkDevice handle, const VkAllocationCallbacks *alloc) {
    auto d = device(handle);
    if (!d) return;
    {
        Lock lock(dispatch_mutex);
        for (auto it = queues.begin(); it != queues.end();) {
            if (it->second.owner == d.get()) it = queues.erase(it);
            else ++it;
        }
        devices.erase(key(handle));
    }
    d->chains.clear();
    d->DestroyDevice(handle, alloc);
}

VKAPI_ATTR void VKAPI_CALL layer_vkGetDeviceQueue(VkDevice h, uint32_t f, uint32_t i, VkQueue *out) {
    auto d = device(h);
    d->GetDeviceQueue(h, f, i, out);
    d->remember(*out, f);
}
VKAPI_ATTR void VKAPI_CALL layer_vkGetDeviceQueue2(VkDevice h, const VkDeviceQueueInfo2 *ci, VkQueue *out) {
    auto d = device(h);
    d->GetDeviceQueue2(h, ci, out);
    d->remember(*out, ci->queueFamilyIndex);
}
VKAPI_ATTR VkResult VKAPI_CALL layer_vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    return device(q)->submit(q, n, s, f);
}
VKAPI_ATTR VkResult VKAPI_CALL layer_vkQueueWaitIdle(VkQueue q) {
    auto d = device(q);
    auto lock = d->guard(q);
    return d->QueueWaitIdle(q);
}
VKAPI_ATTR VkResult VKAPI_CALL layer_vkDeviceWaitIdle(VkDevice h) {
    auto d = device(h);
    Lock lock(d->queue_mutex);
    return d->DeviceWaitIdle(h);
}
VKAPI_ATTR VkResult VKAPI_CALL layer_vkQueueBindSparse(VkQueue q, uint32_t n, const VkBindSparseInfo *s, VkFence f) {
    auto d = device(q);
    auto lock = d->guard(q);
    return d->QueueBindSparse(q, n, s, f);
}
#ifdef VK_KHR_synchronization2
#define SUBMIT2(fn) \
VKAPI_ATTR VkResult VKAPI_CALL layer_vk##fn(VkQueue q, uint32_t n, const VkSubmitInfo2KHR *s, VkFence f) { \
    auto d = device(q); \
    auto lock = d->guard(q); \
    return d->proc<PFN_vkQueueSubmit2KHR>("vk" #fn)(q, n, s, f); \
}
SUBMIT2(QueueSubmit2)
SUBMIT2(QueueSubmit2KHR)
#undef SUBMIT2
#endif

struct Image {
    VkImage handle{};
    VkDeviceMemory memory{};
    VkImageView view{};
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

struct Slot {
    Image game, real;
    bool acquired = false;
    VkSemaphore ready{}; // Reuse only after WSI returns this particular real image.
    DamageRegions debt, overlay;
};

struct Chain {
    Device &d;
    Settings settings;
    std::mutex mutex;
    std::condition_variable available;
    umeshu_display::VkDisplayCore core;
    VkSwapchainKHR swap{};
    VkExtent2D size{}, output{};
    VkFormat format{};
    std::vector<Slot> slots;
    uint32_t cursor = 0, pending = UINT32_MAX;
    bool retired = false, storage = false, bgra = false;
    bool host_virtual = false, host_session_acquired = false;
    bool host_swizzle_bgra = false, host_needs_blit = false;
    umeshu_display::macos_host::SurfaceBinding host_surface{};
    VkExtent2D host_created_extent{};
    uint64_t host_tracked_window_id = 0;
    struct HostPresentRecord {
        uint64_t present_id = 0;
        uint64_t window_id = 0;
        uint64_t frame_digest = 0;
    };
    std::array<HostPresentRecord, 16> host_presents{};
    size_t next_host_present = 0;
    // DXVK waits on a separate thread, possibly several presents later.
    // Each skipped ID refers to the most recent actually submitted picture.
    std::array<uint64_t, 16> real_ids{};
    size_t next_id = 0;
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkFence fence{};
    VkSemaphore acquire_sem{};
    VkBuffer readback_buf{};
    VkDeviceMemory readback_memory{};
    void *readback_mapped = nullptr;
    Image staging, normalized, encoded_input, encoded_output, readback_rgba;
    DamageRegions staging_overlay;
    explicit Chain(Device &dev) : d(dev) {}

    void release(Image &image) {
        if (image.view) d.DestroyImageView(d.handle, image.view, nullptr);
        if (image.handle) d.DestroyImage(d.handle, image.handle, nullptr);
        if (image.memory) d.FreeMemory(d.handle, image.memory, nullptr);
        image = {};
    }
    ~Chain() {
        if (pool) {
            Lock lock(d.queue_mutex);
            d.DeviceWaitIdle(d.handle);
            d.DestroyCommandPool(d.handle, pool, nullptr);
        }
        core.destroy();
        if (acquire_sem) d.DestroySemaphore(d.handle, acquire_sem, nullptr);
        if (fence) d.DestroyFence(d.handle, fence, nullptr);
        if (readback_mapped && readback_memory && d.UnmapMemory)
            d.UnmapMemory(d.handle, readback_memory);
        if (readback_buf && d.DestroyBuffer) d.DestroyBuffer(d.handle, readback_buf, nullptr);
        if (readback_memory && d.FreeMemory) d.FreeMemory(d.handle, readback_memory, nullptr);
        for (auto &s : slots) {
            if (s.ready) d.DestroySemaphore(d.handle, s.ready, nullptr);
            if (s.real.view) d.DestroyImageView(d.handle, s.real.view, nullptr);
            release(s.game);
        }
        release(staging);
        release(normalized);
        release(encoded_input);
        release(encoded_output);
        release(readback_rgba);
        if (host_session_acquired)
            umeshu_display::macos_host::HostFrameSender::shared().release_session(host_tracked_window_id);
    }

    bool prepare(VkSwapchainCreateInfoKHR &ci) {
        auto &c = settings.current;
        if (!c.enabled() || !d.queue || ci.imageArrayLayers != 1 ||
            (ci.flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR) ||
            !d.AcquireNextImageKHR || !d.GetSwapchainImagesKHR || !d.QueuePresentKHR ||
            !d.CreateCommandPool || !d.DestroyCommandPool || !d.AllocateCommandBuffers ||
            !d.ResetCommandPool || !d.BeginCommandBuffer || !d.EndCommandBuffer ||
            !d.CreateSemaphore || !d.DestroySemaphore || !d.CreateFence || !d.DestroyFence ||
            !d.WaitForFences || !d.ResetFences || !d.QueueSubmit || !d.DeviceWaitIdle) return false;
        format = ci.imageFormat;
        bgra = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
        if (bgra ? !d.CmdBlitImage : (format != rgba && format != VK_FORMAT_R8G8B8A8_SRGB)) return false;
        if (ci.imageSharingMode == VK_SHARING_MODE_CONCURRENT &&
            std::find(ci.pQueueFamilyIndices, ci.pQueueFamilyIndices + ci.queueFamilyIndexCount,
                      d.family) == ci.pQueueFamilyIndices + ci.queueFamilyIndexCount) return false;

        size = ci.imageExtent;
        VkSurfaceCapabilitiesKHR caps{};
        auto max = d.limits.maxImageDimension2D;
        caps.maxImageExtent = {max, max};
        caps.supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (d.caps && d.caps(d.gpu, ci.surface, &caps) != VK_SUCCESS) return false;
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;
        settings.allow_scale = size.width <= std::min(max, caps.maxImageExtent.width) / 2 &&
                               size.height <= std::min(max, caps.maxImageExtent.height) / 2;
        if (!settings.allow_scale) c.mode = 0;
        if (!c.enabled()) return false;
        output = ci.imageExtent = c.mode ? VkExtent2D{size.width * 2, size.height * 2} : size;
        ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        // The HUD shader declares rgba8. A BGRA or sRGB view cannot be bound to it.
        storage = c.hud && format == rgba && (caps.supportedUsageFlags & VK_IMAGE_USAGE_STORAGE_BIT);
        if (storage) ci.imageUsage |= VK_IMAGE_USAGE_STORAGE_BIT;
        ci.clipped = VK_FALSE; // Preserve pixels outside the incremental copies.
        return true;
    }

    bool view(Image &image, VkFormat fmt) {
        auto vi = info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        vi.image = image.handle;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = fmt;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        return d.CreateImageView(d.handle, &vi, nullptr, &image.view) == VK_SUCCESS;
    }

    bool create(Image &image, VkExtent2D extent, VkFormat fmt, VkImageUsageFlags usage,
                const VkSwapchainCreateInfoKHR *guest = nullptr) {
        auto ci = info<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = fmt;
        ci.extent = {extent.width, extent.height, 1};
        ci.mipLevels = ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = usage;
        if (guest) {
            ci.sharingMode = guest->imageSharingMode;
            ci.queueFamilyIndexCount = guest->queueFamilyIndexCount;
            ci.pQueueFamilyIndices = guest->pQueueFamilyIndices;
            if (guest->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR)
                ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        }
        if (d.CreateImage(d.handle, &ci, nullptr, &image.handle) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        d.GetImageMemoryRequirements(d.handle, image.handle, &req);
        if (!d.allocate_memory(image.memory, req.size, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ||
            d.BindImageMemory(d.handle, image.handle, image.memory, 0) != VK_SUCCESS) return false;
        return !(usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT)) || view(image, fmt);
    }

    VkResult check_host_extent_status() const {
        if (!host_virtual || !host_surface.wine_managed || !host_surface.driver_surface)
            return VK_SUCCESS;
        uint32_t w = 0, h = 0;
        const int rc = umeshu_display::macos_host::get_surface_extent(host_surface, &w, &h);
        if (rc == -ENOENT) return VK_ERROR_OUT_OF_DATE_KHR;
        if (rc != 0 || !w || !h) return VK_SUCCESS;
        if ((w != size.width || h != size.height) &&
            (w != host_created_extent.width || h != host_created_extent.height)) {
            return VK_SUBOPTIMAL_KHR;
        }
        return VK_SUCCESS;
    }

    bool init_host(const VkSwapchainCreateInfoKHR &guest,
                   const umeshu_display::macos_host::SurfaceBinding &binding,
                   VkExtent2D created_extent) {
        const uint32_t max_dim = d.limits.maxImageDimension2D
            ? std::min(d.limits.maxImageDimension2D, umeshu_display::macos_host::kMaxDimension)
            : umeshu_display::macos_host::kMaxDimension;
        if (!d.queue || guest.imageArrayLayers != 1 ||
            (guest.flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR) ||
            !guest.imageExtent.width || !guest.imageExtent.height ||
            guest.imageExtent.width > max_dim || guest.imageExtent.height > max_dim ||
            guest.minImageCount > 64 ||
            !d.CreateCommandPool || !d.DestroyCommandPool || !d.AllocateCommandBuffers ||
            !d.ResetCommandPool || !d.BeginCommandBuffer || !d.EndCommandBuffer ||
            !d.CmdPipelineBarrier || !d.CmdCopyImageToBuffer || !d.CreateImage || !d.DestroyImage ||
            !d.GetImageMemoryRequirements || !d.BindImageMemory || !d.CreateBuffer || !d.DestroyBuffer ||
            !d.GetBufferMemoryRequirements || !d.BindBufferMemory || !d.AllocateMemory || !d.FreeMemory ||
            !d.MapMemory || !d.UnmapMemory || !d.CreateFence || !d.DestroyFence ||
            !d.WaitForFences || !d.ResetFences || !d.QueueSubmit || !d.DeviceWaitIdle)
            return false;
        if (guest.imageSharingMode == VK_SHARING_MODE_CONCURRENT &&
            std::find(guest.pQueueFamilyIndices, guest.pQueueFamilyIndices + guest.queueFamilyIndexCount,
                      d.family) == guest.pQueueFamilyIndices + guest.queueFamilyIndexCount)
            return false;

        format = guest.imageFormat;
        size = output = guest.imageExtent;
        if (format == rgba || format == VK_FORMAT_R8G8B8A8_SRGB) {
            host_swizzle_bgra = false;
            host_needs_blit = false;
        } else if (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB) {
            host_swizzle_bgra = true;
            host_needs_blit = false;
        } else if (d.CmdBlitImage) {
            host_swizzle_bgra = false;
            host_needs_blit = true;
        } else {
            return false;
        }

        if (!umeshu_display::macos_host::HostFrameSender::shared().acquire_session()) return false;
        host_session_acquired = true;
        host_surface = binding;
        host_created_extent = created_extent;
        host_virtual = true;

        const uint32_t count = std::max(guest.minImageCount, 3u);
        slots.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            auto &s = slots[i];
            s.game.layout = present;
            if (!create(s.game, size, format, guest.imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &guest))
                return false;
        }
        if (host_needs_blit && !create(readback_rgba, size, rgba, transfer)) return false;

        const VkDeviceSize readback_bytes = VkDeviceSize(size.width) * size.height * 4;
        auto bi = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        bi.size = readback_bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (d.CreateBuffer(d.handle, &bi, nullptr, &readback_buf) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        d.GetBufferMemoryRequirements(d.handle, readback_buf, &req);
        const VkDeviceSize alloc_size = std::max(req.size, readback_bytes);
        if (!d.allocate_memory(readback_memory, alloc_size, req.memoryTypeBits,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) ||
            d.BindBufferMemory(d.handle, readback_buf, readback_memory, 0) != VK_SUCCESS ||
            d.MapMemory(d.handle, readback_memory, 0, readback_bytes, 0, &readback_mapped) != VK_SUCCESS ||
            !readback_mapped)
            return false;

        auto fc = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        auto pc = info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        pc.queueFamilyIndex = d.family;
        if (d.CreateFence(d.handle, &fc, nullptr, &fence) != VK_SUCCESS ||
            d.CreateCommandPool(d.handle, &pc, nullptr, &pool) != VK_SUCCESS)
            return false;
        auto ai = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        ai.commandPool = pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        return d.AllocateCommandBuffers(d.handle, &ai, &cmd) == VK_SUCCESS &&
               (!d.set_loader || d.set_loader(d.handle, cmd) == VK_SUCCESS);
    }

    bool configure() {
        auto &c = settings.current;
        core.set_dedup_enabled(c.dedup);
        core.set_damage_overlay(c.hud);
        core.set_effects(c.dedither, c.style);
        core.set_upscaler_mode(c.mode);
        bool rebuilt = false;
        if (!core.configure(size.width, size.height, nullptr, &rebuilt)) return false;
        if (rebuilt) {
            staging_overlay = {};
            for (auto &s : slots) {
                s.overlay = {};
                s.debt = DamageRegions({0, 0, output.width, output.height});
            }
        }
        if (!core.needs_output_pool()) return true;
        if ((bgra || (c.hud && !storage)) && !staging.handle &&
            !create(staging, output, rgba, transfer | VK_IMAGE_USAGE_STORAGE_BIT)) return false;
        return format != VK_FORMAT_B8G8R8A8_SRGB || encoded_output.handle ||
               create(encoded_output, output, VK_FORMAT_B8G8R8A8_UNORM, transfer);
    }

    bool init(const VkSwapchainCreateInfoKHR &guest) {
        uint32_t count = 0;
        if (d.GetSwapchainImagesKHR(d.handle, swap, &count, nullptr) != VK_SUCCESS || !count) return false;
        std::vector<VkImage> real(count);
        if (d.GetSwapchainImagesKHR(d.handle, swap, &count, real.data()) != VK_SUCCESS || !count) return false;
        slots.resize(count);
        if (!core.init(d.handle, d.get, d.memory, d.limits, std::clamp(count, 2u, 8u)) || !configure()) return false;
        // Keep the retained RGBA8 reference and the diff sampler in the same
        // channel order and byte domain, including for sRGB guest attachments.
        if (format != rgba && !create(normalized, size, rgba, transfer | VK_IMAGE_USAGE_SAMPLED_BIT)) return false;
        if (format == VK_FORMAT_B8G8R8A8_SRGB &&
            !create(encoded_input, size, VK_FORMAT_B8G8R8A8_UNORM, transfer)) return false;

        auto sem = info<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        for (uint32_t i = 0; i < count; ++i) {
            auto &s = slots[i];
            s.real.handle = real[i];
            s.game.layout = present;
            if (!create(s.game, size, format, guest.imageUsage | VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &guest) || (storage && !view(s.real, rgba)) ||
                d.CreateSemaphore(d.handle, &sem, nullptr, &s.ready) != VK_SUCCESS) return false;
        }
        auto fc = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        auto pc = info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        pc.queueFamilyIndex = d.family;
        if (d.CreateSemaphore(d.handle, &sem, nullptr, &acquire_sem) != VK_SUCCESS ||
            d.CreateFence(d.handle, &fc, nullptr, &fence) != VK_SUCCESS ||
            d.CreateCommandPool(d.handle, &pc, nullptr, &pool) != VK_SUCCESS) return false;
        auto ai = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        ai.commandPool = pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        return d.AllocateCommandBuffers(d.handle, &ai, &cmd) == VK_SUCCESS &&
               (!d.set_loader || d.set_loader(d.handle, cmd) == VK_SUCCESS);
    }

    VkResult wait(uint64_t timeout = UINT64_MAX) {
        if (pending == UINT32_MAX) return VK_SUCCESS;
        auto r = d.WaitForFences(d.handle, 1, &fence, VK_TRUE, timeout);
        if (r == VK_SUCCESS) {
            pending = UINT32_MAX;
            r = d.ResetFences(d.handle, 1, &fence);
        }
        return r;
    }

    VkResult acquire(uint64_t timeout, VkSemaphore signal, VkFence complete, uint32_t *index) {
        std::unique_lock<std::mutex> lock(mutex);
        if (!host_virtual && settings.reload()) retired = true;
        if (retired) return VK_ERROR_OUT_OF_DATE_KHR;
        if (!swap) return VK_NOT_READY; // File watcher for an unmodified swapchain.
        auto start = Clock::now();
        auto ready = [&] {
            if (retired) return true;
            for (uint32_t n = 0; n < slots.size(); ++n) {
                auto i = (cursor + n) % slots.size();
                if (!slots[i].acquired && i != pending) {
                    cursor = i;
                    return true;
                }
            }
            if (pending == UINT32_MAX || slots[pending].acquired) return false;
            cursor = pending;
            return true;
        };
        if (!timeout && !ready()) return VK_NOT_READY;
        if (timeout >= INT64_MAX) available.wait(lock, ready);
        else if (!available.wait_for(lock, std::chrono::nanoseconds(timeout), ready)) return VK_TIMEOUT;
        if (retired) return VK_ERROR_OUT_OF_DATE_KHR;
        if (pending == cursor) {
            uint64_t elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
            auto r = wait(timeout == UINT64_MAX ? timeout : timeout - std::min(timeout, elapsed));
            if (r != VK_SUCCESS) return !timeout && r == VK_TIMEOUT ? VK_NOT_READY : r;
        }
        const VkResult extent_status = host_virtual ? check_host_extent_status() : VK_SUCCESS;
        if (extent_status == VK_ERROR_OUT_OF_DATE_KHR) {
            retired = true;
            available.notify_all();
            return VK_ERROR_OUT_OF_DATE_KHR;
        }
        auto s = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        s.signalSemaphoreCount = signal ? 1 : 0;
        s.pSignalSemaphores = &signal;
        auto r = d.submit(d.queue, 1, &s, complete);
        if (r == VK_SUCCESS) {
            slots[cursor].acquired = true;
            *index = cursor;
            cursor = (cursor + 1) % slots.size();
            if (extent_status == VK_SUBOPTIMAL_KHR) return VK_SUBOPTIMAL_KHR;
        }
        return r;
    }

    void transition(Image &im, VkImageLayout layout) {
        auto b = info<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        b.image = im.handle;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.oldLayout = im.layout;
        b.newLayout = layout;
        if (im.layout != VK_IMAGE_LAYOUT_UNDEFINED) b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        if (layout != present) b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        d.CmdPipelineBarrier(cmd, all, all, 0, 0, nullptr, 0, nullptr, 1, &b);
        im.layout = layout;
    }

    void copy(Image &from, Image &to, Rect r, bool convert = false) {
        if (!r.width || !r.height) return;
        if (to.layout != dst) transition(to, dst);
        if (convert) {
            VkImageBlit b{};
            b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            b.srcOffsets[0] = b.dstOffsets[0] = {int32_t(r.x), int32_t(r.y), 0};
            b.srcOffsets[1] = b.dstOffsets[1] = {int32_t(r.x + r.width), int32_t(r.y + r.height), 1};
            d.CmdBlitImage(cmd, from.handle, from.layout, to.handle, dst, 1, &b, VK_FILTER_NEAREST);
        } else {
            VkImageCopy c{};
            c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            c.srcOffset = c.dstOffset = {int32_t(r.x), int32_t(r.y), 0};
            c.extent = {r.width, r.height, 1};
            d.CmdCopyImage(cmd, from.handle, from.layout, to.handle, dst, 1, &c);
        }
    }

    Image &input(Image &game) {
        transition(game, general);
        if (!normalized.handle) return game;
        Rect full{0, 0, size.width, size.height};
        if (encoded_input.handle) {
            copy(game, encoded_input, full);
            transition(encoded_input, src);
        }
        copy(encoded_input.handle ? encoded_input : game, normalized, full, bgra);
        transition(normalized, general);
        return normalized;
    }

    void render(Image &game, Image &current, Slot &s, umeshu_display_decision p) {
        auto changed = core.plan_regions(false);
        core.record_update_prev_input(cmd, current.handle, general, core.plan_input_regions(p));

        // Real WSI indices need not follow the CPU planner's slot rotation.
        // A fresh planner slot can report full legacy bounds even on sparse frames.
        s.debt.include(changed);
        if (!core.needs_output_pool()) {
            for (auto r : s.debt) copy(game, s.real, r);
        } else {
            auto &target = staging.handle ? staging : s.real;
            auto &border = staging.handle ? staging_overlay : s.overlay;
            const auto presented = core.record_render_to_output(cmd, target.handle, target.view,
                target.layout, p, staging.handle ? changed : s.debt, border);
            if (staging.handle) {
                // Staging has its own overlay history. Propagate its erasures
                // to every real image, including images acquired much later.
                changed = presented;
                s.debt.include(changed);
                transition(staging, src);
                if (encoded_output.handle) {
                    for (auto r : s.debt) copy(staging, encoded_output, r, true);
                    transition(encoded_output, src);
                    for (auto r : s.debt) copy(encoded_output, s.real, r);
                } else {
                    for (auto r : s.debt) copy(staging, s.real, r, bgra);
                }
            }
        }
        for (auto &other : slots) if (&other != &s) other.debt.include(changed);
        s.debt = {};
        transition(s.real, present);
        transition(game, present);
    }

    VkResult begin() {
        auto r = d.ResetCommandPool(d.handle, pool, 0);
        if (r != VK_SUCCESS) return r;
        auto bi = info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        return d.BeginCommandBuffer(cmd, &bi);
    }

    VkResult submit(VkQueue q, uint32_t idx, VkPresentInfoKHR &p, VkSemaphore signal) {
        auto r = d.EndCommandBuffer(cmd);
        if (r != VK_SUCCESS) return r;
        auto s = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        // The usual DXVK submission has a single guest or WSI wait.
        VkSemaphore local[2]{};
        VkPipelineStageFlags masks[2]{all, all};
        std::vector<VkSemaphore> extra;
        std::vector<VkPipelineStageFlags> stages;
        s.waitSemaphoreCount = p.waitSemaphoreCount + (signal ? 1 : 0);
        if (s.waitSemaphoreCount > 2) {
            extra.resize(s.waitSemaphoreCount);
            stages.assign(s.waitSemaphoreCount, all);
        }
        auto waits = extra.empty() ? local : extra.data();
        if (p.waitSemaphoreCount) std::copy_n(p.pWaitSemaphores, p.waitSemaphoreCount, waits);
        if (signal) waits[p.waitSemaphoreCount] = acquire_sem;
        s.pWaitSemaphores = waits;
        s.pWaitDstStageMask = stages.empty() ? masks : stages.data();
        s.commandBufferCount = 1;
        s.pCommandBuffers = &cmd;
        s.signalSemaphoreCount = signal ? 1 : 0;
        s.pSignalSemaphores = &signal;
        r = d.submit(q, 1, &s, fence);
        if (r == VK_SUCCESS) {
            pending = idx;
            p.waitSemaphoreCount = 0;
        }
        return r;
    }

    VkResult finish_local(VkQueue q, const VkPresentInfoKHR &p, VkFence complete) {
        if (!p.waitSemaphoreCount && !complete) return VK_SUCCESS;
        std::vector<VkPipelineStageFlags> stages(p.waitSemaphoreCount, all);
        auto s = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        s.waitSemaphoreCount = p.waitSemaphoreCount;
        s.pWaitSemaphores = p.pWaitSemaphores;
        s.pWaitDstStageMask = stages.data();
        return d.submit(q, 1, &s, complete);
    }

    VkResult frame_host(VkQueue q, VkPresentInfoKHR &p, uint64_t present_id) {
        if (retired) return VK_ERROR_OUT_OF_DATE_KHR;
        const VkResult extent_status = check_host_extent_status();
        if (extent_status == VK_ERROR_OUT_OF_DATE_KHR) return VK_ERROR_OUT_OF_DATE_KHR;

        const auto idx = *p.pImageIndices;
        auto &game = slots[idx].game;
        const uint64_t window_id = umeshu_display::macos_host::resolve_window_id(host_surface);
        if (!window_id) return extent_status;

        auto r = wait();
        if (r != VK_SUCCESS) return r;
        if ((r = begin()) != VK_SUCCESS) return r;

        Image *read_src = &game;
        transition(game, src);
        if (host_needs_blit) {
            copy(game, readback_rgba, {0, 0, size.width, size.height}, true);
            transition(readback_rgba, src);
            read_src = &readback_rgba;
        }
        VkBufferImageCopy region{};
        region.bufferOffset = 0;
        region.bufferRowLength = 0;
        region.bufferImageHeight = 0;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {0, 0, 0};
        region.imageExtent = {size.width, size.height, 1};
        d.CmdCopyImageToBuffer(cmd, read_src->handle, src, readback_buf, 1, &region);

        auto mem = info<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        mem.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mem.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        d.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &mem, 0, nullptr, 0, nullptr);
        transition(game, present);

        if ((r = submit(q, idx, p, {})) != VK_SUCCESS) return r;
        if ((r = wait()) != VK_SUCCESS) return r;

        auto &sender = umeshu_display::macos_host::HostFrameSender::shared();
        sender.track_window_owner(host_tracked_window_id, window_id);
        uint64_t frame_digest = 0;
        // Never block or abort guest rendering if the host socket temporarily drops;
        // HostFrameSender reconnects on subsequent frames.
        const bool presented = sender.present_rgba(window_id, size.width, size.height,
                                                   readback_mapped, size_t(size.width) * 4,
                                                   host_swizzle_bgra, &frame_digest);
        if (presented && present_id && frame_digest) {
            host_presents[next_host_present++ % host_presents.size()] = {
                present_id, window_id, frame_digest};
        }
        return extent_status;
    }

    VkResult frame(VkQueue q, VkPresentInfoKHR &p, bool &forwarded) {
        auto idx = *p.pImageIndices;
        auto &game = slots[idx].game;
        auto r = wait();
        if (r != VK_SUCCESS) return r;
        if (!configure()) return VK_ERROR_OUT_OF_DATE_KHR;
        if (core.should_passthrough(size.width, size.height)) {
            uint32_t real = 0;
            auto acquired = d.AcquireNextImageKHR(d.handle, swap, UINT64_MAX, acquire_sem, {}, &real);
            if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) return acquired;
            if (real >= slots.size()) return VK_ERROR_OUT_OF_DATE_KHR;
            auto &slot = slots[real];
            if ((r = begin()) != VK_SUCCESS) return r;
            Rect full{0, 0, output.width, output.height};
            transition(game, src);
            copy(game, slot.real, full);
            for (auto &other : slots) other.debt = DamageRegions(full);
            slot.debt = {};
            transition(slot.real, present);
            transition(game, present);
            if ((r = submit(q, idx, p, slot.ready)) != VK_SUCCESS) return r;
            p.waitSemaphoreCount = 1;
            p.pWaitSemaphores = &slot.ready;
            p.pImageIndices = &real;
            forwarded = true;
            r = d.show(q, &p);
            return r == VK_SUCCESS ? acquired : r;
        }
        core.reset_diff_state();
        bool diff = core.can_run_diff();
        Image *current = nullptr;
        if (diff) {
            if ((r = begin()) != VK_SUCCESS) return r;
            current = &input(game);
            core.record_tile_diff(cmd, current->view);
            transition(game, present);
            if ((r = submit(q, idx, p, {})) != VK_SUCCESS || (r = wait()) != VK_SUCCESS) return r;
        }
        auto decision = core.plan_from_diff(diff);
        if (decision.action == UMESHU_DISPLAY_ACTION_SKIP) return VK_SUCCESS;
        uint32_t real = 0;
        auto acquired = d.AcquireNextImageKHR(d.handle, swap, UINT64_MAX, acquire_sem, {}, &real);
        if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) return acquired;
        if (real >= slots.size()) return VK_ERROR_OUT_OF_DATE_KHR;
        auto &slot = slots[real];
        if ((r = begin()) != VK_SUCCESS) return r;
        if (diff) transition(game, general);
        else current = &input(game);
        render(game, *current, slot, decision);
        if ((r = submit(q, idx, p, slot.ready)) != VK_SUCCESS) return r;
        p.waitSemaphoreCount = 1;
        p.pWaitSemaphores = &slot.ready;
        p.pImageIndices = &real;
        forwarded = true;
        r = d.show(q, &p);
        return r == VK_SUCCESS ? acquired : r;
    }
};

VKAPI_ATTR VkResult VKAPI_CALL layer_vkCreateSwapchainKHR(VkDevice h, const VkSwapchainCreateInfoKHR *ci,
        const VkAllocationCallbacks *alloc, VkSwapchainKHR *out) {
    auto d = device(h);
    auto old = d->find(ci->oldSwapchain);
    if (old) {
        Lock lock(old->mutex);
        old->retired = true;
        old->available.notify_all();
    }
    auto fallback = *ci;
    if (old && old->host_virtual) fallback.oldSwapchain = VK_NULL_HANDLE;

    umeshu_display::macos_host::SurfaceBinding binding{};
    const bool known_surface = find_surface_binding(ci->surface, binding);
    if (umeshu_display::macos_host::host_swapchain_enabled(known_surface ? &binding : nullptr)) {
        uint32_t client_w = 0, client_h = 0;
        if (known_surface && binding.wine_managed) {
            const int sync_rc =
                umeshu_display::macos_host::sync_surface_extent(binding, &client_w, &client_h);
            if (sync_rc == -ENOENT) return VK_ERROR_SURFACE_LOST_KHR;
        }
        std::shared_ptr<Chain> chain;
        try {
            chain = std::make_shared<Chain>(*d);
            if (chain->init_host(*ci, binding, {client_w, client_h})) {
                auto virtual_swap = make_virtual_handle<VkSwapchainKHR>(chain.get());
                chain->swap = virtual_swap;
                {
                    Lock lock(d->mutex);
                    d->chains.emplace(virtual_swap, chain);
                }
                if (old && old->host_virtual) {
                    Lock old_lock(old->mutex);
                    Lock new_lock(chain->mutex);
                    chain->host_tracked_window_id = std::exchange(old->host_tracked_window_id, 0);
                }
                *out = virtual_swap;
                return VK_SUCCESS;
            }
        } catch (...) { /* Roll back virtual host swapchain and fall back safely. */ }
        chain.reset();
        return d->CreateSwapchainKHR(h, &fallback, alloc, out);
    }

    std::shared_ptr<Chain> chain;
    VkSwapchainKHR replacement{};
    try {
        chain = std::make_shared<Chain>(*d);
        auto real = fallback;
        if (!chain->settings.current.enabled()) {
            auto r = d->CreateSwapchainKHR(h, &fallback, alloc, out);
            if (r == VK_SUCCESS && !chain->settings.file.empty()) {
                try {
                    Lock lock(d->mutex);
                    d->chains.emplace(*out, chain);
                } catch (...) { /* The swapchain remains usable without the watcher. */ }
            }
            return r;
        }
        if (chain->prepare(real)) {
            // Even an unsuccessful WSI create retires oldSwapchain.
            fallback.oldSwapchain = {};
            VkSwapchainKHR created{};
            if (d->CreateSwapchainKHR(h, &real, alloc, &created) == VK_SUCCESS) {
                replacement = chain->swap = created;
                if (chain->init(*ci)) {
                    Lock lock(d->mutex);
                    d->chains.emplace(created, chain);
                    *out = created;
                    return VK_SUCCESS;
                }
            }
        }
    } catch (...) { /* Roll back all private allocations before retrying. */ }
    chain.reset();
    if (replacement) fallback.oldSwapchain = replacement;
    auto result = d->CreateSwapchainKHR(h, &fallback, alloc, out);
    if (replacement) d->DestroySwapchainKHR(h, replacement, alloc);
    return result;
}

VKAPI_ATTR void VKAPI_CALL layer_vkDestroySwapchainKHR(VkDevice h, VkSwapchainKHR swap,
        const VkAllocationCallbacks *alloc) {
    auto d = device(h);
    std::shared_ptr<Chain> removed;
    {
        Lock lock(d->mutex);
        auto it = d->chains.find(swap);
        if (it != d->chains.end()) {
            removed = std::move(it->second);
            d->chains.erase(it);
        }
    }
    const bool is_virtual = removed && removed->host_virtual;
    removed.reset();
    if (!is_virtual) d->DestroySwapchainKHR(h, swap, alloc);
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkGetSwapchainImagesKHR(VkDevice h, VkSwapchainKHR swap,
        uint32_t *count, VkImage *images) {
    auto d = device(h);
    auto c = d->find(swap);
    if (!c || !c->swap) return d->GetSwapchainImagesKHR(h, swap, count, images);
    auto n = uint32_t(c->slots.size());
    *count = images ? std::min(*count, n) : n;
    if (images) for (uint32_t i = 0; i < *count; ++i) images[i] = c->slots[i].game.handle;
    return *count < n ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkAcquireNextImageKHR(VkDevice h, VkSwapchainKHR swap, uint64_t t,
        VkSemaphore sem, VkFence f, uint32_t *idx) {
    auto d = device(h);
    if (auto c = d->find(swap)) {
        auto r = c->acquire(t, sem, f, idx);
        if (c->swap || r != VK_NOT_READY) return r;
    }
    return d->AcquireNextImageKHR(h, swap, t, sem, f, idx);
}

VKAPI_ATTR VkResult VKAPI_CALL layer_vkAcquireNextImage2KHR(VkDevice h, const VkAcquireNextImageInfoKHR *a,
        uint32_t *idx) {
    auto d = device(h);
    if (auto c = d->find(a->swapchain)) {
        auto r = c->acquire(a->timeout, a->semaphore, a->fence, idx);
        if (c->swap || r != VK_NOT_READY) return r;
    }
    return d->AcquireNextImage2KHR(h, a, idx);
}

#ifdef VK_EXT_swapchain_maintenance1
VkResult release_images(VkDevice h, const VkReleaseSwapchainImagesInfoEXT *a, const char *entry) {
    auto d = device(h);
    auto c = d->find(a->swapchain);
    if (!c || !c->swap)
        return d->proc<PFN_vkReleaseSwapchainImagesEXT>(entry)(h, a);
    Lock lock(c->mutex);
    for (uint32_t i = 0; i < a->imageIndexCount; ++i) c->slots[a->pImageIndices[i]].acquired = false;
    c->available.notify_all();
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL layer_vkReleaseSwapchainImagesEXT(VkDevice h, const VkReleaseSwapchainImagesInfoEXT *a) {
    return release_images(h, a, "vkReleaseSwapchainImagesEXT");
}
#ifdef VK_KHR_swapchain_maintenance1
VKAPI_ATTR VkResult VKAPI_CALL layer_vkReleaseSwapchainImagesKHR(VkDevice h, const VkReleaseSwapchainImagesInfoKHR *a) {
    return release_images(h, a, "vkReleaseSwapchainImagesKHR");
}
#endif
#endif

// Split per-swapchain arrays when a batch contains virtual images. Guest
// incremental-present rectangles do not describe scaled pixels or HUD erasure.
struct PresentExtensions {
    VkFence fence{};
    uint64_t id = 0;
    VkPresentRegionsKHR regions{};
    VkPresentRegionKHR entire{};
    VkDeviceGroupPresentInfoKHR group{};
#ifdef VK_EXT_swapchain_maintenance1
    VkSwapchainPresentFenceInfoEXT fences{};
    VkSwapchainPresentModeInfoEXT modes{};
#endif
#ifdef VK_KHR_present_id
    VkPresentIdKHR ids{};
#endif
#ifdef VK_KHR_present_id2
    VkPresentId2KHR ids2{};
#endif
    template<class T> void add(T &value, const VkBaseInStructure *node, VkPresentInfoKHR &p) {
        value = *reinterpret_cast<const T *>(node);
        value.swapchainCount = 1;
        value.pNext = const_cast<void *>(p.pNext);
        p.pNext = &value;
    }
    void split(VkPresentInfoKHR &p, uint32_t i, bool intercepted) {
        auto first = static_cast<const VkBaseInStructure *>(p.pNext);
        p.pNext = nullptr;
        for (auto n = first; n; n = n->pNext) {
            switch (n->sType) {
            case VK_STRUCTURE_TYPE_PRESENT_REGIONS_KHR:
                add(regions, n, p);
                regions.pRegions = intercepted ? &entire : regions.pRegions + i;
                break;
            case VK_STRUCTURE_TYPE_DEVICE_GROUP_PRESENT_INFO_KHR:
                add(group, n, p);
                group.pDeviceMasks += i;
                break;
#ifdef VK_EXT_swapchain_maintenance1
            case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT:
                add(fences, n, p);
                fences.pFences += i;
                fence = *fences.pFences;
                break;
            case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_EXT:
                add(modes, n, p);
                modes.pPresentModes += i;
                break;
#endif
#ifdef VK_KHR_present_id
            case VK_STRUCTURE_TYPE_PRESENT_ID_KHR:
                add(ids, n, p);
                ids.pPresentIds += i;
                id = *ids.pPresentIds;
                break;
#endif
#ifdef VK_KHR_present_id2
            case VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR:
                add(ids2, n, p);
                ids2.pPresentIds += i;
                id = *ids2.pPresentIds;
                break;
#endif
            default: break;
            }
        }
        if (p.swapchainCount == 1 && !regions.swapchainCount) p.pNext = first;
    }
};

VKAPI_ATTR VkResult VKAPI_CALL layer_vkQueuePresentKHR(VkQueue q, const VkPresentInfoKHR *batch) {
    uint32_t family = VK_QUEUE_FAMILY_IGNORED;
    auto d = device(q, &family);
    bool intercepted = false;
    {
        Lock lock(d->mutex);
        for (uint32_t i = 0; i < batch->swapchainCount; ++i) {
            auto it = d->chains.find(batch->pSwapchains[i]);
            if (it != d->chains.end() && it->second->swap) intercepted = true;
        }
    }
    if (!intercepted) return d->show(q, batch);
    VkResult result = VK_SUCCESS;
    for (uint32_t i = 0; i < batch->swapchainCount; ++i) {
        auto p = *batch;
        p.pSwapchains += i;
        p.pImageIndices += i;
        if (p.pResults) p.pResults += i;
        auto c = d->find(*p.pSwapchains);
        PresentExtensions ext;
        ext.split(p, i, c && c->swap);
        p.swapchainCount = 1;
        if (i) p.waitSemaphoreCount = 0; // The batch shares a single binary semaphore wait.
        VkResult r;
        if (!c || !c->swap) r = d->show(q, &p);
        else {
            Lock lock(c->mutex);
            auto index = *p.pImageIndices;
            if (family != d->family || index >= c->slots.size() || !c->slots[index].acquired)
                r = VK_ERROR_OUT_OF_DATE_KHR;
            else {
                bool forwarded = false;
                try {
                    if (c->host_virtual) {
                        r = c->frame_host(q, p, ext.id);
                    } else {
                        r = c->frame(q, p, forwarded);
                        if (forwarded && ext.id && (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR))
                            c->real_ids[c->next_id++ % c->real_ids.size()] = ext.id;
                    }
                    if (!forwarded && (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR ||
                                       r == VK_ERROR_OUT_OF_DATE_KHR ||
                                       r == VK_ERROR_SURFACE_LOST_KHR)) {
                        // WSI normally consumes waits and signals the maintenance
                        // fence even on suboptimal or out-of-date surfaces.
                        auto completed = c->finish_local(q, p, ext.fence);
                        if (completed != VK_SUCCESS) r = completed;
                    }
                } catch (...) {
                    r = VK_ERROR_OUT_OF_HOST_MEMORY;
                }
                c->slots[index].acquired = false;
                if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
                    if (!c->host_virtual) c->core.invalidate(true);
                    c->retired = true;
                }
                c->available.notify_all();
            }
        }
        if (p.pResults) *p.pResults = r;
        if (result == VK_SUCCESS || (result == VK_SUBOPTIMAL_KHR && r < 0)) result = r;
    }
    return result;
}

#ifdef VK_KHR_shared_presentable_image
VKAPI_ATTR VkResult VKAPI_CALL layer_vkGetSwapchainStatusKHR(VkDevice h, VkSwapchainKHR swap) {
    auto d = device(h);
    if (auto c = d->find(swap); c && c->host_virtual) {
        Lock lock(c->mutex);
        return c->retired ? VK_ERROR_OUT_OF_DATE_KHR : c->check_host_extent_status();
    }
    return d->proc<PFN_vkGetSwapchainStatusKHR>("vkGetSwapchainStatusKHR")(h, swap);
}
#endif

#if defined(VK_KHR_present_wait) || defined(VK_KHR_present_wait2)
bool wait_host_present(Device &d, VkSwapchainKHR swap, uint64_t id, uint64_t timeout,
                       VkResult &out_result) {
    auto c = d.find(swap);
    if (!c || !c->host_virtual) return false;
    uint64_t matched_present_id = 0;
    uint64_t window_id = 0;
    uint64_t frame_digest = 0;
    {
        Lock lock(c->mutex);
        for (const auto &rec : c->host_presents) {
            if (rec.present_id && rec.present_id <= id && rec.present_id >= matched_present_id) {
                matched_present_id = rec.present_id;
                window_id = rec.window_id;
                frame_digest = rec.frame_digest;
            }
        }
    }
    if (!window_id || !frame_digest) {
        out_result = VK_SUCCESS;
        return true;
    }
    int32_t status = 0;
    const int rc = umeshu_display::macos_host::HostFrameSender::shared().wait_frame_ack(
        window_id, frame_digest, timeout, &status);
    // A completed wait and a successful presentation are separate outcomes.
    // Legacy v2 and deduplicated frames both report zero status.
    const int failure = rc ? rc : status;
    if (rc == -ETIMEDOUT) out_result = VK_TIMEOUT;
    else if (!failure) out_result = VK_SUCCESS;
    else if (failure == -ESTALE || failure == -ECANCELED || failure == -ENOENT)
        out_result = VK_ERROR_OUT_OF_DATE_KHR;
    else {
        out_result = failure == -ENOMEM ? VK_ERROR_OUT_OF_HOST_MEMORY :
                     failure == -ENODEV ? VK_ERROR_DEVICE_LOST : VK_ERROR_SURFACE_LOST_KHR;
        char detail[120];
        std::snprintf(detail, sizeof(detail), "host present %s status=%d frame=%llu window=%llu",
                      rc ? "transport" : "ack", failure,
                      static_cast<unsigned long long>(frame_digest), static_cast<unsigned long long>(window_id));
        umeshu_diagnostic_send(UMESHU_DIAG_PRESENT_FAILED, static_cast<uint32_t>(out_result),
                               UMESHU_DIAGNOSTIC_VK_RESULT, name, detail);
    }
    return true;
}

uint64_t real_present_id(Device &d, VkSwapchainKHR swap, uint64_t id) {
    auto c = d.find(swap);
    if (!c || !c->swap) return id;
    Lock lock(c->mutex);
    uint64_t previous = 0;
    for (auto sent : c->real_ids)
        if (sent <= id) previous = std::max(previous, sent);
    // An older wait can be satisfied by the oldest retained real submission.
    return previous ? previous : *std::min_element(c->real_ids.begin(), c->real_ids.end());
}
#endif
#ifdef VK_KHR_present_wait
VKAPI_ATTR VkResult VKAPI_CALL layer_vkWaitForPresentKHR(VkDevice h, VkSwapchainKHR swap, uint64_t id, uint64_t timeout) {
    auto d = device(h);
    VkResult host_result = VK_SUCCESS;
    if (wait_host_present(*d, swap, id, timeout, host_result)) return host_result;
    id = real_present_id(*d, swap, id);
    return id ? d->proc<PFN_vkWaitForPresentKHR>("vkWaitForPresentKHR")(h, swap, id, timeout) : VK_SUCCESS;
}
#endif
#ifdef VK_KHR_present_wait2
VKAPI_ATTR VkResult VKAPI_CALL layer_vkWaitForPresent2KHR(VkDevice h, VkSwapchainKHR swap, const VkPresentWait2InfoKHR *ci) {
    auto d = device(h);
    VkResult host_result = VK_SUCCESS;
    if (wait_host_present(*d, swap, ci->presentId, ci->timeout, host_result)) return host_result;
    auto wait = *ci;
    wait.presentId = real_present_id(*d, swap, wait.presentId);
    return wait.presentId ? d->proc<PFN_vkWaitForPresent2KHR>("vkWaitForPresent2KHR")(h, swap, &wait) : VK_SUCCESS;
}
#endif

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL physical_proc(VkInstance h, const char *entry) {
    auto i = instance(h);
    if (!i.physical) return nullptr;
    auto next = i.physical(h, entry);
    if (!next) return nullptr;
    if (equal(entry, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
#ifdef VK_KHR_get_surface_capabilities2
    if (equal(entry, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"))
        return reinterpret_cast<PFN_vkVoidFunction>(layer_vkGetPhysicalDeviceSurfaceCapabilities2KHR);
#endif
    return next;
}
} // namespace

EXPORT VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *v) {
    if (!v || !v->loaderLayerInterfaceVersion) return VK_ERROR_INITIALIZATION_FAILED;
    v->loaderLayerInterfaceVersion = std::min(2u, v->loaderLayerInterfaceVersion);
    v->pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    v->pfnGetDeviceProcAddr = vkGetDeviceProcAddr;
    v->pfnGetPhysicalDeviceProcAddr = physical_proc;
    return VK_SUCCESS;
}

EXPORT VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t *count, VkLayerProperties *props) {
    if (props && !*count) return VK_INCOMPLETE;
    *count = 1;
    if (props) *props = {"VK_LAYER_UMESHU_display", VK_API_VERSION_1_1, 1, "Umeshu incremental Vulkan display"};
    return VK_SUCCESS;
}
EXPORT VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(VkPhysicalDevice, uint32_t *count,
                                                            VkLayerProperties *props) {
    return vkEnumerateInstanceLayerProperties(count, props);
}
EXPORT VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(const char *layer, uint32_t *count,
                                                                  VkExtensionProperties *) {
    if (layer && !equal(layer, name)) return VK_ERROR_LAYER_NOT_PRESENT;
    *count = 0;
    return VK_SUCCESS;
}
EXPORT VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice gpu, const char *layer,
                                                               uint32_t *count, VkExtensionProperties *props) {
    if (equal(layer, name)) return vkEnumerateInstanceExtensionProperties(layer, count, props);
    auto i = instance(gpu);
    if (i.get) {
        auto next = i.proc<PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
        if (next) return next(gpu, layer, count, props);
    }
    return VK_ERROR_LAYER_NOT_PRESENT;
}

#define MATCH(f, impl) if (equal(entry, "vk" #f)) return reinterpret_cast<PFN_vkVoidFunction>(impl##f)
#define LAYER(f) MATCH(f, layer_vk)
#define API(f) MATCH(f, vk)
static PFN_vkVoidFunction device_proc(const char *entry) {
    LAYER(DestroyDevice);
    LAYER(GetDeviceQueue);
    LAYER(GetDeviceQueue2);
    LAYER(QueueSubmit);
    LAYER(QueueWaitIdle);
    LAYER(QueueBindSparse);
    LAYER(DeviceWaitIdle);
#ifdef VK_KHR_synchronization2
    LAYER(QueueSubmit2);
    LAYER(QueueSubmit2KHR);
#endif
#ifdef VK_EXT_swapchain_maintenance1
    LAYER(ReleaseSwapchainImagesEXT);
#ifdef VK_KHR_swapchain_maintenance1
    LAYER(ReleaseSwapchainImagesKHR);
#endif
#endif
#ifdef VK_KHR_present_wait
    LAYER(WaitForPresentKHR);
#endif
#ifdef VK_KHR_present_wait2
    LAYER(WaitForPresent2KHR);
#endif
#ifdef VK_KHR_shared_presentable_image
    LAYER(GetSwapchainStatusKHR);
#endif
    LAYER(CreateSwapchainKHR);
    LAYER(DestroySwapchainKHR);
    LAYER(GetSwapchainImagesKHR);
    LAYER(AcquireNextImageKHR);
    LAYER(AcquireNextImage2KHR);
    LAYER(QueuePresentKHR);
    return nullptr;
}

static PFN_vkVoidFunction instance_surface_proc(const char *entry) {
#ifdef VK_EXT_metal_surface
    LAYER(CreateMetalSurfaceEXT);
#endif
#ifdef VK_MVK_macos_surface
    LAYER(CreateMacOSSurfaceMVK);
#endif
    LAYER(DestroySurfaceKHR);
    LAYER(GetPhysicalDeviceSurfaceCapabilitiesKHR);
#ifdef VK_KHR_get_surface_capabilities2
    LAYER(GetPhysicalDeviceSurfaceCapabilities2KHR);
#endif
    return nullptr;
}

EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice h, const char *entry) {
    API(GetDeviceProcAddr);
    auto d = device(h);
    if (!d) return nullptr;
    auto next = d->get(h, entry);
    if (next) {
        if (auto hook = device_proc(entry)) return hook;
    }
    return next;
}

EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance h, const char *entry) {
    API(GetInstanceProcAddr);
    API(GetDeviceProcAddr);
    API(EnumerateInstanceLayerProperties);
    API(EnumerateInstanceExtensionProperties);
    API(EnumerateDeviceLayerProperties);
    API(EnumerateDeviceExtensionProperties);
    LAYER(CreateInstance);
    if (!h) return nullptr;
    LAYER(DestroyInstance);
    LAYER(CreateDevice);
    auto i = instance(h);
    if (auto hook = instance_surface_proc(entry))
        return i.get && i.get(h, entry) ? hook : nullptr;
    if (auto hook = device_proc(entry)) return hook;
    return i.get ? i.get(h, entry) : nullptr;
}
#undef API
#undef LAYER
#undef MATCH
