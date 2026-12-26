#include "host_vulkan_presenter.hpp"
#include "umeshu_protocol.h"

#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR
#endif
#include "umeshu_vk_display_core.hpp"
#include <vulkan/vulkan_android.h>

#include <android/log.h>
#include <dlfcn.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <exception>
#include <vector>

namespace umeshu_host {
namespace {

constexpr uint32_t kPoolSize = 4;
constexpr VkFormat kRgba = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto kSyncFd = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
constexpr auto kGeneral = VK_IMAGE_LAYOUT_GENERAL;
using Rect = umeshu_display_rect;

struct PresenterError : std::exception {};
void require(bool ok, const char *operation) {
    if (!ok) {
        __android_log_print(ANDROID_LOG_WARN, "umeshu_host", "Vulkan presenter disabled: %s", operation);
        throw PresenterError{};
    }
}

void check(VkResult result, const char *operation) {
    if (result != VK_SUCCESS) {
        __android_log_print(ANDROID_LOG_WARN, "umeshu_host", "Vulkan presenter: %s failed (%d)",
                            operation, int(result));
        throw PresenterError{};
    }
}

template<class T>
T info(VkStructureType type) {
    T value{};
    value.sType = type;
    return value;
}

#define DEVICE_FUNCTIONS(X) \
    X(DestroyDevice) X(DeviceWaitIdle) X(GetDeviceQueue) X(QueueWaitIdle) X(QueueSubmit) \
    X(GetAndroidHardwareBufferPropertiesANDROID) X(CreateImage) X(DestroyImage) \
    X(BindImageMemory) X(FreeMemory) X(CreateImageView) X(DestroyImageView) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(MapMemory) X(UnmapMemory) \
    X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) X(AllocateCommandBuffers) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdPipelineBarrier) \
    X(CreateFence) X(DestroyFence) X(WaitForFences) \
    X(ResetFences) X(CreateSemaphore) X(DestroySemaphore)

struct DeviceFunctions {
#define DECLARE(name) PFN_vk##name name = nullptr;
    DEVICE_FUNCTIONS(DECLARE)
    DECLARE(ImportSemaphoreFdKHR)
    DECLARE(GetSemaphoreFdKHR)
#undef DECLARE
};

struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
    AHardwareBuffer *ahb = nullptr;
    uint32_t generation = 0;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};
struct Output {
    Image image;
    Rect overlay{};
    std::shared_ptr<OutputRelease> release;
};

bool wait_fd(int fd) {
    pollfd p{fd, POLLIN, 0};
    int rc;
    do { rc = poll(&p, 1, 1000); } while (rc < 0 && errno == EINTR);
    return rc > 0 && (p.revents & POLLIN);
}

} // namespace

OutputRelease::~OutputRelease() {
    const int fence = fd.load();
    if (fence >= 0) close(fence);
}

struct HostVulkanPresenter::Impl {
    umeshu_display::VkDisplayCore core;
    void *library = nullptr;
    VkInstance instance{};
    PFN_vkDestroyInstance destroy_instance = nullptr;
    VkDevice device{};
    DeviceFunctions vk;
    uint32_t input_generation = 0;
    VkQueue queue{};
    uint32_t family = 0;
    VkCommandPool commands{};
    VkCommandBuffer cmds[2]{};
    VkFence fence{};
    bool in_flight = false, sync_fd = false;
    VkSemaphore acquire[2]{}, release{};

    Image inputs[UMESHU_MAX_SWAPCHAIN_SLOTS]{};
    Output output_pool_[kPoolSize]{};
    struct {
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        VkDeviceSize size = 0;
        void *mapped = nullptr;
    } rgba_staging_buf_;
    Image snapshot; // One-shot 1x presentation when switching back to Off.

    ~Impl();
    void init();
    void destroy(Image &);
    void free_outputs();
    void free_inputs();
    void free_staging();
    void stage_rgba(const uint8_t *, uint32_t, const Rect &);
    void create_image(Image &, uint32_t, uint32_t, VkImageUsageFlags, AHardwareBuffer *);
    void allocate_output(Image &);
    void configure(uint32_t, uint32_t);
    Image &import_input(uint32_t, uint32_t, AHardwareBuffer *);

