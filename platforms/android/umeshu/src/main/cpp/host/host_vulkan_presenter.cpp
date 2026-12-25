#include "host_vulkan_presenter.hpp"
#include "shaders/all_host_shaders_spv.h"

#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <android/log.h>
#include <dlfcn.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <vector>

namespace umeshu_host {
namespace {

constexpr uint32_t kPoolSize = 4;
constexpr uint32_t kTile = UMESHU_DAMAGE_TILE_SIZE;
constexpr VkFormat kRgba = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto kSyncFd = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
constexpr auto kCompute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
constexpr auto kGeneral = VK_IMAGE_LAYOUT_GENERAL;
using Rect = umeshu_pixel_rect;
using Decision = umeshu_damage_decision;

struct DiffHeader {
    uint32_t dirty_tile_count, bbox_min_tx, bbox_min_ty, bbox_max_tx, bbox_max_ty;
    uint32_t active_tile_count, reserved[2];
};
struct DiffPush { uint32_t width, height, tiles_x, tiles_y; };
struct ExpandPush { uint32_t tiles_x, tiles_y, radius_tiles, force_all; };
struct ScalePush { uint32_t src_w, src_h, dst_w, dst_h, full_frame, tiles_x; };
struct LumaPush { uint32_t src_w, src_h, full_frame, tiles_x, reserved[2]; };
struct RcasPush { uint32_t dst_w, dst_h, full_frame, tiles_x; float sharpness; uint32_t reserved; };
struct OverlayPush { uint32_t dst_w, dst_h, scale_factor, full_frame, tiles_x, color_abgr; };
static_assert(sizeof(DiffHeader) == 32 && sizeof(DiffPush) == 16 && sizeof(ExpandPush) == 16);
static_assert(sizeof(ScalePush) == 24 && sizeof(LumaPush) == 24 &&
              sizeof(RcasPush) == 24 && sizeof(OverlayPush) == 24);

uint32_t groups(uint32_t size) { return (size + kTile - 1) / kTile; }

Rect unite(Rect a, Rect b) {
    if (!a.width || !a.height) return b;
    if (!b.width || !b.height) return a;
    const auto x = std::min(a.x, b.x), y = std::min(a.y, b.y);
    return {x, y, std::max(a.x + a.width, b.x + b.width) - x,
            std::max(a.y + a.height, b.y + b.height) - y};
}

Rect expand(Rect r, uint32_t px, uint32_t w, uint32_t h) {
    if (!r.width || !r.height) return {};
    const auto x = r.x - std::min(px, r.x), y = r.y - std::min(px, r.y);
    return {x, y, std::min(w, r.x + r.width + px) - x, std::min(h, r.y + r.height + px) - y};
}

struct PresenterError {};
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

#ifdef UMESHU_HAS_RUST_HOST
struct Tracker {
    UmeshuDamageTracker *handle = umeshu_host_damage_tracker_new(kPoolSize);
    ~Tracker() { umeshu_host_damage_tracker_free(handle); }
    void invalidate() { umeshu_host_damage_tracker_invalidate(handle); }
    void configure(uint32_t w, uint32_t h, uint32_t mode, bool dedup, uint32_t &ow, uint32_t &oh) {
        require(umeshu_host_damage_tracker_reconfigure(handle, w, h, mode, dedup) &&
                umeshu_host_damage_tracker_output_size(handle, &ow, &oh), "configure damage tracker");
    }
    Decision plan(const DiffHeader &d) {
        Decision result{};
        require(umeshu_host_damage_tracker_plan_frame(handle, d.dirty_tile_count, d.bbox_min_tx,
                d.bbox_min_ty, d.bbox_max_tx, d.bbox_max_ty, &result), "plan frame");
        return result;
    }
    umeshu_damage_stats stats() const {
        umeshu_damage_stats result{};
        umeshu_host_damage_tracker_get_stats(handle, &result);
        return result;
    }
};
#else
// Mirrors OutputPoolDamageTracker in crates/umeshu-host/src/damage.rs.
struct Tracker {
    uint32_t w = 0, h = 0, mode = 0, next = 0;
    bool valid = false, dedup = true;
    struct Slot { Rect debt{}; bool fresh = true; };
    std::array<Slot, kPoolSize> slots{};
    umeshu_damage_stats counters{};

