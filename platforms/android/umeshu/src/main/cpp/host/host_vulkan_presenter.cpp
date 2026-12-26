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
#include <utility>
#include <vector>

namespace umeshu_host {
namespace {

constexpr uint32_t kPoolSize = 4;
constexpr VkFormat kRgba = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto kSyncFd = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
constexpr auto kGeneral = VK_IMAGE_LAYOUT_GENERAL;
using Rect = umeshu_display_rect;

bool oom(VkResult result) {
    return result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

void log_error(const PresenterDiagnostic &d) {
    __android_log_print(ANDROID_LOG_WARN, "umeshu_host",
        "presenter phase=%s error_kind=%s vk_result=%d errno=%d recovered=%d message=%s",
        d.phase, d.error_kind, d.vk_result, d.sys_errno, d.recovered, d.message);
}

struct PresenterError : std::exception {
    PresenterDiagnostic diagnostic;
    explicit PresenterError(PresenterDiagnostic d) : diagnostic(d) {}
};

void require(bool ok, const char *operation) {
    if (!ok) throw PresenterError({operation, "unsupported", 0, 0, "Presenter requirement failed"});
}

void check(VkResult result, const char *operation) {
    if (result != VK_SUCCESS)
        throw PresenterError({operation, oom(result) ? "oom" : "vulkan", int(result), 0, "Vulkan call failed"});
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
    X(BindImageMemory) X(AllocateMemory) X(CmdCopyImage) X(FreeMemory) X(CreateImageView) X(DestroyImageView) \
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
    PresenterDiagnostic &diagnostic;
    explicit Impl(PresenterDiagnostic &last) : diagnostic(last) {}
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    bool ubwc_supported_ = false, dedup = true, video_hint = false, single_pass = false;
    bool staging_active = false, inputs_pinned = false;
    uint32_t gpu_slot = 0;
    static constexpr uint32_t kChangedThreshold = 8;
    static constexpr uint32_t kReprobeInterval = 30;
    uint32_t consecutive_changed_frames = 0;
    uint32_t passthrough_frames = 0;
    void reset_adaptive_dedup() {
        consecutive_changed_frames = 0;
        passthrough_frames = 0;
    }
    bool should_passthrough(uint32_t width, uint32_t height);
    void record_frame_outcome(PresentAction action);
    VkResult allocation_result = VK_SUCCESS;
    VkImage planned_dst{};
    // VkDisplayCore accepts a device dispatch resolver. Scope these two Android
    // adapters to synchronous core calls, including retained redraws on the UI thread.
    inline static thread_local Impl *active = nullptr;
    struct Scope {
        Impl *previous;
        explicit Scope(Impl *self) : previous(std::exchange(active, self)) {}
        ~Scope() { active = previous; }
    };
    static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL resolve(VkDevice, const char *);
    static VKAPI_ATTR VkResult VKAPI_CALL allocate(VkDevice, const VkMemoryAllocateInfo *,
                                                  const VkAllocationCallbacks *, VkDeviceMemory *);
    static VKAPI_ATTR void VKAPI_CALL copy(VkCommandBuffer, VkImage, VkImageLayout, VkImage,
                                            VkImageLayout, uint32_t, const VkImageCopy *);
    VkResult reclaim();
    void check_allocation(bool ok, const char *phase);
    Output &prepare_output(uint32_t, bool &);
    PresentOutcome publish(VkCommandBuffer, Output &, int);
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
    template<class F> void for_input_regions(const umeshu_display_decision &p, F apply) {
        // Split input transfers only when disjoint output damage is available.
        // Undo the configured integer scale, retaining the planner's filter halo.
        Rect rects[UMESHU_DISPLAY_MAX_DAMAGE_RECTS];
        if (p.action == UMESHU_DISPLAY_ACTION_INCREMENTAL && p.scale_factor) {
            const auto count = core.plan_output_rects(false, rects, std::size(rects));
            if (count > 1 && count <= std::size(rects)) {
                for (size_t i = 0; i < count; ++i) {
                    const auto &r = rects[i];
                    const auto k = p.scale_factor;
                    apply(Rect{r.x / k, r.y / k, r.width / k, r.height / k});
                }
                return;
            }
        }
        apply(p.input_damage);
    }
    void create_image(Image &, uint32_t, uint32_t, VkImageUsageFlags, AHardwareBuffer *);
    AHardwareBuffer *allocate_ahb(const AHardwareBuffer_Desc &);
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
    ubwc_supported_ = properties.vendorID == 0x5143 || std::strstr(properties.deviceName, "Adreno");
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
    gdpa = GetDeviceProcAddr;
    single_pass = gdpa(device, "vkCmdFillBuffer") != nullptr;
    require(core.init(device, resolve, memory_properties, properties.limits, kPoolSize),
            "initialize Vulkan display core");
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL HostVulkanPresenter::Impl::resolve(VkDevice device, const char *name) {
    if (!std::strcmp(name, "vkAllocateMemory")) return reinterpret_cast<PFN_vkVoidFunction>(allocate);
    if (!std::strcmp(name, "vkCmdCopyImage")) return reinterpret_cast<PFN_vkVoidFunction>(copy);
    return active->gdpa(device, name);
}

VkResult HostVulkanPresenter::Impl::reclaim() {
    const auto result = vk.DeviceWaitIdle(device);
    if (result != VK_SUCCESS) return result;
    in_flight = false;
    // A recorded upload still references staging. A partially allocated staging
    // buffer (size zero) belongs to the allocation currently being retried.
    if (!staging_active && rgba_staging_buf_.size) free_staging();
    if (snapshot.ahb) destroy(snapshot);
    if (!inputs_pinned) {
        // Only fully imported inputs are cache entries. Never destroy an image
        // partway through its own import or a pending compositor output slot.
        for (auto &input : inputs) if (input.ahb) destroy(input);
        reset_adaptive_dedup();
        core.invalidate();
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL HostVulkanPresenter::Impl::allocate(VkDevice device,
        const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *callbacks, VkDeviceMemory *memory) {
    auto &self = *active;
    auto result = self.vk.AllocateMemory(device, info, callbacks, memory);
    if (oom(result)) {
        PresenterDiagnostic d{"vkAllocateMemory", "oom", int(result), 0, "Retry after device idle"};
        auto idle = self.reclaim();
        result = idle == VK_SUCCESS ? self.vk.AllocateMemory(device, info, callbacks, memory) : idle;
        d.recovered = result == VK_SUCCESS;
        self.diagnostic = d;
        log_error(d);
    }
    // The portable allocator returns bool, retain the actual driver result here.
    self.allocation_result = result;
    return result;
}

void HostVulkanPresenter::Impl::check_allocation(bool ok, const char *phase) {
    if (!ok && allocation_result != VK_SUCCESS) throw PresenterError({phase, oom(allocation_result) ? "oom" : "vulkan",
        int(allocation_result), 0, "vkAllocateMemory failed"});
    require(ok, phase);
}

// The portable core emits one bounding copy from its private retained canvas.
// Substitute the planner's slot history only for this exact destination. Preserve
// full copies for replacement buffers and overlay borders outside the plan.
VKAPI_ATTR void VKAPI_CALL HostVulkanPresenter::Impl::copy(VkCommandBuffer cmd, VkImage src,
        VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t count, const VkImageCopy *regions) {
    auto &self = *active;
    Rect rects[UMESHU_DISPLAY_MAX_DAMAGE_RECTS];
    VkImageCopy copies[UMESHU_DISPLAY_MAX_DAMAGE_RECTS];
    if (dst == self.planned_dst && count == 1) {
        const auto n = self.core.plan_output_rects(true, rects, std::size(rects));
        if (n > 1 && n <= std::size(rects)) {
            for (size_t i = 0; i < n; ++i) {
                const auto &r = rects[i];
                copies[i] = regions[0];
                copies[i].srcOffset = copies[i].dstOffset = {int32_t(r.x), int32_t(r.y), 0};
                copies[i].extent = {r.width, r.height, 1};
            }
            regions = copies;
            count = uint32_t(n);
        }
    }
    self.vk.CmdCopyImage(cmd, src, sl, dst, dl, count, regions);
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
        check_allocation(core.allocate_memory(b.memory, req.size, req.memoryTypeBits, flags), "RGBA staging memory");
        check(vk.BindBufferMemory(device, b.buffer, b.memory, 0), "bind RGBA staging memory");
        check(vk.MapMemory(device, b.memory, 0, size, 0, &b.mapped), "map RGBA staging memory");
        b.size = size;
    }
    const auto row_bytes = size_t(r.width) * 4;
    for (uint32_t y = 0; y < r.height; ++y) {
        const auto *src = pixels + (size_t(r.y + y) * stride + r.x) * 4;
        std::memcpy(static_cast<uint8_t *>(b.mapped) + (size_t(r.y + y) * core.width() + r.x) * 4, src, row_bytes);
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
    VkImage handle{};
    check(vk.CreateImage(device, &ci, nullptr, &handle), "vkCreateImage");
    i.image = handle;
    auto fmt = info<VkAndroidHardwareBufferFormatPropertiesANDROID>(
        VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID);
    auto props = info<VkAndroidHardwareBufferPropertiesANDROID>(
        VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID);
    props.pNext = &fmt;
    check(vk.GetAndroidHardwareBufferPropertiesANDROID(device, ahb, &props), "vkGetAndroidHardwareBufferPropertiesANDROID");
    require(fmt.format == kRgba && props.allocationSize && props.memoryTypeBits, "unsupported AHB");
    auto dedicated = info<VkMemoryDedicatedAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO);
    dedicated.image = i.image;
    auto import = info<VkImportAndroidHardwareBufferInfoANDROID>(
        VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID);
    import.pNext = &dedicated;
    import.buffer = ahb;
    // For AHB images the allocation size and memory types come from the AHB,
    // and vkGetImageMemoryRequirements is invalid before binding.
    check_allocation(core.allocate_memory(i.memory, props.allocationSize, props.memoryTypeBits, 0, &import),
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
    VkImageView image_view{};
    check(vk.CreateImageView(device, &view, nullptr, &image_view), "vkCreateImageView");
    i.view = image_view;
}

AHardwareBuffer *HostVulkanPresenter::Impl::allocate_ahb(const AHardwareBuffer_Desc &desc) {
    AHardwareBuffer *ahb = nullptr;
    int rc = AHardwareBuffer_allocate(&desc, &ahb);
    if (rc == ENOMEM || rc == -ENOMEM) {
        PresenterDiagnostic d{"AHardwareBuffer_allocate", "oom", 0, rc, "Retry after device idle"};
        check(reclaim(), "vkDeviceWaitIdle");
        rc = AHardwareBuffer_allocate(&desc, &ahb);
        d.recovered = !rc && ahb;
        diagnostic = d;
        log_error(d);
    }
    if (rc || !ahb)
        throw PresenterError({"AHardwareBuffer_allocate", (rc == ENOMEM || rc == -ENOMEM) ? "oom" : "ahb",
                              0, rc, "Output buffer allocation failed"});
    return ahb;
}

void HostVulkanPresenter::Impl::allocate_output(Image &image) {
    AHardwareBuffer_Desc desc{};
    desc.width = core.out_width();
    desc.height = core.out_height();
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
                 AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
    const bool requested_ubwc = ubwc_supported_;
    if (ubwc_supported_) desc.usage |= AHARDWAREBUFFER_USAGE_VENDOR_0;
    for (;;) {
        try {
            auto *ahb = allocate_ahb(desc);
            std::unique_ptr<AHardwareBuffer, decltype(&AHardwareBuffer_release)> owned(ahb, AHardwareBuffer_release);
            create_image(image, desc.width, desc.height,
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT, ahb);
            if (requested_ubwc && !ubwc_supported_) diagnostic.recovered = true;
            return;
        } catch (const PresenterError &e) {
            destroy(image);
            if (!ubwc_supported_) throw;
            ubwc_supported_ = false;
            desc.usage &= ~uint64_t(AHARDWAREBUFFER_USAGE_VENDOR_0);
            diagnostic = e.diagnostic;
            diagnostic.message = "Adreno UBWC failed, retrying without VENDOR_0";
            log_error(diagnostic);
            allocation_result = VK_SUCCESS;
        }
    }
}

void HostVulkanPresenter::Impl::configure(uint32_t w, uint32_t h) {
    inputs_pinned = staging_active = false;
    allocation_result = VK_SUCCESS;
    wait(); // Protect the command buffer, descriptor sets and persistent mapped header.
    // Reset the transient pool once per frame without releasing driver-retained
    // memory, avoiding per-submit command buffer realloc churn.
    check(vk.ResetCommandPool(device, commands, 0), "reset command pool");
    if (w != core.width() || h != core.height() || core.outputs_need_recreate())
        check(vk.QueueWaitIdle(queue), "wait before reconfiguration");
    bool resized = false, rebuilt = false;
    check_allocation(core.configure(w, h, &resized, &rebuilt), "configure Vulkan display core");
    if (resized || rebuilt) reset_adaptive_dedup();
    if (rebuilt && video_hint) core.set_video_hint(true);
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

Output &HostVulkanPresenter::Impl::prepare_output(uint32_t index, bool &replaced) {
    require(index < kPoolSize, "invalid output slot");
    auto &output = output_pool_[index];
    replaced = output.release && output.release->fd.load() == OutputRelease::pending;
    if (replaced) {
        // The compositor owns a reference to the old AHB. Never overwrite it.
        destroy(output.image);
        output = {};
        allocate_output(output.image);
    }
    return output;
}

PresentOutcome HostVulkanPresenter::Impl::publish(VkCommandBuffer cmd, Output &output, int fd) {
    PresentOutcome result;
    result.release = std::make_shared<OutputRelease>();
    result.release_fence_fd = submit(cmd, fd, true, false, output.release ? output.release->fd.load() : -1);
    output.release = result.release;
    result.action = PresentAction::PresentOutputAhb;
    result.output_ahb = output.image.ahb;
    result.output_w = core.out_width();
    result.output_h = core.out_height();
    return result;
}

bool HostVulkanPresenter::Impl::should_passthrough(uint32_t width, uint32_t height) {
    if (core.upscaler_mode() != UMESHU_DISPLAY_UPSCALER_OFF || core.damage_overlay()) {
        return false;
    }
    if (!dedup || video_hint) {
        if (core.has_retained_input()) core.invalidate(true);
        return true;
    }
    if (consecutive_changed_frames < kChangedThreshold ||
        core.width() != width || core.height() != height) {
        return false;
    }
    // Discard stale retained input so mid-passthrough upscaler toggles cannot
    // reprocess an outdated frame, then periodically re-probe for static scenes.
    if (core.has_retained_input()) core.invalidate(true);
    if (++passthrough_frames >= kReprobeInterval) {
        reset_adaptive_dedup();
        core.invalidate(false);
    }
    return true;
}

void HostVulkanPresenter::Impl::record_frame_outcome(PresentAction action) {
    if (core.upscaler_mode() != UMESHU_DISPLAY_UPSCALER_OFF || core.damage_overlay()) {
        return;
    }
    if (action == PresentAction::Skip) {
        reset_adaptive_dedup();
    } else if (action == PresentAction::PresentOriginal || action == PresentAction::PresentOutputAhb) {
        ++consecutive_changed_frames;
    }
}

PresentOutcome HostVulkanPresenter::Impl::frame(Image *current, int fd) {
    inputs_pinned = true;
    if (current && single_pass && !dedup && core.upscaler_mode() && !core.damage_overlay()) {
        bool replaced;
        auto &output = prepare_output(gpu_slot, replaced);
        gpu_slot = (gpu_slot + 1) % kPoolSize;
        auto &dst = output.image;
        const auto cmd = cmds[0];
        begin(cmd);
        constexpr auto reads = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        transition(cmd, *current, kGeneral, 0, reads, VK_QUEUE_FAMILY_FOREIGN_EXT, family);
        transition(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_QUEUE_FAMILY_FOREIGN_EXT, family);
        require(core.recordDiffAndUpscaleSinglePass(cmd, current->image, current->view,
                dst.image, dst.view, dst.layout), "recordDiffAndUpscaleSinglePass");
        transition(cmd, dst, kGeneral, VK_ACCESS_TRANSFER_WRITE_BIT, 0, family, VK_QUEUE_FAMILY_FOREIGN_EXT);
        transition(cmd, *current, kGeneral, reads, 0, family, VK_QUEUE_FAMILY_FOREIGN_EXT);
        // GPU-only dispatch copies the complete retained canvas without CPU damage readback.
        return publish(cmd, output, fd);
    }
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
        for_input_regions(p, [&](const Rect &r) {
            const auto offset = (VkDeviceSize(r.y) * core.width() + r.x) * 4;
            core.record_upload_prev_input(cmd_work, rgba_staging_buf_.buffer, offset, core.width(), r);
        });
    } else if (update) {
        transition(cmd_work, *current, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_QUEUE_FAMILY_FOREIGN_EXT, family);
        for_input_regions(p, [&](const Rect &r) {
            core.record_update_prev_input(cmd_work, current->image, current->layout, r);
        });
    }

    Output *output = nullptr;
    if (core.needs_output_pool()) {
        bool replaced;
        output = &prepare_output(p.output_slot, replaced);
        if (replaced) p.output_copy_rect = {0, 0, core.out_width(), core.out_height()};
        if (!replaced && !core.damage_overlay()) planned_dst = output->image.image;
        auto &dst = output->image;
        transition(cmd_work, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_QUEUE_FAMILY_FOREIGN_EXT, family);
        core.record_render_to_output(cmd_work, current ? current->image : VK_NULL_HANDLE,
                                     current ? current->layout : VK_IMAGE_LAYOUT_UNDEFINED,
                                     dst.image, dst.view, dst.layout, p, output->overlay, !current && !upload);
        planned_dst = VK_NULL_HANDLE;
        transition(cmd_work, dst, kGeneral, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, 0,
                   family, VK_QUEUE_FAMILY_FOREIGN_EXT);
    }
    if (update)
        transition(cmd_work, *current, kGeneral, VK_ACCESS_TRANSFER_READ_BIT, 0,
                   family, VK_QUEUE_FAMILY_FOREIGN_EXT);

    if (output) {
        result = publish(cmd_work, *output, fd);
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
    } else {
        // The ownership transfer back to the compositor must also complete
        // when the first submission has consumed the producer fence.
        result.release_fence_fd = submit(cmd_work, fd, true, false);
        result.action = PresentAction::PresentOriginal;
    }
    if (core.damage_overlay()) {
        result.damage[0] = p.output_damage_rect;
        result.damage_count = 1;
    } else {
        result.damage_count = core.plan_output_rects(false, result.damage.data(), result.damage.size());
    }
    return result;
}

HostVulkanPresenter::HostVulkanPresenter() {
    try {
        impl_ = std::make_unique<Impl>(last_error_);
        Impl::Scope scope(impl_.get());
        impl_->init();
        available_ = true;
    } catch (const std::exception &error) {
        fail(error);
    }
}

HostVulkanPresenter::~HostVulkanPresenter() = default;

void HostVulkanPresenter::fail(const std::exception &error) {
    if (dynamic_cast<const std::bad_alloc *>(&error)) {
        last_error_ = {"presenter", "oom", 0, ENOMEM, "Host allocation failed"};
    } else if (const auto *failure = dynamic_cast<const PresenterError *>(&error)) {
        last_error_ = failure->diagnostic;
    } else {
        last_error_ = {"display_core", "exception", 0, 0, "Vulkan display recording failed"};
    }
    log_error(last_error_);
    reset();
}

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
    if (impl_) {
        impl_->reset_adaptive_dedup();
        impl_->core.invalidate(discard_input);
    }
}

void HostVulkanPresenter::set_upscaler_mode(uint32_t mode) {
    if (impl_) {
        const auto before = impl_->core.upscaler_mode();
        impl_->core.set_upscaler_mode(mode);
        if (impl_->core.upscaler_mode() != before) impl_->reset_adaptive_dedup();
    }
}

void HostVulkanPresenter::set_damage_overlay(bool enabled) {
    if (impl_) {
        const auto before = impl_->core.damage_overlay();
        impl_->core.set_damage_overlay(enabled);
        if (impl_->core.damage_overlay() != before) impl_->reset_adaptive_dedup();
    }
}

void HostVulkanPresenter::set_dedup_enabled(bool enabled) {
    if (impl_ && impl_->dedup != enabled) {
        impl_->dedup = enabled;
        impl_->reset_adaptive_dedup();
        impl_->core.set_dedup_enabled(enabled);
        impl_->core.invalidate();
    }
}

AHardwareBuffer *HostVulkanPresenter::allocate_popup(const AHardwareBuffer_Desc &desc) {
    if (!impl_) return nullptr;
    // A popup can arrive between submissions. Reclaim only after the previous
    // submission is idle, and leave the retained main canvas intact.
    impl_->inputs_pinned = impl_->staging_active = false;
    try {
        return impl_->allocate_ahb(desc);
    } catch (const PresenterError &error) {
        last_error_ = error.diagnostic;
        log_error(last_error_);
        return nullptr;
    }
}

void HostVulkanPresenter::set_video_hint(bool active) {
    if (impl_ && impl_->video_hint != active) {
        impl_->video_hint = active;
        impl_->reset_adaptive_dedup();
        impl_->core.set_video_hint(active);
    }
}

PresentOutcome HostVulkanPresenter::process_frame(uint32_t slot_index, uint32_t generation,
        AHardwareBuffer *ahb, uint32_t width, uint32_t height, int acquire_fence_fd) {
    if (!available_) return {};
    if (impl_->should_passthrough(width, height)) return {};
    try {
        Impl::Scope scope(impl_.get());
        impl_->configure(width, height);
        auto &input = impl_->import_input(slot_index, generation, ahb);
        auto result = impl_->frame(&input, acquire_fence_fd);
        if (acquire_fence_fd >= 0) close(acquire_fence_fd);
        impl_->record_frame_outcome(result.action);
        return result;
    } catch (const std::exception &error) {
        fail(error);
    }
    return {};
}

PresentOutcome HostVulkanPresenter::process_rgba_frame(const uint8_t *rgba_pixels, uint32_t width,
        uint32_t height, uint32_t stride_pixels, const Rect *dirty_rects, uint32_t dirty_count) {
    if (!available_ || !impl_->core.needs_output_pool()) return {};
    try {
        require(rgba_pixels && width && height && stride_pixels >= width &&
                stride_pixels <= SIZE_MAX / 4 / height, "invalid RGBA frame");
        Impl::Scope scope(impl_.get());
        impl_->configure(width, height);
        impl_->inputs_pinned = impl_->staging_active = true;
        auto p = impl_->core.plan_from_dirty_rects(dirty_rects, dirty_count);
        if (p.action == UMESHU_DISPLAY_ACTION_FULL_FRAME) p.input_damage = {0, 0, width, height};
        if (p.action != UMESHU_DISPLAY_ACTION_SKIP)
            impl_->for_input_regions(p, [&](const Rect &r) { impl_->stage_rgba(rgba_pixels, stride_pixels, r); });
        return impl_->render(p, nullptr, -1, true);
    } catch (const std::exception &error) {
        fail(error);
        return {};
    }
}

PresentOutcome HostVulkanPresenter::reprocess_retained_frame() {
    if (!has_retained_input()) return {};
    try {
        invalidate();
        Impl::Scope scope(impl_.get());
        impl_->configure(impl_->core.width(), impl_->core.height());
        return impl_->frame(nullptr, -1);
    } catch (const std::exception &error) {
        fail(error);
    }
    return {};
}

} // namespace umeshu_host