    void wait();
    void begin(VkCommandBuffer cb);
    int submit(VkCommandBuffer cb, int input_fd, bool exporting, bool blocking, int reuse_fd = -1);
    void transition(VkCommandBuffer cb, Image &, VkImageLayout, VkAccessFlags, VkAccessFlags,
                    uint32_t src, uint32_t dst);
    PresentOutcome frame(Image *, int);
    PresentOutcome render(umeshu_display_decision, Image *, int, bool upload);
};

void HostVulkanPresenter::Impl::init() {
    library = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    require(library, "libvulkan.so");
    auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
    require(proc, "vkGetInstanceProcAddr");
    auto create = reinterpret_cast<PFN_vkCreateInstance>(proc(nullptr, "vkCreateInstance"));
    require(create, "vkCreateInstance");
    auto app = info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    app.pApplicationName = "Umeshu presenter";
    app.apiVersion = VK_API_VERSION_1_1; // SPIR-V 1.3 and core external memory/semaphore APIs.
    auto ci = info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ci.pApplicationInfo = &app;
    check(create(&ci, nullptr, &instance), "vkCreateInstance");
    destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(proc(instance, "vkDestroyInstance"));
    require(destroy_instance, "vkDestroyInstance");
#define INSTANCE(name) auto name = reinterpret_cast<PFN_vk##name>(proc(instance, "vk" #name)); \
    require(name, "vk" #name)
    INSTANCE(EnumeratePhysicalDevices);
    INSTANCE(GetPhysicalDeviceProperties);
    INSTANCE(GetPhysicalDeviceQueueFamilyProperties);
    INSTANCE(GetPhysicalDeviceMemoryProperties);
    INSTANCE(EnumerateDeviceExtensionProperties);
    INSTANCE(CreateDevice);
    INSTANCE(GetDeviceProcAddr);
#undef INSTANCE
    uint32_t count = 0;
    check(EnumeratePhysicalDevices(instance, &count, nullptr), "enumerate devices");
    require(count, "no Vulkan device");
    std::vector<VkPhysicalDevice> devices(count);
    check(EnumeratePhysicalDevices(instance, &count, devices.data()), "enumerate devices");
    const auto gpu = devices.front();
    VkPhysicalDeviceProperties properties{};
    GetPhysicalDeviceProperties(gpu, &properties);
    require(properties.apiVersion >= VK_API_VERSION_1_1, "Vulkan 1.1 required");
    VkPhysicalDeviceMemoryProperties memory_properties{};
    GetPhysicalDeviceMemoryProperties(gpu, &memory_properties);
    GetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    GetPhysicalDeviceQueueFamilyProperties(gpu, &count, families.data());
    constexpr auto flags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    for (; family < count; ++family) {
        if (families[family].queueCount && (families[family].queueFlags & flags) == flags) break;
    }
    require(family < count, "no graphics and compute queue");

    check(EnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr), "enumerate extensions");
    std::vector<VkExtensionProperties> extensions(count);
    check(EnumerateDeviceExtensionProperties(gpu, nullptr, &count, extensions.data()), "enumerate extensions");
    auto supports = [&](const char *name) {
        return std::any_of(extensions.begin(), extensions.end(), [&](const auto &ext) {
            return std::strcmp(ext.extensionName, name) == 0;
        });
    };
    const char *names[] = {VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME,
                           VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
                           VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME};
    require(supports(names[0]) && supports(names[1]), "AHB import or foreign queue ownership unavailable");
    auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(
        proc(instance, "vkGetPhysicalDeviceExternalSemaphoreProperties"));
    if (supports(names[2]) && query) {
        auto request = info<VkPhysicalDeviceExternalSemaphoreInfo>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO);
        request.handleType = kSyncFd;
        auto props = info<VkExternalSemaphoreProperties>(VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES);
        query(gpu, &request, &props);
        constexpr auto both = VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT |
                              VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
        sync_fd = (props.externalSemaphoreFeatures & both) == both;
    }
    float priority = 1.f;
    auto q = info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    q.queueFamilyIndex = family;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    auto dc = info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &q;
    dc.enabledExtensionCount = sync_fd ? 3 : 2;
    dc.ppEnabledExtensionNames = names;
    check(CreateDevice(gpu, &dc, nullptr, &device), "vkCreateDevice");