    void invalidate() { valid = false; slots.fill({}); }
    umeshu_damage_stats stats() const { return counters; }
    void configure(uint32_t width, uint32_t height, uint32_t filter, bool enabled,
                   uint32_t &ow, uint32_t &oh) {
        if (w != width || h != height || mode != filter) invalidate();
        w = width;
        h = height;
        mode = filter;
        dedup = enabled;
        ow = mode ? 2 * w : w;
        oh = mode ? 2 * h : h;
    }
    Decision plan(const DiffHeader &d) {
        Decision p{};
        p.output_slot = next;
        const uint32_t scale = p.scale_factor = mode ? 2 : 1;
        const uint32_t radius = mode == UMESHU_UPSCALER_FSR1 ? 2 : mode ? 6 : 0;
        p.expand_radius_tiles = groups(radius);
        p.dirty_tiles = counters.last_dirty_tiles = d.dirty_tile_count;
        p.total_tiles = counters.last_total_tiles = groups(w) * groups(h);
        if (valid && !p.dirty_tiles && dedup) {
            ++counters.deduplicated_frames;
            p.action = UMESHU_DAMAGE_ACTION_SKIP;
            return p;
        }
        auto &slot = slots[next];
        next = (next + 1) % kPoolSize;
        const Rect input{0, 0, w, h}, output{0, 0, w * scale, h * scale};
        if (!valid || (!p.dirty_tiles && !mode)) {
            valid = true;
            p.input_damage = p.expanded_input_damage = input;
            p.output_copy_rect = p.output_damage_rect = output;
            p.action = UMESHU_DAMAGE_ACTION_FULL_FRAME;
        } else {
            if (p.dirty_tiles) {
                const uint32_t x = d.bbox_min_tx * kTile, y = d.bbox_min_ty * kTile;
                const uint32_t right = std::min(w, (d.bbox_max_tx + 1) * kTile);
                const uint32_t bottom = std::min(h, (d.bbox_max_ty + 1) * kTile);
                p.input_damage = p.dirty_tiles >= p.total_tiles || right <= x || bottom <= y
                    ? input : Rect{x, y, right - x, bottom - y};
            }
            const Rect r = p.expanded_input_damage = expand(p.input_damage, radius, w, h);
            const bool full = (r.width == w && r.height == h) ||
                              uint64_t(p.dirty_tiles) * 1000 > uint64_t(p.total_tiles) * 650;
            p.action = full ? UMESHU_DAMAGE_ACTION_FULL_FRAME : UMESHU_DAMAGE_ACTION_INCREMENTAL;
            Rect damage{r.x * scale, r.y * scale, r.width * scale, r.height * scale};
            for (auto &s : slots) s.debt = unite(s.debt, damage);
            p.output_copy_rect = slot.fresh ? output : slot.debt;
            p.output_damage_rect = slot.fresh ? output : damage;
        }
        slot = {{}, false};
        if (p.action == UMESHU_DAMAGE_ACTION_FULL_FRAME) ++counters.full_frames;
        else ++counters.incremental_frames;
        return p;
    }
};
#endif

template<class T>
T info(VkStructureType type) {
    T value{};
    value.sType = type;
    return value;
}

#define DEVICE_FUNCTIONS(X) \
    X(DestroyDevice) X(DeviceWaitIdle) X(GetDeviceQueue) X(QueueWaitIdle) X(QueueSubmit) \
    X(GetAndroidHardwareBufferPropertiesANDROID) X(CreateImage) X(DestroyImage) \
    X(GetImageMemoryRequirements) X(BindImageMemory) X(CreateImageView) X(DestroyImageView) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(AllocateMemory) X(FreeMemory) X(MapMemory) X(UnmapMemory) X(CreateSampler) X(DestroySampler) \
    X(CreateDescriptorPool) X(DestroyDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) \
    X(DestroyPipelineLayout) X(CreateShaderModule) X(DestroyShaderModule) X(CreateComputePipelines) \
    X(DestroyPipeline) X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) \
    X(ResetCommandBuffer) X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdPipelineBarrier) \
    X(CmdCopyImage) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) \
    X(CmdDispatch) X(CmdDispatchIndirect) X(CreateFence) X(DestroyFence) X(WaitForFences) \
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
struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    VkDeviceSize size = 0;
    void *mapped = nullptr;
};
struct Output {
    Image image;
    Rect overlay{};
    std::shared_ptr<OutputRelease> release;
};
struct Pipeline {
    VkDescriptorSetLayout set_layout{};
    VkDescriptorSet set{};
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    std::array<VkDescriptorType, 5> types{};
    uint32_t count = 0, push_size = 0;
};
struct Binding {
    VkImageView view{};
    VkBuffer buffer{};
    Binding(const Image &i) : view(i.view) {}
    Binding(const Buffer &b) : buffer(b.buffer) {}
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
    Tracker tracker;
    uint32_t upscaler_mode_ = UMESHU_UPSCALER_OFF;
    bool damage_overlay_ = false, dedup_enabled_ = true;
    bool prev_input_valid_ = false, force_full = true, outputs_dirty = true;
    uint32_t width = 0, height = 0, out_w = 0, out_h = 0, tiles_x = 0, tiles_y = 0;

    void *library = nullptr;
    VkInstance instance{};
    PFN_vkDestroyInstance destroy_instance = nullptr;
    VkDevice device{};
    DeviceFunctions vk;
    VkPhysicalDeviceMemoryProperties memory_properties{};
    VkPhysicalDeviceLimits limits{};
    uint32_t input_generation = 0;
    VkQueue queue{};
    uint32_t family = 0;
    VkCommandPool commands{};
    VkCommandBuffer cmd{};
    VkFence fence{};
    bool in_flight = false, sync_fd = false;
    VkSemaphore acquire[2]{}, release{};
    VkSampler sampler{};
    VkDescriptorPool descriptors{};
    Pipeline diff, expand_tiles, finalize, easu, rcas, luma, anime, overlay;