#define LOAD(name) vk.name = reinterpret_cast<PFN_vk##name>(GetDeviceProcAddr(device, "vk" #name)); \
    require(vk.name, "vk" #name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
#undef DEVICE_FUNCTIONS
    vk.GetDeviceQueue(device, family, 0, &queue);
    require(queue, "vkGetDeviceQueue");
    if (sync_fd) {
        vk.ImportSemaphoreFdKHR = reinterpret_cast<PFN_vkImportSemaphoreFdKHR>(
            GetDeviceProcAddr(device, "vkImportSemaphoreFdKHR"));
        vk.GetSemaphoreFdKHR = reinterpret_cast<PFN_vkGetSemaphoreFdKHR>(
            GetDeviceProcAddr(device, "vkGetSemaphoreFdKHR"));
        auto export_info = info<VkExportSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO);
        export_info.handleTypes = kSyncFd;
        auto sem = info<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        sync_fd = vk.ImportSemaphoreFdKHR && vk.GetSemaphoreFdKHR;
        for (auto &wait_sem : acquire) {
            if (!sync_fd) break;
            VkSemaphore handle{};
            sync_fd = vk.CreateSemaphore(device, &sem, nullptr, &handle) == VK_SUCCESS;
            if (sync_fd) wait_sem = handle;
        }
        if (sync_fd) {
            sem.pNext = &export_info;
            VkSemaphore handle{};
            sync_fd = vk.CreateSemaphore(device, &sem, nullptr, &handle) == VK_SUCCESS;
            if (sync_fd) release = handle;
        }
    }
    auto pool = info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pool.queueFamilyIndex = family;
    pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    check(vk.CreateCommandPool(device, &pool, nullptr, &commands), "command pool");
    auto cb = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    cb.commandPool = commands;
    cb.commandBufferCount = 2;
    cb.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    check(vk.AllocateCommandBuffers(device, &cb, cmds), "command buffer");
    auto fc = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    check(vk.CreateFence(device, &fc, nullptr, &fence), "fence");
    require(core.init(device, GetDeviceProcAddr, memory_properties, properties.limits, kPoolSize),
            "initialize Vulkan display core");
}

void HostVulkanPresenter::Impl::destroy(Image &i) {
    if (i.view) vk.DestroyImageView(device, i.view, nullptr);
    if (i.image) vk.DestroyImage(device, i.image, nullptr);
    if (i.memory) vk.FreeMemory(device, i.memory, nullptr);
    if (i.ahb) AHardwareBuffer_release(i.ahb);
    i = {};
}

void HostVulkanPresenter::Impl::free_inputs() {
    for (auto &i : inputs) destroy(i);
    free_staging();
}

void HostVulkanPresenter::Impl::free_staging() {
    auto &b = rgba_staging_buf_;
    if (b.mapped) vk.UnmapMemory(device, b.memory);
    if (b.buffer) vk.DestroyBuffer(device, b.buffer, nullptr);
    if (b.memory) vk.FreeMemory(device, b.memory, nullptr);
    b = {};
}

void HostVulkanPresenter::Impl::stage_rgba(const uint8_t *pixels, uint32_t stride, const Rect &r) {
    if (!r.width || !r.height) return;
    auto &b = rgba_staging_buf_;
    const VkDeviceSize size = VkDeviceSize(core.width()) * core.height() * 4;
    if (b.size < size) {
        free_staging();
        auto ci = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        ci.size = size;
        ci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        check(vk.CreateBuffer(device, &ci, nullptr, &b.buffer), "create RGBA staging buffer");
        VkMemoryRequirements req{};
        vk.GetBufferMemoryRequirements(device, b.buffer, &req);
        constexpr auto flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        require(core.allocate_memory(b.memory, req.size, req.memoryTypeBits, flags), "RGBA staging memory");
        check(vk.BindBufferMemory(device, b.buffer, b.memory, 0), "bind RGBA staging memory");
        check(vk.MapMemory(device, b.memory, 0, size, 0, &b.mapped), "map RGBA staging memory");
        b.size = size;
    }
    const auto row_bytes = size_t(r.width) * 4;
    for (uint32_t y = 0; y < r.height; ++y) {
        const auto *src = pixels + (size_t(r.y + y) * stride + r.x) * 4;
        std::memcpy(static_cast<uint8_t *>(b.mapped) + y * row_bytes, src, row_bytes);
    }
}