    Image inputs[UMESHU_MAX_SWAPCHAIN_SLOTS]{};
    Image prev_input_image_, intermediate_image_, retained_upscaled_image_;
    Buffer diff_state_buf_, active_tiles_buf_, indirect_cmd_buf_;
    Output output_pool_[kPoolSize]{};
    Image snapshot; // One-shot 1x presentation when switching back to Off.
    Rect last_overlay{};

    ~Impl();
    void init();
    void create_pipelines();
    void create_pipeline(Pipeline &, const uint32_t *, size_t, std::initializer_list<VkDescriptorType>, uint32_t);
    void destroy(Image &);
    void destroy(Buffer &);
    void free_outputs();
    void free_inputs();
    void allocate(VkDeviceMemory &, VkDeviceSize, uint32_t, VkMemoryPropertyFlags, const void * = nullptr);
    void create_image(Image &, uint32_t, uint32_t, VkFormat, VkImageUsageFlags, AHardwareBuffer * = nullptr);
    void allocate_output(Image &);
    void create_buffer(Buffer &, VkDeviceSize, bool host = false, VkBufferUsageFlags extra = 0);
    void configure(uint32_t, uint32_t);
    Image &import_input(uint32_t, uint32_t, AHardwareBuffer *);

    void wait();
    void begin();
    int submit(int input_fd, bool exporting, int reuse_fd = -1);
    void barrier(VkPipelineStageFlags, VkAccessFlags, VkPipelineStageFlags, VkAccessFlags);
    void transition(Image &, VkImageLayout, VkAccessFlags, VkAccessFlags,
                    uint32_t src = VK_QUEUE_FAMILY_IGNORED, uint32_t dst = VK_QUEUE_FAMILY_IGNORED);
    void copy(Image &, Image &, Rect);
    void dispatch(const Pipeline &, std::initializer_list<Binding>, const void *, uint32_t, uint32_t);
    DiffHeader compare(Image &, int);
    void upscale(const Decision &);
    Output &render_output(Decision &);
    PresentOutcome frame(Image *, int);
    void invalidate(bool discard) {
        tracker.invalidate();
        force_full = true;
        if (discard) prev_input_valid_ = false;
    }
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
    limits = properties.limits;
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
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    check(vk.CreateCommandPool(device, &pool, nullptr, &commands), "command pool");
    auto cb = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    cb.commandPool = commands;
    cb.commandBufferCount = 1;
    cb.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    check(vk.AllocateCommandBuffers(device, &cb, &cmd), "command buffer");
    auto fc = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    check(vk.CreateFence(device, &fc, nullptr, &fence), "fence");
    auto sc = info<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sc.magFilter = sc.minFilter = VK_FILTER_NEAREST;
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check(vk.CreateSampler(device, &sc, nullptr, &sampler), "sampler");
    create_pipelines();
}

void HostVulkanPresenter::Impl::create_pipelines() {
    constexpr auto sample = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    constexpr auto store = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    constexpr auto ssbo = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    VkDescriptorPoolSize sizes[] = {{sample, 7}, {store, 5}, {ssbo, 15}};
    auto pool = info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool.poolSizeCount = 3;
    pool.pPoolSizes = sizes;
    pool.maxSets = 8;
    check(vk.CreateDescriptorPool(device, &pool, nullptr, &descriptors), "descriptor pool");
#define SHADER(name) umeshu_shaders::kShader_##name##_spv, umeshu_shaders::kShader_##name##_spv_bytes
    create_pipeline(diff, SHADER(tile_diff), {sample, sample, ssbo}, sizeof(DiffPush));
    create_pipeline(expand_tiles, SHADER(tile_expand), {ssbo, ssbo}, sizeof(ExpandPush));
    create_pipeline(finalize, SHADER(tile_finalize_indirect), {ssbo, ssbo}, 0);
    create_pipeline(easu, SHADER(fsr1_easu), {sample, store, ssbo, ssbo}, sizeof(ScalePush));
    create_pipeline(rcas, SHADER(fsr1_rcas), {sample, store, ssbo, ssbo}, sizeof(RcasPush));
    create_pipeline(luma, SHADER(anime4k_fast_luma), {sample, store, ssbo, ssbo}, sizeof(LumaPush));
    create_pipeline(anime, SHADER(anime4k_fast_upscale), {sample, sample, store, ssbo, ssbo}, sizeof(ScalePush));
    create_pipeline(overlay, SHADER(damage_overlay), {store, ssbo, ssbo}, sizeof(OverlayPush));
#undef SHADER
}

void HostVulkanPresenter::Impl::create_pipeline(Pipeline &p, const uint32_t *code, size_t bytes,
        std::initializer_list<VkDescriptorType> types, uint32_t push_size) {
    VkDescriptorSetLayoutBinding bindings[5]{};
    for (auto type : types) {
        p.types[p.count] = type;
        bindings[p.count] = {p.count, type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        ++p.count;
    }
    auto set = info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    set.bindingCount = p.count;
    set.pBindings = bindings;
    check(vk.CreateDescriptorSetLayout(device, &set, nullptr, &p.set_layout), "descriptor layout");
    auto alloc = info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    alloc.descriptorPool = descriptors;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &p.set_layout;
    check(vk.AllocateDescriptorSets(device, &alloc, &p.set), "descriptor allocation");
    p.push_size = push_size;
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size};
    auto layout = info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &p.set_layout;
    layout.pushConstantRangeCount = push_size ? 1 : 0;
    layout.pPushConstantRanges = push_size ? &range : nullptr;
    check(vk.CreatePipelineLayout(device, &layout, nullptr, &p.layout), "pipeline layout");
    auto shader = info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    shader.codeSize = bytes;
    shader.pCode = code;
    auto pipeline = info<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    pipeline.layout = p.layout;
    pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.pName = "main";
    check(vk.CreateShaderModule(device, &shader, nullptr, &pipeline.stage.module), "shader module");
    VkResult rc = vk.CreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &p.pipeline);
    vk.DestroyShaderModule(device, pipeline.stage.module, nullptr);
    check(rc, "compute pipeline");
}

void HostVulkanPresenter::Impl::destroy(Image &i) {
    if (i.view) vk.DestroyImageView(device, i.view, nullptr);
    if (i.image) vk.DestroyImage(device, i.image, nullptr);
    if (i.memory) vk.FreeMemory(device, i.memory, nullptr);
    if (i.ahb) AHardwareBuffer_release(i.ahb);
    i = {};
}

void HostVulkanPresenter::Impl::destroy(Buffer &b) {
    if (b.mapped) vk.UnmapMemory(device, b.memory);
    if (b.buffer) vk.DestroyBuffer(device, b.buffer, nullptr);
    if (b.memory) vk.FreeMemory(device, b.memory, nullptr);
    b = {};
}

void HostVulkanPresenter::Impl::free_inputs() {
    for (auto &i : inputs) destroy(i);
    destroy(prev_input_image_);
    destroy(diff_state_buf_);
    destroy(active_tiles_buf_);
    destroy(indirect_cmd_buf_);
    prev_input_valid_ = false;
}

void HostVulkanPresenter::Impl::free_outputs() {
    destroy(snapshot);
    destroy(intermediate_image_);
    destroy(retained_upscaled_image_);
    for (auto &o : output_pool_) {
        destroy(o.image);
        o = {};
    }
    last_overlay = {};
}

HostVulkanPresenter::Impl::~Impl() {
    if (device && vk.DeviceWaitIdle) vk.DeviceWaitIdle(device);
    if (commands) vk.DestroyCommandPool(device, commands, nullptr);
    if (descriptors) vk.DestroyDescriptorPool(device, descriptors, nullptr);
    for (auto *p : {&diff, &expand_tiles, &finalize, &easu, &rcas, &luma, &anime, &overlay}) {
        if (p->pipeline) vk.DestroyPipeline(device, p->pipeline, nullptr);
        if (p->layout) vk.DestroyPipelineLayout(device, p->layout, nullptr);
        if (p->set_layout) vk.DestroyDescriptorSetLayout(device, p->set_layout, nullptr);
    }
    free_outputs();
    free_inputs();
    if (sampler) vk.DestroySampler(device, sampler, nullptr);
    for (auto sem : acquire) {
        if (sem) vk.DestroySemaphore(device, sem, nullptr);
    }
    if (release) vk.DestroySemaphore(device, release, nullptr);
    if (fence) vk.DestroyFence(device, fence, nullptr);
    if (device && vk.DestroyDevice) vk.DestroyDevice(device, nullptr);
    if (instance && destroy_instance) destroy_instance(instance, nullptr);
    if (library) dlclose(library);
}

void HostVulkanPresenter::Impl::allocate(VkDeviceMemory &memory, VkDeviceSize size, uint32_t bits,
                                        VkMemoryPropertyFlags flags, const void *chain) {
    auto alloc = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    alloc.pNext = chain;
    alloc.allocationSize = size;
    for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (memory_properties.memoryTypes[i].propertyFlags & flags) == flags) {
            alloc.memoryTypeIndex = i;
            check(vk.AllocateMemory(device, &alloc, nullptr, &memory), "vkAllocateMemory");
            return;
        }
    }
    require(false, "no compatible memory type");
}