void HostVulkanPresenter::Impl::free_outputs() {
    destroy(snapshot);
    for (auto &o : output_pool_) {
        destroy(o.image);
        o = {};
    }
}

HostVulkanPresenter::Impl::~Impl() {
    if (device && vk.DeviceWaitIdle) vk.DeviceWaitIdle(device);
    if (commands) vk.DestroyCommandPool(device, commands, nullptr);
    core.destroy();
    free_outputs();
    free_inputs();
    for (auto sem : acquire) {
        if (sem) vk.DestroySemaphore(device, sem, nullptr);
    }
    if (release) vk.DestroySemaphore(device, release, nullptr);
    if (fence) vk.DestroyFence(device, fence, nullptr);
    if (device && vk.DestroyDevice) vk.DestroyDevice(device, nullptr);
    if (instance && destroy_instance) destroy_instance(instance, nullptr);
    if (library) dlclose(library);
}

void HostVulkanPresenter::Impl::create_image(Image &i, uint32_t w, uint32_t h,
                                             VkImageUsageFlags usage, AHardwareBuffer *ahb) {
    auto external = info<VkExternalMemoryImageCreateInfo>(VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
    external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    auto ci = info<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ci.pNext = &external;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = kRgba;
    ci.extent = {w, h, 1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    check(vk.CreateImage(device, &ci, nullptr, &i.image), "vkCreateImage");
    auto fmt = info<VkAndroidHardwareBufferFormatPropertiesANDROID>(
        VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID);
    auto props = info<VkAndroidHardwareBufferPropertiesANDROID>(
        VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID);
    props.pNext = &fmt;
    check(vk.GetAndroidHardwareBufferPropertiesANDROID(device, ahb, &props), "AHB properties");
    require(fmt.format == kRgba && props.allocationSize && props.memoryTypeBits, "unsupported AHB");
    auto dedicated = info<VkMemoryDedicatedAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO);
    dedicated.image = i.image;
    auto import = info<VkImportAndroidHardwareBufferInfoANDROID>(
        VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID);
    import.pNext = &dedicated;
    import.buffer = ahb;
    // For AHB images the allocation size and memory types come from the AHB,
    // and vkGetImageMemoryRequirements is invalid before binding.
    require(core.allocate_memory(i.memory, props.allocationSize, props.memoryTypeBits, 0, &import),
            "import AHB memory");
    AHardwareBuffer_acquire(ahb);
    i.ahb = ahb;
    i.layout = kGeneral; // Preserve foreign contents on the first ownership transfer.
    check(vk.BindImageMemory(device, i.image, i.memory, 0), "vkBindImageMemory");
    auto view = info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = i.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = kRgba;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check(vk.CreateImageView(device, &view, nullptr, &i.view), "vkCreateImageView");
}

void HostVulkanPresenter::Impl::allocate_output(Image &image) {
    AHardwareBuffer_Desc desc{};
    desc.width = core.out_width();
    desc.height = core.out_height();
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
                 AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
    AHardwareBuffer *ahb = nullptr;
    require(AHardwareBuffer_allocate(&desc, &ahb) == 0 && ahb, "allocate output AHB");
    std::unique_ptr<AHardwareBuffer, decltype(&AHardwareBuffer_release)> owned(ahb, AHardwareBuffer_release);
    create_image(image, desc.width, desc.height, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT, ahb);
}

void HostVulkanPresenter::Impl::configure(uint32_t w, uint32_t h) {
    wait(); // Protect the command buffer, descriptor sets and persistent mapped header.
    // Reset the transient pool once per frame without releasing driver-retained
    // memory, avoiding per-submit command buffer realloc churn.
    check(vk.ResetCommandPool(device, commands, 0), "reset command pool");
    if (w != core.width() || h != core.height() || core.outputs_need_recreate())
        check(vk.QueueWaitIdle(queue), "wait before reconfiguration");
    bool resized = false, rebuilt = false;
    require(core.configure(w, h, &resized, &rebuilt), "configure Vulkan display core");
    if (resized) free_inputs();
    if (rebuilt) {
        free_outputs();
        if (core.needs_output_pool()) {
            for (auto &slot : output_pool_) allocate_output(slot.image);
        }
    }
}

Image &HostVulkanPresenter::Impl::import_input(uint32_t index, uint32_t generation, AHardwareBuffer *ahb) {
    require(index < UMESHU_MAX_SWAPCHAIN_SLOTS && ahb, "invalid input slot");
    if (generation != input_generation) {
        core.invalidate(true);
        input_generation = generation;
    }
    auto &i = inputs[index];
    if (i.ahb == ahb && i.generation == generation) return i;
    AHardwareBuffer_Desc desc{};
    AHardwareBuffer_describe(ahb, &desc);
    require(desc.width == core.width() && desc.height == core.height() && desc.layers == 1 &&
            desc.format == AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM &&
            (desc.usage & AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE), "incompatible input AHB");
    if (i.ahb) {
        check(vk.QueueWaitIdle(queue), "wait before replacing AHB");
        core.invalidate(false);
        destroy(i);
    }
    create_image(i, desc.width, desc.height, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, ahb);
    i.generation = generation;
    return i;
}

void HostVulkanPresenter::Impl::wait() {
    if (!in_flight) return;
    check(vk.WaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX), "wait for frame");
    in_flight = false;
}

void HostVulkanPresenter::Impl::begin(VkCommandBuffer cb) {
    auto bi = info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vk.BeginCommandBuffer(cb, &bi), "begin command buffer");
}

int HostVulkanPresenter::Impl::submit(VkCommandBuffer cb, int input_fd, bool exporting, bool blocking,
                                      int reuse_fd) {
    check(vk.EndCommandBuffer(cb), "end command buffer");
    auto submit = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cb;
    const VkPipelineStageFlags stages[] = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    submit.pWaitDstStageMask = stages;
    submit.pWaitSemaphores = acquire;
    // Normally Phase A consumes the producer fence and Phase B waits only for
    // the compositor. Both can be present on a forced full refresh.
    for (int fd : {input_fd, reuse_fd}) {
        if (fd < 0) continue;
        // Import transfers ownership on success. Preserve the original until
        // the entire operation succeeds so passthrough always has a valid fd.
        const int duplicate = sync_fd ? dup(fd) : -1;
        if (duplicate >= 0) {
            auto imp = info<VkImportSemaphoreFdInfoKHR>(VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR);
            imp.semaphore = acquire[submit.waitSemaphoreCount];
            imp.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
            imp.handleType = kSyncFd;
            imp.fd = duplicate;
            if (vk.ImportSemaphoreFdKHR(device, &imp) == VK_SUCCESS) {
                ++submit.waitSemaphoreCount;
                continue;
            }
            close(duplicate);
        }
        require(wait_fd(fd), "wait for sync fd");
    }
    if (exporting && sync_fd) {
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &release;
    } else if (exporting) {
        blocking = true; // No SYNC_FD export support; wait locally before presenting.
    }
    check(vk.ResetFences(device, 1, &fence), "reset fence");
    check(vk.QueueSubmit(queue, 1, &submit, fence), "submit compute");
    in_flight = true;
    if (submit.signalSemaphoreCount) {
        auto get = info<VkSemaphoreGetFdInfoKHR>(VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR);
        get.semaphore = release;
        get.handleType = kSyncFd;
        int result = -1;
        if (vk.GetSemaphoreFdKHR(device, &get, &result) == VK_SUCCESS) return result;
        sync_fd = false; // An unsuccessful export leaves the binary semaphore signaled.
        blocking = true; // Must wait locally if we could not export the release fence.
    }
    if (blocking) wait();
    return -1;
}

void HostVulkanPresenter::Impl::transition(VkCommandBuffer cb, Image &i, VkImageLayout layout,
                                          VkAccessFlags before, VkAccessFlags after,
                                          uint32_t src, uint32_t dst) {
    auto b = info<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    b.srcAccessMask = i.layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : before;
    b.dstAccessMask = after;
    b.oldLayout = i.layout;
    b.newLayout = layout;
    b.srcQueueFamilyIndex = src;
    b.dstQueueFamilyIndex = dst;
    b.image = i.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vk.CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          0, 0, nullptr, 0, nullptr, 1, &b);
    i.layout = layout;
}