void HostVulkanPresenter::Impl::create_image(Image &i, uint32_t w, uint32_t h, VkFormat format,
                                            VkImageUsageFlags usage, AHardwareBuffer *ahb) {
    auto external = info<VkExternalMemoryImageCreateInfo>(VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
    external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    auto ci = info<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ci.pNext = ahb ? &external : nullptr;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {w, h, 1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    check(vk.CreateImage(device, &ci, nullptr, &i.image), "vkCreateImage");
    if (ahb) {
        auto fmt = info<VkAndroidHardwareBufferFormatPropertiesANDROID>(
            VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID);
        auto props = info<VkAndroidHardwareBufferPropertiesANDROID>(
            VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID);
        props.pNext = &fmt;
        check(vk.GetAndroidHardwareBufferPropertiesANDROID(device, ahb, &props), "AHB properties");
        require(fmt.format == format && props.allocationSize && props.memoryTypeBits, "unsupported AHB");
        auto dedicated = info<VkMemoryDedicatedAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO);
        dedicated.image = i.image;
        auto import = info<VkImportAndroidHardwareBufferInfoANDROID>(
            VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID);
        import.pNext = &dedicated;
        import.buffer = ahb;
        // For AHB images the allocation size and memory types come from the AHB,
        // and vkGetImageMemoryRequirements is invalid before binding.
        allocate(i.memory, props.allocationSize, props.memoryTypeBits, 0, &import);
        AHardwareBuffer_acquire(ahb);
        i.ahb = ahb;
        i.layout = kGeneral; // Preserve foreign contents on the first ownership transfer.
    } else {
        VkMemoryRequirements req{};
        vk.GetImageMemoryRequirements(device, i.image, &req);
        allocate(i.memory, req.size, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }
    check(vk.BindImageMemory(device, i.image, i.memory, 0), "vkBindImageMemory");
    auto view = info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = i.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check(vk.CreateImageView(device, &view, nullptr, &i.view), "vkCreateImageView");
}

void HostVulkanPresenter::Impl::allocate_output(Image &image) {
    AHardwareBuffer_Desc desc{};
    desc.width = out_w;
    desc.height = out_h;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
                 AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
    AHardwareBuffer *ahb = nullptr;
    require(AHardwareBuffer_allocate(&desc, &ahb) == 0 && ahb, "allocate output AHB");
    std::unique_ptr<AHardwareBuffer, decltype(&AHardwareBuffer_release)> owned(ahb, AHardwareBuffer_release);
    create_image(image, out_w, out_h, kRgba, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT, ahb);
}

void HostVulkanPresenter::Impl::create_buffer(Buffer &b, VkDeviceSize size, bool host, VkBufferUsageFlags extra) {
    require(size <= limits.maxStorageBufferRange, "storage buffer too large");
    auto ci = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    ci.size = b.size = size;
    ci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | extra;
    check(vk.CreateBuffer(device, &ci, nullptr, &b.buffer), "vkCreateBuffer");
    VkMemoryRequirements req{};
    vk.GetBufferMemoryRequirements(device, b.buffer, &req);
    const VkMemoryPropertyFlags flags = host
        ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
        : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    allocate(b.memory, req.size, req.memoryTypeBits, flags);
    check(vk.BindBufferMemory(device, b.buffer, b.memory, 0), "vkBindBufferMemory");
    if (host) check(vk.MapMemory(device, b.memory, 0, size, 0, &b.mapped), "vkMapMemory");
}

void HostVulkanPresenter::Impl::configure(uint32_t w, uint32_t h) {
    wait(); // Protect the command buffer, descriptor sets and persistent mapped header.
    require(w && h && w <= limits.maxImageDimension2D && h <= limits.maxImageDimension2D &&
            groups(w) <= 65535 && groups(h) <= 65535, "invalid input dimensions");
    tracker.configure(w, h, upscaler_mode_, dedup_enabled_, out_w, out_h);
    require(out_w <= limits.maxImageDimension2D && out_h <= limits.maxImageDimension2D, "output too large");
    const bool resize = w != width || h != height;
    if (resize || outputs_dirty) {
        check(vk.QueueWaitIdle(queue), "wait before reconfiguration");
        free_outputs();
        invalidate(resize);
    }
    if (resize) {
        free_inputs();
        width = w;
        height = h;
        tiles_x = groups(width);
        tiles_y = groups(height);
        const uint64_t total = uint64_t(tiles_x) * tiles_y;
        create_image(prev_input_image_, w, h, kRgba, VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        create_buffer(diff_state_buf_, sizeof(DiffHeader) + ((total + 31) / 32) * 4, true);
        create_buffer(active_tiles_buf_, total * 4);
        create_buffer(indirect_cmd_buf_, sizeof(VkDispatchIndirectCommand), false, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    }
    if ((resize || outputs_dirty) && (upscaler_mode_ || damage_overlay_)) {
        constexpr auto intermediate = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (upscaler_mode_ == UMESHU_UPSCALER_FSR1)
            create_image(intermediate_image_, out_w, out_h, kRgba, intermediate);
        else if (upscaler_mode_ == UMESHU_UPSCALER_ANIME4K_FAST)
            create_image(intermediate_image_, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, intermediate);
        create_image(retained_upscaled_image_, out_w, out_h, kRgba, VK_IMAGE_USAGE_STORAGE_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        for (auto &o : output_pool_) allocate_output(o.image);
    }
    outputs_dirty = false;
}

Image &HostVulkanPresenter::Impl::import_input(uint32_t index, uint32_t generation, AHardwareBuffer *ahb) {
    require(index < UMESHU_MAX_SWAPCHAIN_SLOTS && ahb, "invalid input slot");
    if (generation != input_generation) {
        invalidate(true);
        input_generation = generation;
    }
    auto &i = inputs[index];
    if (i.ahb == ahb && i.generation == generation) return i;
    AHardwareBuffer_Desc desc{};
    AHardwareBuffer_describe(ahb, &desc);
    require(desc.width == width && desc.height == height && desc.layers == 1 &&
            desc.format == AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM &&
            (desc.usage & AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE), "incompatible input AHB");
    if (i.ahb) {
        check(vk.QueueWaitIdle(queue), "wait before replacing AHB");
        destroy(i);
    }
    create_image(i, width, height, kRgba, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, ahb);
    i.generation = generation;
    return i;
}

void HostVulkanPresenter::Impl::wait() {
    if (!in_flight) return;
    check(vk.WaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX), "wait for frame");
    in_flight = false;
}

void HostVulkanPresenter::Impl::begin() {
    check(vk.ResetCommandBuffer(cmd, 0), "reset command buffer");
    auto bi = info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vk.BeginCommandBuffer(cmd, &bi), "begin command buffer");
}

int HostVulkanPresenter::Impl::submit(int input_fd, bool exporting, int reuse_fd) {
    check(vk.EndCommandBuffer(cmd), "end command buffer");
    auto submit = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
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
    }
    wait();
    return -1;
}

void HostVulkanPresenter::Impl::barrier(VkPipelineStageFlags src, VkAccessFlags before,
                                        VkPipelineStageFlags dst, VkAccessFlags after) {
    auto b = info<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    b.srcAccessMask = before;
    b.dstAccessMask = after;
    vk.CmdPipelineBarrier(cmd, src, dst, 0, 1, &b, 0, nullptr, 0, nullptr);
}

void HostVulkanPresenter::Impl::transition(Image &i, VkImageLayout layout, VkAccessFlags before,
                                          VkAccessFlags after, uint32_t src, uint32_t dst) {
    auto b = info<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    b.srcAccessMask = i.layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : before;
    b.dstAccessMask = after;
    b.oldLayout = i.layout;
    b.newLayout = layout;
    b.srcQueueFamilyIndex = src;
    b.dstQueueFamilyIndex = dst;
    b.image = i.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vk.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          0, 0, nullptr, 0, nullptr, 1, &b);
    i.layout = layout;
}

void HostVulkanPresenter::Impl::copy(Image &src, Image &dst, Rect r) {
    if (!r.width || !r.height) return;
    VkImageCopy region{};
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.srcOffset = region.dstOffset = {int32_t(r.x), int32_t(r.y), 0};
    region.extent = {r.width, r.height, 1};
    vk.CmdCopyImage(cmd, src.image, src.layout, dst.image, dst.layout, 1, &region);
}

void HostVulkanPresenter::Impl::dispatch(const Pipeline &p, std::initializer_list<Binding> resources,
                                        const void *push, uint32_t x, uint32_t y) {
    require(resources.size() == p.count, "descriptor count");
    VkWriteDescriptorSet writes[5]{};
    VkDescriptorImageInfo images[5]{};
    VkDescriptorBufferInfo buffers[5]{};
    uint32_t n = 0;
    for (const auto &r : resources) {
        auto &write = writes[n];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = p.set;
        write.dstBinding = n;
        write.descriptorType = p.types[n];
        write.descriptorCount = 1;
        if (r.buffer) {
            buffers[n] = {r.buffer, 0, VK_WHOLE_SIZE};
            write.pBufferInfo = &buffers[n];
        } else {
            images[n].imageView = r.view;
            images[n].imageLayout = kGeneral;
            if (p.types[n] == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) images[n].sampler = sampler;
            write.pImageInfo = &images[n];
        }
        ++n;
    }
    vk.UpdateDescriptorSets(device, n, writes, 0, nullptr);
    vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    vk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &p.set, 0, nullptr);
    if (p.push_size) vk.CmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, p.push_size, push);
    if (x) vk.CmdDispatch(cmd, x, y, 1);
    else vk.CmdDispatchIndirect(cmd, indirect_cmd_buf_.buffer, 0);
}