PresentOutcome HostVulkanPresenter::Impl::frame(Image *current, int fd) {
    core.reset_diff_state();
    const bool ran_diff = current && core.can_run_diff();
    if (ran_diff) {
        VkCommandBuffer cmd_diff = cmds[0];
        begin(cmd_diff);
        transition(cmd_diff, *current, kGeneral, 0, VK_ACCESS_SHADER_READ_BIT,
                   VK_QUEUE_FAMILY_FOREIGN_EXT, family);
        core.record_tile_diff(cmd_diff, current->view);
        // A skipped frame has no second submission to release the input.
        transition(cmd_diff, *current, kGeneral, VK_ACCESS_SHADER_READ_BIT, 0,
                   family, VK_QUEUE_FAMILY_FOREIGN_EXT);
        submit(cmd_diff, fd, false, true);
        fd = -1;
    }
    return render(core.plan_from_diff(ran_diff), current, fd, false);
}

PresentOutcome HostVulkanPresenter::Impl::render(umeshu_display_decision p, Image *current, int fd,
                                                 bool upload) {
    PresentOutcome result;
    if (p.action == UMESHU_DISPLAY_ACTION_SKIP) {
        result.action = PresentAction::Skip;
        return result;
    }
    if (snapshot.ahb) destroy(snapshot);
    VkCommandBuffer cmd_work = cmds[1];
    begin(cmd_work);
    const bool update = current && p.input_damage.width && p.input_damage.height;
    if (upload) {
        core.record_upload_prev_input(cmd_work, rgba_staging_buf_.buffer, 0, p.input_damage.width, p.input_damage);
    } else if (update) {
        transition(cmd_work, *current, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_QUEUE_FAMILY_FOREIGN_EXT, family);
        core.record_update_prev_input(cmd_work, current->image, current->layout, p.input_damage);
    }

    Output *output = nullptr;
    if (core.needs_output_pool()) {
        require(p.output_slot < kPoolSize, "invalid output slot");
        output = &output_pool_[p.output_slot];
        // A late compositor callback owns the old release object. Replace
        // the slot instead of overwriting a buffer still being displayed.
        if (output->release && output->release->fd.load() == OutputRelease::pending) {
            destroy(output->image);
            *output = {};
            allocate_output(output->image);
            p.output_copy_rect = {0, 0, core.out_width(), core.out_height()};
        }
        auto &dst = output->image;
        transition(cmd_work, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_QUEUE_FAMILY_FOREIGN_EXT, family);
        core.record_render_to_output(cmd_work, current ? current->image : VK_NULL_HANDLE,
                                     current ? current->layout : VK_IMAGE_LAYOUT_UNDEFINED,
                                     dst.image, dst.view, dst.layout, p, output->overlay, !current && !upload);
        transition(cmd_work, dst, kGeneral, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0,
                   family, VK_QUEUE_FAMILY_FOREIGN_EXT);
    }
    if (update)
        transition(cmd_work, *current, kGeneral, VK_ACCESS_TRANSFER_READ_BIT, 0,
                   family, VK_QUEUE_FAMILY_FOREIGN_EXT);

    if (output) {
        result.release = std::make_shared<OutputRelease>();
        result.release_fence_fd = submit(cmd_work, fd, true, false,
                                         output->release ? output->release->fd.load() : -1);
        output->release = result.release;
        result.action = PresentAction::PresentOutputAhb;
        result.output_ahb = output->image.ahb;
        result.output_w = core.out_width();
        result.output_h = core.out_height();
        result.damage_rect = p.output_damage_rect;
    } else if (!current) {
        // The game may have recycled every input slot while paused. Publish
        // an independent 1x copy without retaining a four-buffer Off pool.
        allocate_output(snapshot);
        transition(cmd_work, snapshot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_QUEUE_FAMILY_FOREIGN_EXT, family);
        core.record_copy_retained_input(cmd_work, snapshot.image, snapshot.layout);
        transition(cmd_work, snapshot, kGeneral, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                   family, VK_QUEUE_FAMILY_FOREIGN_EXT);
        result.release_fence_fd = submit(cmd_work, -1, true, false);
        result.action = PresentAction::PresentOutputAhb;
        result.output_ahb = snapshot.ahb;
        result.output_w = core.width();
        result.output_h = core.height();
        result.damage_rect = p.input_damage;
    } else {
        // PresentOriginal only reads the input AHB to update prev_input_image_.
        // When the producer fence has already been waited on (fd < 0), skip
        // exporting a release SYNC_FD so SurfaceFlinger can composite immediately;
        // configure() still waits on the host fence before the next frame.
        const bool need_export = fd >= 0;
        result.release_fence_fd = submit(cmd_work, fd, need_export, false);
        result.action = PresentAction::PresentOriginal;
        result.damage_rect = p.input_damage;
    }
    return result;
}

HostVulkanPresenter::HostVulkanPresenter() {
    try {
        impl_ = std::make_unique<Impl>();
        impl_->init();
        available_ = true;
    } catch (const std::exception &) {
        reset();
    }
}

HostVulkanPresenter::~HostVulkanPresenter() = default;

void HostVulkanPresenter::reset() {
    available_ = false;
    if (impl_) final_stats_ = impl_->core.stats();
    impl_.reset();
}

bool HostVulkanPresenter::has_retained_input() const {
    return impl_ && impl_->core.has_retained_input();
}

umeshu_display_stats HostVulkanPresenter::stats() const {
    return impl_ ? impl_->core.stats() : final_stats_;
}

void HostVulkanPresenter::invalidate(bool discard_input) {
    if (impl_) impl_->core.invalidate(discard_input);
}

void HostVulkanPresenter::set_upscaler_mode(uint32_t mode) {
    if (impl_) impl_->core.set_upscaler_mode(mode);
}

void HostVulkanPresenter::set_damage_overlay(bool enabled) {
    if (impl_) impl_->core.set_damage_overlay(enabled);
}

void HostVulkanPresenter::set_dedup_enabled(bool enabled) {
    if (impl_) impl_->core.set_dedup_enabled(enabled);
}

PresentOutcome HostVulkanPresenter::process_frame(uint32_t slot_index, uint32_t generation,
        AHardwareBuffer *ahb, uint32_t width, uint32_t height, int acquire_fence_fd) {
    if (!available_) return {};
    try {
        impl_->configure(width, height);
        auto &input = impl_->import_input(slot_index, generation, ahb);
        auto result = impl_->frame(&input, acquire_fence_fd);
        if (acquire_fence_fd >= 0) close(acquire_fence_fd);
        return result;
    } catch (const std::exception &) {
        reset();
    }
    return {};
}

PresentOutcome HostVulkanPresenter::process_rgba_frame(const uint8_t *rgba_pixels, uint32_t width,
        uint32_t height, uint32_t stride_pixels, const Rect *dirty_rects, uint32_t dirty_count) {
    if (!available_ || !impl_->core.needs_output_pool()) return {};
    try {
        require(rgba_pixels && width && height && stride_pixels >= width &&
                stride_pixels <= SIZE_MAX / 4 / height, "invalid RGBA frame");
        impl_->configure(width, height);
        auto p = impl_->core.plan_from_dirty_rects(dirty_rects, dirty_count);
        if (p.action == UMESHU_DISPLAY_ACTION_FULL_FRAME) p.input_damage = {0, 0, width, height};
        if (p.action != UMESHU_DISPLAY_ACTION_SKIP)
            impl_->stage_rgba(rgba_pixels, stride_pixels, p.input_damage);
        return impl_->render(p, nullptr, -1, true);
    } catch (const std::exception &) {
        reset();
        return {};
    }
}

PresentOutcome HostVulkanPresenter::reprocess_retained_frame() {
    if (!has_retained_input()) return {};
    try {
        invalidate();
        impl_->configure(impl_->core.width(), impl_->core.height());
        return impl_->frame(nullptr, -1);
    } catch (const std::exception &) {
        reset();
    }
    return {};
}

} // namespace umeshu_host