DiffHeader HostVulkanPresenter::Impl::compare(Image &current, int fd) {
    begin();
    transition(current, kGeneral, 0, VK_ACCESS_SHADER_READ_BIT, VK_QUEUE_FAMILY_FOREIGN_EXT, family);
    const DiffPush pc{width, height, tiles_x, tiles_y};
    dispatch(diff, {current, prev_input_image_, diff_state_buf_}, &pc, tiles_x, tiles_y);
    // Release here too: a skipped frame has no second submission.
    transition(current, kGeneral, VK_ACCESS_SHADER_READ_BIT, 0, family, VK_QUEUE_FAMILY_FOREIGN_EXT);
    barrier(kCompute, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT | kCompute,
            VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    submit(fd, false);
    DiffHeader result{};
    std::memcpy(&result, diff_state_buf_.mapped, sizeof(result));
    return result;
}

void HostVulkanPresenter::Impl::upscale(const Decision &p) {
    const uint32_t full = p.action == UMESHU_DAMAGE_ACTION_FULL_FRAME;
    if (!full || damage_overlay_) {
        const ExpandPush pc{tiles_x, tiles_y, p.expand_radius_tiles, full};
        dispatch(expand_tiles, {diff_state_buf_, active_tiles_buf_}, &pc, groups(tiles_x), groups(tiles_y));
        barrier(kCompute, VK_ACCESS_SHADER_WRITE_BIT, kCompute, VK_ACCESS_SHADER_READ_BIT);
        dispatch(finalize, {diff_state_buf_, indirect_cmd_buf_}, nullptr, 1, 1);
        barrier(kCompute, VK_ACCESS_SHADER_WRITE_BIT, kCompute | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
    }

    auto &canvas = retained_upscaled_image_;
    if (!upscaler_mode_) return;

    auto &mid = intermediate_image_;
    transition(mid, kGeneral, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    transition(canvas, kGeneral, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    const uint32_t x = full ? tiles_x : 0;
    const ScalePush scale{width, height, out_w, out_h, full, tiles_x};
    const auto first = {Binding(prev_input_image_), Binding(mid), Binding(active_tiles_buf_), Binding(diff_state_buf_)};
    if (upscaler_mode_ == UMESHU_UPSCALER_FSR1) {
        dispatch(easu, first, &scale, x, tiles_y);
        barrier(kCompute, VK_ACCESS_SHADER_WRITE_BIT, kCompute, VK_ACCESS_SHADER_READ_BIT);
        const RcasPush sharpen{out_w, out_h, full, tiles_x, 0.2f, 0};
        dispatch(rcas, {mid, canvas, active_tiles_buf_, diff_state_buf_}, &sharpen, x, tiles_y);
    } else {
        const LumaPush gradient{width, height, full, tiles_x, {}};
        dispatch(luma, first, &gradient, x, tiles_y);
        barrier(kCompute, VK_ACCESS_SHADER_WRITE_BIT, kCompute, VK_ACCESS_SHADER_READ_BIT);
        dispatch(anime, {prev_input_image_, mid, canvas, active_tiles_buf_, diff_state_buf_}, &scale, x, tiles_y);
    }
    transition(canvas, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
               VK_ACCESS_TRANSFER_READ_BIT);
}

Output &HostVulkanPresenter::Impl::render_output(Decision &p) {
    auto &o = output_pool_[p.output_slot];
    // The previous presentation may still be queued in SurfaceFlinger. Never
    // overwrite a slot before its replacement transaction has completed.
    if (o.release && o.release->fd.load() == OutputRelease::pending) {
        destroy(o.image);
        o = {};
        allocate_output(o.image);
        p.output_copy_rect = {0, 0, out_w, out_h};
    }
    upscale(p);
    auto &dst = o.image;
    transition(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_QUEUE_FAMILY_FOREIGN_EXT, family);
    // The tracker accounts for image pixels. HUD borders can extend to the
    // outer edge of the expanded tiles and must also be erased on slot reuse.
    copy(retained_upscaled_image_, dst, unite(p.output_copy_rect, o.overlay));
    VkAccessFlags writes = VK_ACCESS_TRANSFER_WRITE_BIT;
    if (damage_overlay_) {
        const uint32_t full = p.action == UMESHU_DAMAGE_ACTION_FULL_FRAME;
        transition(dst, kGeneral, writes, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        const OverlayPush pc{out_w, out_h, p.scale_factor, full, tiles_x, full ? 0xB000BFFFu : 0xB0FFFF00u};
        dispatch(overlay, {dst, active_tiles_buf_, diff_state_buf_}, &pc, full ? tiles_x : 0, tiles_y);
        writes |= VK_ACCESS_SHADER_WRITE_BIT;
        Rect r = expand(p.input_damage, p.expand_radius_tiles * kTile, width, height);
        const auto s = p.scale_factor;
        o.overlay = full ? Rect{0, 0, out_w, out_h} : Rect{r.x * s, r.y * s, r.width * s, r.height * s};
        p.output_damage_rect = unite(p.output_damage_rect, unite(last_overlay, o.overlay));
        last_overlay = o.overlay;
    }
    transition(dst, kGeneral, writes, 0, family, VK_QUEUE_FAMILY_FOREIGN_EXT);
    return o;
}

PresentOutcome HostVulkanPresenter::Impl::frame(Image *current, int fd) {
    // configure() waited for the previous submission. Queue submission makes
    // coherent host writes visible to both diff and the forced-full expand pass.
    DiffHeader header{0, UINT32_MAX, UINT32_MAX, 0, 0, 0, {}};
    std::memset(diff_state_buf_.mapped, 0, diff_state_buf_.size);
    std::memcpy(diff_state_buf_.mapped, &header, sizeof(header));
    if (current && prev_input_valid_ && !force_full) {
        header = compare(*current, fd);
        fd = -1;
    } else {
        header = {tiles_x * tiles_y, 0, 0, tiles_x - 1, tiles_y - 1, 0, {}};
    }
    Decision p = tracker.plan(header);
    PresentOutcome result;
    if (p.action == UMESHU_DAMAGE_ACTION_SKIP) {
        result.action = PresentAction::Skip;
        return result;
    }
    if (snapshot.ahb) destroy(snapshot);
    begin();
    // Once updated, the private input equals the current frame. All filters
    // read this snapshot, independent of subsequent game-side slot reuse.
    if (current && p.input_damage.width && p.input_damage.height) {
        transition(*current, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_QUEUE_FAMILY_FOREIGN_EXT, family);
        transition(prev_input_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        copy(*current, prev_input_image_, p.input_damage);
        transition(prev_input_image_, kGeneral, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);
    }
    if (!upscaler_mode_ && damage_overlay_) {
        auto &canvas = retained_upscaled_image_;
        transition(canvas, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                   VK_ACCESS_TRANSFER_WRITE_BIT);
        copy(current ? *current : prev_input_image_, canvas, p.input_damage);
        transition(canvas, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_TRANSFER_READ_BIT);
    }
    if (current && current->layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
        transition(*current, kGeneral, VK_ACCESS_TRANSFER_READ_BIT, 0, family, VK_QUEUE_FAMILY_FOREIGN_EXT);
    if (upscaler_mode_ || damage_overlay_) {
        require(p.output_slot < kPoolSize, "invalid output slot");
        auto &o = render_output(p);
        result.release = std::make_shared<OutputRelease>();
        result.release_fence_fd = submit(fd, true, o.release ? o.release->fd.load() : -1);
        o.release = result.release;
        result.action = PresentAction::PresentOutputAhb;
        result.output_ahb = o.image.ahb;
        result.output_w = out_w;
        result.output_h = out_h;
        result.damage_rect = p.output_damage_rect;
    } else if (!current) {
        // The game may have recycled every input slot while paused. Publish
        // an independent 1x copy without retaining a four-buffer Off pool.
        allocate_output(snapshot);
        transition(snapshot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_QUEUE_FAMILY_FOREIGN_EXT, family);
        copy(prev_input_image_, snapshot, {0, 0, width, height});
        transition(snapshot, kGeneral, VK_ACCESS_TRANSFER_WRITE_BIT, 0, family, VK_QUEUE_FAMILY_FOREIGN_EXT);
        result.release_fence_fd = submit(-1, true);
        result.action = PresentAction::PresentOutputAhb;
        result.output_ahb = snapshot.ahb;
        result.output_w = width;
        result.output_h = height;
        result.damage_rect = p.input_damage;
    } else {
        result.release_fence_fd = submit(fd, true);
        result.action = PresentAction::PresentOriginal;
        result.damage_rect = p.input_damage;
    }
    prev_input_valid_ = true;
    force_full = false;
    return result;
}

HostVulkanPresenter::HostVulkanPresenter() {
    try {
        impl_ = std::make_unique<Impl>();
        impl_->init();
        available_ = true;
    } catch (const PresenterError &) {
        reset();
    } catch (const std::bad_alloc &) {
        reset();
    }
}

HostVulkanPresenter::~HostVulkanPresenter() = default;

void HostVulkanPresenter::reset() {
    available_ = false;
    if (impl_) final_stats_ = impl_->tracker.stats();
    impl_.reset();
}

bool HostVulkanPresenter::has_retained_input() const {
    return impl_ && impl_->prev_input_valid_;
}

umeshu_damage_stats HostVulkanPresenter::stats() const {
    return impl_ ? impl_->tracker.stats() : final_stats_;
}

void HostVulkanPresenter::invalidate(bool discard_input) {
    if (impl_) impl_->invalidate(discard_input);
}

void HostVulkanPresenter::set_upscaler_mode(uint32_t mode) {
    if (impl_ && mode <= UMESHU_UPSCALER_ANIME4K_FAST && impl_->upscaler_mode_ != mode) {
        impl_->upscaler_mode_ = mode;
        impl_->outputs_dirty = true;
        invalidate();
    }
}

void HostVulkanPresenter::set_damage_overlay(bool enabled) {
    if (impl_ && impl_->damage_overlay_ != enabled) {
        impl_->damage_overlay_ = enabled;
        impl_->outputs_dirty = true;
        invalidate();
    }
}

void HostVulkanPresenter::set_dedup_enabled(bool enabled) {
    if (impl_) impl_->dedup_enabled_ = enabled;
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
    } catch (const PresenterError &) {
        reset();
    } catch (const std::bad_alloc &) {
        reset();
    }
    return {};
}

PresentOutcome HostVulkanPresenter::reprocess_retained_frame() {
    if (!has_retained_input()) return {};
    try {
        invalidate();
        impl_->configure(impl_->width, impl_->height);
        return impl_->frame(nullptr, -1);
    } catch (const PresenterError &) {
        reset();
    } catch (const std::bad_alloc &) {
        reset();
    }
    return {};
}

} // namespace umeshu_host
