// Test through the negotiated dispatch interface. No loader, window or GPU required.
#ifdef NDEBUG
#undef NDEBUG
#endif
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>
#include "adaptive_passthrough.hpp"
#include "all_display_shaders_spv.h"
#include "umeshu_vk_display_core.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <unistd.h>

namespace {
template<class T> T info(VkStructureType type) {
    T x{};
    x.sType = type;
    return x;
}

// A synchronous ICD. Track owned handles (including pool children), binary
// signals, image layouts and one representative input pixel at (16,16).
struct Dispatch { void *key; };
Dispatch instance_data{&instance_data}, gpu_data{&instance_data};
Dispatch device_data{&device_data}, queue_data{&device_data};
auto instance = reinterpret_cast<VkInstance>(&instance_data);
auto gpu = reinterpret_cast<VkPhysicalDevice>(&gpu_data);
auto device = reinterpret_cast<VkDevice>(&device_data);
auto queue = reinterpret_cast<VkQueue>(&queue_data);
using Alloc = const VkAllocationCallbacks *;
std::set<void *> live, signals;
std::map<void *, std::vector<void *>> children;
std::map<VkImage, VkImageCreateInfo> images;
std::map<VkImage, VkImageLayout> layouts;
std::map<VkImageView, VkImage> views;
std::map<VkImage, int> pixels;
std::map<VkSwapchainKHR, std::array<VkImage, 3>> swaps;
std::map<VkDeviceMemory, std::vector<uint32_t>> mapped;
std::map<VkBuffer, VkDeviceMemory> bindings;
std::map<VkDescriptorSet, VkBuffer> diff_buffers;
std::map<VkShaderModule, std::string> shaders;
std::map<VkPipeline, std::string> pipelines;
std::map<VkDescriptorSet, std::array<VkImageView, 2>> inputs;
VkSwapchainCreateInfoKHR last{};
VkDescriptorSet bound_set{};
std::map<VkDescriptorSet, std::vector<VkDescriptorImageInfo>> descriptor_images;
std::map<VkDescriptorSet, std::array<VkBuffer, 5>> descriptor_buffers;
std::map<VkBuffer, uint32_t> indirect_counts;
std::array<uint32_t, 6> push_words{};
std::vector<uint32_t> indirect_groups;
VkCommandBuffer expected_cmd{};
bool indirect_visible = false, diff_visible = false, expanded_visible = false;
uint32_t bilinear_dispatches = 0;
std::string pipeline;
std::vector<std::string> dispatches;
std::vector<VkExtent3D> copies;
std::vector<VkImageCopy> input_copies;
uint32_t input_transitions = 0;
std::vector<VkImageCopy> swap_copies;
std::vector<uint32_t> dirty_indices;
uint32_t style_mode = 0;
VkImage raw_reference{}, filtered_input{}, overlay_target{};
uint32_t acquired = 0, presented = 0, empty_submits = 0, callbacks = 0;
uint32_t max_extent = 4096, fail_view = 0;
bool storage = false, fail_swap = false;
VkResult acquire_result = VK_SUCCESS;

template<class T> T make(void *parent = nullptr) {
    auto p = new Dispatch{&device_data};
    live.insert(p);
    if (parent) children[parent].push_back(p);
    return reinterpret_cast<T>(p);
}
void drop(void *p) {
    assert(live.erase(p) == 1);
    signals.erase(p);
    for (auto child : children[p]) drop(child);
    children.erase(p);
    delete static_cast<Dispatch *>(p);
}
void signal(void *p) { if (p) assert(signals.insert(p).second); }
void consume(void *p) { assert(signals.erase(p) == 1); }

VkResult CreateInstance(const VkInstanceCreateInfo *ci, Alloc, VkInstance *out) {
    assert(!static_cast<const VkLayerInstanceCreateInfo *>(ci->pNext)->u.pLayerInfo);
    *out = instance;
    return VK_SUCCESS;
}
void DestroyInstance(VkInstance i, Alloc) { assert(i == instance); }
VkResult CreateDevice(VkPhysicalDevice g, const VkDeviceCreateInfo *ci, Alloc, VkDevice *out) {
    assert(g == gpu && !static_cast<const VkLayerDeviceCreateInfo *>(ci->pNext)->u.pLayerInfo);
    *out = device;
    return VK_SUCCESS;
}
void DestroyDevice(VkDevice h, Alloc) { assert(h == device && live.empty()); }
VkResult set_loader(VkDevice d, void *p) {
    assert(d == device);
    static_cast<Dispatch *>(p)->key = &device_data;
    ++callbacks;
    return VK_SUCCESS;
}
void GetPhysicalDeviceProperties(VkPhysicalDevice, VkPhysicalDeviceProperties *p) {
    p->limits.maxImageDimension2D = 8192;
    p->limits.maxStorageBufferRange = 1u << 26;
}
void GetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties *p) {
    p->memoryTypeCount = 1;
    p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}
void GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice, uint32_t *count, VkQueueFamilyProperties *p) {
    *count = 2;
    if (p) p[1].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
}
VkResult GetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR *c) {
    c->maxImageExtent = {max_extent, max_extent};
    c->supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (storage) c->supportedUsageFlags |= VK_IMAGE_USAGE_STORAGE_BIT;
    return VK_SUCCESS;
}
void GetDeviceQueue(VkDevice, uint32_t family, uint32_t index, VkQueue *out) {
    assert(family == 1 && !index);
    *out = queue;
}
void GetDeviceQueue2(VkDevice d, const VkDeviceQueueInfo2 *i, VkQueue *out) {
    GetDeviceQueue(d, i->queueFamilyIndex, i->queueIndex, out);
}

#define CREATE(t) VkResult Create##t(VkDevice, const Vk##t##CreateInfo *, Alloc, Vk##t *p) { \
    *p = make<Vk##t>(); return VK_SUCCESS; }
#define DESTROY(t) void Destroy##t(VkDevice, Vk##t p, Alloc) { drop(p); }
#define SIMPLE(t) CREATE(t) DESTROY(t)
SIMPLE(CommandPool)
SIMPLE(Fence)
SIMPLE(Semaphore)
SIMPLE(Sampler)
SIMPLE(Buffer)
SIMPLE(DescriptorPool)
SIMPLE(DescriptorSetLayout)
SIMPLE(PipelineLayout)
DESTROY(ShaderModule)
DESTROY(Pipeline)
#undef CREATE
#undef DESTROY
#undef SIMPLE

VkResult CreateImage(VkDevice, const VkImageCreateInfo *ci, Alloc, VkImage *p) {
    *p = make<VkImage>();
    images[*p] = *ci;
    layouts[*p] = VK_IMAGE_LAYOUT_UNDEFINED;
    pixels[*p] = -1;
    return VK_SUCCESS;
}
// Swapchain images are freed with their parent, bypassing DestroyImage.
void forget_image(VkImage image) {
    if (raw_reference == image) raw_reference = VK_NULL_HANDLE;
    if (filtered_input == image) filtered_input = VK_NULL_HANDLE;
    if (overlay_target == image) overlay_target = VK_NULL_HANDLE;
    images.erase(image);
    layouts.erase(image);
    pixels.erase(image);
}
void DestroyImage(VkDevice, VkImage image, Alloc) {
    forget_image(image);
    drop(image);
}
VkResult CreateImageView(VkDevice, const VkImageViewCreateInfo *ci, Alloc, VkImageView *p) {
    if (fail_view && !--fail_view) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *p = make<VkImageView>();
    views[*p] = ci->image;
    return VK_SUCCESS;
}
void DestroyImageView(VkDevice, VkImageView view, Alloc) {
    views.erase(view);
    drop(view);
}
void GetImageMemoryRequirements(VkDevice, VkImage, VkMemoryRequirements *r) { *r = {4096, 16, 1}; }
void GetBufferMemoryRequirements(VkDevice, VkBuffer, VkMemoryRequirements *r) { *r = {4096, 16, 1}; }
VkResult AllocateMemory(VkDevice, const VkMemoryAllocateInfo *, Alloc, VkDeviceMemory *p) {
    *p = make<VkDeviceMemory>();
    return VK_SUCCESS;
}
void FreeMemory(VkDevice, VkDeviceMemory p, Alloc) { drop(p); }
VkResult BindImageMemory(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; }
VkResult BindBufferMemory(VkDevice, VkBuffer b, VkDeviceMemory m, VkDeviceSize) {
    bindings[b] = m;
    return VK_SUCCESS;
}
VkResult MapMemory(VkDevice, VkDeviceMemory m, VkDeviceSize, VkDeviceSize size, VkMemoryMapFlags, void **p) {
    mapped[m].resize(size / 4);
    *p = mapped[m].data();
    return VK_SUCCESS;
}
void UnmapMemory(VkDevice, VkDeviceMemory p) { assert(mapped.erase(p)); }
VkResult CreateShaderModule(VkDevice, const VkShaderModuleCreateInfo *ci, Alloc, VkShaderModule *p) {
    using namespace umeshu_display_shaders;
    *p = make<VkShaderModule>();
#define IDENTIFY(n) if (ci->codeSize == sizeof(kShader_##n##_spv) && \
        !std::memcmp(ci->pCode, kShader_##n##_spv, ci->codeSize)) shaders[*p] = #n
    IDENTIFY(tile_diff);
    IDENTIFY(tile_expand);
    IDENTIFY(tile_finalize_indirect);
    IDENTIFY(fsr1_easu);
    IDENTIFY(fsr1_rcas);
    IDENTIFY(anime4k_fast_luma);
    IDENTIFY(anime4k_fast_upscale);
    IDENTIFY(dedither);
    IDENTIFY(display_style);
    IDENTIFY(damage_overlay);
#undef IDENTIFY
    assert(!shaders[*p].empty());
    return VK_SUCCESS;
}
VkResult CreateComputePipelines(VkDevice, VkPipelineCache, uint32_t n, const VkComputePipelineCreateInfo *ci,
                                Alloc, VkPipeline *p) {
    assert(n == 1);
    *p = make<VkPipeline>();
    pipelines[*p] = shaders.at(ci->stage.module);
    return VK_SUCCESS;
}
VkResult AllocateDescriptorSets(VkDevice, const VkDescriptorSetAllocateInfo *ci, VkDescriptorSet *set) {
    *set = make<VkDescriptorSet>(ci->descriptorPool);
    return VK_SUCCESS;
}
void UpdateDescriptorSets(VkDevice, uint32_t n, const VkWriteDescriptorSet *w, uint32_t, const VkCopyDescriptorSet *) {
    auto &image_infos = descriptor_images[w[0].dstSet];
    image_infos.clear();
    for (uint32_t i = 0; i < n; ++i) {
        if (w[i].pImageInfo) image_infos.push_back(*w[i].pImageInfo);
        if (w[i].pBufferInfo) descriptor_buffers[w[i].dstSet][i] = w[i].pBufferInfo->buffer;
    }
    if (n == 3 && w[2].pBufferInfo) diff_buffers[w[2].dstSet] = w[2].pBufferInfo->buffer;
    for (uint32_t i = 0; i < n; ++i)
        if (w[i].pImageInfo && i < 2) inputs[w[i].dstSet][i] = w[i].pImageInfo->imageView;
}
VkResult AllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo *ci, VkCommandBuffer *p) {
    *p = make<VkCommandBuffer>(ci->commandPool);
    return VK_SUCCESS;
}
VkResult ResetCommandPool(VkDevice, VkCommandPool, VkCommandPoolResetFlags) { return VK_SUCCESS; }
VkResult BeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo *) { return VK_SUCCESS; }
VkResult EndCommandBuffer(VkCommandBuffer) { return VK_SUCCESS; }
void CmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline p) { pipeline = pipelines.at(p); }
void CmdBindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t,
                           const VkDescriptorSet *set, uint32_t, const uint32_t *) { bound_set = *set; }
void CmdPushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t size, const void *p) {
    assert(size <= sizeof(push_words));
    std::memcpy(push_words.data(), p, size);
}
void CmdFillBuffer(VkCommandBuffer cmd, VkBuffer b, VkDeviceSize offset, VkDeviceSize size, uint32_t value) {
    if (expected_cmd) assert(cmd == expected_cmd);
    auto &words = mapped.at(bindings.at(b));
    assert((offset + size) / 4 <= words.size() && offset % 4 == 0 && size % 4 == 0);
    std::fill_n(words.begin() + offset / 4, size / 4, value);
}
void CmdPipelineBarrier(VkCommandBuffer cmd, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags,
                        uint32_t count, const VkMemoryBarrier *memory, uint32_t, const VkBufferMemoryBarrier *,
                        uint32_t n, const VkImageMemoryBarrier *b) {
    if (expected_cmd) {
        assert(cmd == expected_cmd && src != VK_PIPELINE_STAGE_ALL_COMMANDS_BIT && dst != VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    }
    if (count && src == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT && (dst & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) &&
        (memory->srcAccessMask & VK_ACCESS_SHADER_WRITE_BIT) && (memory->dstAccessMask & VK_ACCESS_SHADER_READ_BIT)) {
        if (pipeline == "tile_diff" && (memory->dstAccessMask & VK_ACCESS_SHADER_WRITE_BIT)) diff_visible = true;
        if (pipeline == "tile_expand") expanded_visible = true;
    }
    if (count && (dst & VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT) && (memory->dstAccessMask & VK_ACCESS_INDIRECT_COMMAND_READ_BIT))
        indirect_visible = true;
    for (uint32_t i = 0; i < n; ++i) {
        if (!expected_cmd && b[i].image == raw_reference) ++input_transitions;
        if (b[i].newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            assert(dst == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT && b[i].dstAccessMask == VK_ACCESS_SHADER_READ_BIT);
            if (b[i].oldLayout == VK_IMAGE_LAYOUT_GENERAL)
                assert(src == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT && (b[i].srcAccessMask & VK_ACCESS_SHADER_WRITE_BIT));
        }
        assert(layouts[b[i].image] == b[i].oldLayout);
        layouts[b[i].image] = b[i].newLayout;
    }
}
void CmdCopyImage(VkCommandBuffer, VkImage a, VkImageLayout al, VkImage b, VkImageLayout bl,
                  uint32_t n, const VkImageCopy *r) {
    assert(n && n <= UMESHU_DISPLAY_MAX_DAMAGE_RECTS && layouts[a] == al && layouts[b] == bl);
    if (!expected_cmd && b == raw_reference) {
        assert(input_copies.empty());
        input_copies.assign(r, r + n);
    }
    pixels[b] = pixels[a];
    for (uint32_t i = 0; i < n; ++i) {
        assert(r[i].extent.width && r[i].extent.height);
        copies.push_back(r[i].extent);
        for (const auto &swap : swaps)
            if (std::find(swap.second.begin(), swap.second.end(), b) != swap.second.end())
                swap_copies.push_back(r[i]);
    }
}
void CmdBlitImage(VkCommandBuffer, VkImage a, VkImageLayout al, VkImage b, VkImageLayout bl,
                  uint32_t n, const VkImageBlit *, VkFilter) {
    assert(n == 1 && layouts[a] == al && layouts[b] == bl);
    pixels[b] = pixels[a];
}
void check_descriptors(VkCommandBuffer cmd) {
    if (expected_cmd) assert(cmd == expected_cmd);
    const auto &descriptors = descriptor_images.at(bound_set);
    for (size_t i = 0; i < descriptors.size(); ++i) {
        const auto &im = descriptors[i];
        bool sampled = im.sampler && !(pipeline == "tile_diff" && i == 0);
        assert(im.imageLayout == (sampled ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL));
        assert(layouts.at(views.at(im.imageView)) == im.imageLayout);
    }
    if (pipeline == "tile_diff") raw_reference = views.at(descriptors[1].imageView);
    if (pipeline == "dedither") {
        raw_reference = views.at(descriptors[0].imageView);
        filtered_input = views.at(descriptors[1].imageView);
        assert(raw_reference != filtered_input);
    }
    if (filtered_input && (pipeline == "fsr1_easu" || pipeline == "anime4k_fast_luma" ||
                           pipeline == "anime4k_fast_upscale" || pipeline == "display_style"))
        assert(views.at(descriptors[0].imageView) == filtered_input);
    if (pipeline == "display_style") {
        style_mode = push_words[5];
        assert(style_mode >= 1 && style_mode <= 3);
        assert(views.at(descriptors[1].imageView) != raw_reference);
    }
    if (pipeline == "damage_overlay") {
        overlay_target = views.at(descriptors[0].imageView);
        assert(overlay_target != raw_reference && overlay_target != filtered_input);
    }
    if (pipeline == "fsr1_easu" && (push_words[4] & 2)) ++bilinear_dispatches;
}
void CmdDispatch(VkCommandBuffer cmd, uint32_t x, uint32_t y, uint32_t z) {
    assert(x && y && z);
    check_descriptors(cmd);
    dispatches.push_back(pipeline);
    if (pipeline == "tile_diff") {
        diff_visible = false;
        assert(x == push_words[2] && y == push_words[3]);
        auto &words = mapped.at(bindings.at(diff_buffers.at(bound_set)));
        assert(!words[0] && words[1] == UINT32_MAX && !words[8]);
        auto &v = inputs.at(bound_set);
        auto a = views.at(v[0]), b = views.at(v[1]);
        assert(layouts[a] == VK_IMAGE_LAYOUT_GENERAL && layouts[b] == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (!dirty_indices.empty()) {
            for (auto bit : dirty_indices) {
                assert(bit < x * y);
                ++words[0];
                words[1] = std::min(words[1], bit % x);
                words[2] = std::min(words[2], bit / x);
                words[3] = std::max(words[3], bit % x);
                words[4] = std::max(words[4], bit / x);
                words[8 + bit / 32] |= 1u << (bit % 32);
            }
        } else if (pixels[a] != pixels[b]) {
            words[0] = 1;
            words[1] = words[2] = words[3] = words[4] = 2;
            words[8 + (2 * x + 2) / 32] = 1u << ((2 * x + 2) % 32);
        }
    } else if (pipeline == "tile_expand") {
        if (expected_cmd && !push_words[3]) assert(diff_visible);
        expanded_visible = false;
        auto &words = mapped.at(bindings.at(descriptor_buffers.at(bound_set)[0]));
        const auto cols = push_words[0], rows = push_words[1], radius = push_words[2];
        assert(words[5] == 0);
        for (uint32_t ty = 0; ty < rows; ++ty) for (uint32_t tx = 0; tx < cols; ++tx) {
            bool active = push_words[3] != 0;
            for (auto j = ty - std::min(ty, radius); !active && j <= std::min(rows-1, ty+radius); ++j)
                for (auto i = tx - std::min(tx, radius); !active && i <= std::min(cols-1, tx+radius); ++i) {
                    const auto bit = j * cols + i;
                    active = (words[8 + bit / 32] >> (bit % 32)) & 1;
                }
            words[5] += active;
        }
    } else if (pipeline == "tile_finalize_indirect") {
        assert(expanded_visible);
        auto &buffers = descriptor_buffers.at(bound_set);
        indirect_counts[buffers[1]] = mapped.at(bindings.at(buffers[0]))[5];
        indirect_visible = false;
    }
}
void CmdDispatchIndirect(VkCommandBuffer cmd, VkBuffer b, VkDeviceSize offset) {
    check_descriptors(cmd);
    assert(indirect_visible && offset == 0);
    indirect_groups.push_back(indirect_counts.at(b));
    dispatches.push_back(pipeline + "*");
}

VkResult QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    assert(!expected_cmd && q == queue);
    for (uint32_t i = 0; i < n; ++i) {
        if (!s[i].commandBufferCount) ++empty_submits;
        for (uint32_t j = 0; j < s[i].waitSemaphoreCount; ++j) {
            assert(s[i].pWaitDstStageMask[j]);
            consume(s[i].pWaitSemaphores[j]);
        }
        for (uint32_t j = 0; j < s[i].signalSemaphoreCount; ++j) signal(s[i].pSignalSemaphores[j]);
    }
    signal(f);
    return VK_SUCCESS;
}
VkResult WaitForFences(VkDevice, uint32_t n, const VkFence *f, VkBool32, uint64_t) {
    assert(!expected_cmd && n == 1 && signals.count(*f));
    return VK_SUCCESS;
}
VkResult ResetFences(VkDevice, uint32_t n, const VkFence *f) {
    assert(n == 1);
    consume(*f);
    return VK_SUCCESS;
}
VkResult DeviceWaitIdle(VkDevice) { return VK_SUCCESS; }

VkResult CreateSwapchainKHR(VkDevice, const VkSwapchainCreateInfoKHR *ci, Alloc, VkSwapchainKHR *p) {
    if (fail_swap) {
        fail_swap = false;
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    last = *ci;
    *p = make<VkSwapchainKHR>();
    for (auto &im : swaps[*p]) {
        im = make<VkImage>(*p);
        layouts[im] = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    return VK_SUCCESS;
}
void DestroySwapchainKHR(VkDevice, VkSwapchainKHR s, Alloc) {
    for (auto image : swaps.at(s)) forget_image(image);
    assert(swaps.erase(s));
    drop(s);
}
VkResult GetSwapchainImagesKHR(VkDevice, VkSwapchainKHR s, uint32_t *n, VkImage *out) {
    *n = out ? std::min(*n, 3u) : 3;
    if (out) std::copy_n(swaps.at(s).begin(), *n, out);
    return *n == 3 ? VK_SUCCESS : VK_INCOMPLETE;
}
VkResult AcquireNextImageKHR(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore sem, VkFence f, uint32_t *i) {
    if (acquire_result < 0) return acquire_result;
    constexpr uint32_t order[] = {2, 0, 2, 1, 0};
    *i = order[acquired++ % 5];
    signal(sem);
    signal(f);
    return acquire_result;
}
VkResult AcquireNextImage2KHR(VkDevice d, const VkAcquireNextImageInfoKHR *ci, uint32_t *i) {
    return AcquireNextImageKHR(d, ci->swapchain, ci->timeout, ci->semaphore, ci->fence, i);
}
#ifdef VK_KHR_present_wait
uint64_t waited_id = 0;
VkResult WaitForPresentKHR(VkDevice, VkSwapchainKHR, uint64_t id, uint64_t) {
    waited_id = id;
    return VK_SUCCESS;
}
#endif
VkResult QueuePresentKHR(VkQueue q, const VkPresentInfoKHR *p) {
#ifdef VK_EXT_swapchain_maintenance1
    for (auto n = static_cast<const VkBaseInStructure *>(p->pNext); n; n = n->pNext)
        if (n->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT)
            signal(*reinterpret_cast<const VkSwapchainPresentFenceInfoEXT *>(n)->pFences);
#endif
    assert(q == queue && p->swapchainCount == 1 && p->waitSemaphoreCount == 1);
    consume(*p->pWaitSemaphores);
    auto image = swaps.at(*p->pSwapchains).at(*p->pImageIndices);
    assert(layouts[image] == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if (p->pResults) *p->pResults = VK_SUCCESS;
    ++presented;
    return VK_SUCCESS;
}

#define PROC(f) if (!std::strcmp(entry, "vk" #f)) \
    return reinterpret_cast<PFN_vkVoidFunction>(static_cast<PFN_vk##f>(f))
PFN_vkVoidFunction gdpa(VkDevice, const char *entry) {
#ifdef VK_KHR_present_wait
    PROC(WaitForPresentKHR);
#endif
    PROC(DestroyDevice); PROC(GetDeviceQueue); PROC(GetDeviceQueue2);
    PROC(CreateSwapchainKHR); PROC(DestroySwapchainKHR); PROC(GetSwapchainImagesKHR);
    PROC(AcquireNextImageKHR); PROC(AcquireNextImage2KHR); PROC(QueuePresentKHR);
    PROC(QueueSubmit); PROC(WaitForFences); PROC(ResetFences); PROC(DeviceWaitIdle);
    PROC(CreateCommandPool); PROC(DestroyCommandPool); PROC(AllocateCommandBuffers); PROC(ResetCommandPool);
    PROC(BeginCommandBuffer); PROC(EndCommandBuffer); PROC(CreateFence); PROC(DestroyFence);
    PROC(CreateSemaphore); PROC(DestroySemaphore); PROC(CreateImage); PROC(DestroyImage);
    PROC(GetImageMemoryRequirements); PROC(BindImageMemory); PROC(CreateImageView); PROC(DestroyImageView);
    PROC(CreateBuffer); PROC(DestroyBuffer); PROC(GetBufferMemoryRequirements); PROC(BindBufferMemory);
    PROC(AllocateMemory); PROC(FreeMemory); PROC(MapMemory); PROC(UnmapMemory); PROC(CreateSampler);
    PROC(DestroySampler); PROC(CreateDescriptorPool); PROC(DestroyDescriptorPool); PROC(AllocateDescriptorSets);
    PROC(UpdateDescriptorSets); PROC(CreateDescriptorSetLayout); PROC(DestroyDescriptorSetLayout);
    PROC(CreatePipelineLayout); PROC(DestroyPipelineLayout); PROC(CreateShaderModule); PROC(DestroyShaderModule);
    PROC(CreateComputePipelines); PROC(DestroyPipeline); PROC(CmdPipelineBarrier); PROC(CmdCopyImage);
    PROC(CmdFillBuffer); PROC(CmdBlitImage); PROC(CmdBindPipeline); PROC(CmdBindDescriptorSets); PROC(CmdPushConstants);
    PROC(CmdDispatch); PROC(CmdDispatchIndirect);
    return nullptr;
}
PFN_vkVoidFunction gipa(VkInstance, const char *entry) {
    PROC(CreateInstance); PROC(DestroyInstance); PROC(CreateDevice);
    PROC(GetPhysicalDeviceProperties); PROC(GetPhysicalDeviceMemoryProperties);
    PROC(GetPhysicalDeviceQueueFamilyProperties); PROC(GetPhysicalDeviceSurfaceCapabilitiesKHR);
    return nullptr;
}
#undef PROC

VkNegotiateLayerInterface api{};
#define INSTANCE(f) reinterpret_cast<PFN_vk##f>(api.pfnGetInstanceProcAddr(instance, "vk" #f))
#define DEVICE(f) reinterpret_cast<PFN_vk##f>(api.pfnGetDeviceProcAddr(device, "vk" #f))
#define OK(call) assert((call) == VK_SUCCESS)
void start() {
    api.sType = LAYER_NEGOTIATE_INTERFACE_STRUCT;
    api.loaderLayerInterfaceVersion = 3;
    OK(vkNegotiateLoaderLayerInterfaceVersion(&api));
    assert(api.loaderLayerInterfaceVersion == 2 && api.pfnGetDeviceProcAddr && api.pfnGetInstanceProcAddr);
    uint32_t n = 0;
    auto enumerate = INSTANCE(EnumerateInstanceLayerProperties);
    OK(enumerate(&n, nullptr));
    VkLayerProperties prop{};
    assert(n == 1);
    n = 0;
    assert(enumerate(&n, &prop) == VK_INCOMPLETE);
    n = 1;
    OK(enumerate(&n, &prop));
    assert(!std::strcmp(prop.layerName, "VK_LAYER_UMESHU_display"));
    assert(prop.specVersion == VK_API_VERSION_1_1 && prop.implementationVersion == 1);
    OK(INSTANCE(EnumerateInstanceExtensionProperties)(prop.layerName, &n, nullptr));
    assert(n == 0);

    VkLayerInstanceLink il{};
    il.pfnNextGetInstanceProcAddr = gipa;
    auto li = info<VkLayerInstanceCreateInfo>(VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    li.function = VK_LAYER_LINK_INFO;
    li.u.pLayerInfo = &il;
    auto ic = info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    ic.pNext = &li;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(api.pfnGetInstanceProcAddr({}, "vkCreateInstance"));
    OK(create(&ic, nullptr, &instance));
    VkLayerDeviceLink dl{};
    dl.pfnNextGetInstanceProcAddr = gipa;
    dl.pfnNextGetDeviceProcAddr = gdpa;
    auto ld = info<VkLayerDeviceCreateInfo>(VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    ld.u.pLayerInfo = &dl;
    ld.function = VK_LAYER_LINK_INFO;
    auto cb = info<VkLayerDeviceCreateInfo>(VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    cb.function = VK_LOADER_DATA_CALLBACK;
    cb.u.pfnSetDeviceLoaderData = set_loader;
    ld.pNext = &cb;
    auto qc = info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    qc.queueFamilyIndex = 1;
    qc.queueCount = 1;
    auto dc = info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    dc.pNext = &ld;
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qc;
    OK(INSTANCE(CreateDevice)(gpu, &dc, nullptr, &device));
    VkQueue q{};
    DEVICE(GetDeviceQueue)(device, 1, 0, &q);
    assert(q == queue);
    auto qi = info<VkDeviceQueueInfo2>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2);
    qi.queueFamilyIndex = 1;
    DEVICE(GetDeviceQueue2)(device, &qi, &q);
    assert(q == queue && DEVICE(CreateImage) == CreateImage && INSTANCE(QueuePresentKHR) == DEVICE(QueuePresentKHR));
    std::puts("PASS loader v2, enumeration and dispatch");
}

void reset_input_stats() {
    input_copies.clear();
    input_transitions = 0;
}

struct Swap {
    VkSwapchainKHR h{};
    VkImage guest[3]{};
    uint64_t frame_id = 0;
    VkSemaphore available = make<VkSemaphore>(), done = make<VkSemaphore>();
    VkFence fence = make<VkFence>();
    explicit Swap(uint32_t scale, VkFormat format = VK_FORMAT_R8G8B8A8_UNORM) {
        acquired = presented = empty_submits = 0;
        auto ci = info<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
        ci.imageFormat = format;
        ci.imageArrayLayers = 1;
        ci.imageExtent = {64, 48};
        ci.minImageCount = 2;
        ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        OK(DEVICE(CreateSwapchainKHR)(device, &ci, nullptr, &h));
        uint32_t n = 0;
        OK(DEVICE(GetSwapchainImagesKHR)(device, h, &n, nullptr));
        assert(n == 3);
        n = 1;
        assert(DEVICE(GetSwapchainImagesKHR)(device, h, &n, guest) == VK_INCOMPLETE && n == 1);
        n = 3;
        OK(DEVICE(GetSwapchainImagesKHR)(device, h, &n, guest));
        if (!scale) {
            assert(last.imageUsage == ci.imageUsage && last.imageExtent.width == 64);
            assert(guest[0] == swaps[h][0] && mapped.empty());
            return;
        }
        assert(last.imageExtent.width == 64 * scale && last.imageExtent.height == 48 * scale);
        assert((last.imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) && callbacks >= 2);
        for (auto g : guest) {
            auto &im = images.at(g);
            assert(im.extent.width == 64 && im.extent.height == 48 && im.format == format);
            assert(im.usage == (ci.imageUsage | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT));
            assert(std::find(swaps[h].begin(), swaps[h].end(), g) == swaps[h].end());
        }
    }
    ~Swap() {
        DEVICE(DestroySwapchainKHR)(device, h, nullptr);
        reset_input_stats();
        drop(available);
        drop(done);
        drop(fence);
        if (swaps.empty()) {
            assert(live.empty() && signals.empty() && mapped.empty());
            assert(images.empty() && layouts.empty() && pixels.empty() && views.empty());
            assert(!raw_reference && !filtered_input && !overlay_target);
        }
    }
    VkResult frame(int color, bool use2 = false) {
        uint32_t i = 0;
        auto ai = info<VkAcquireNextImageInfoKHR>(VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR);
        ai.swapchain = h;
        ai.timeout = UINT64_MAX;
        ai.semaphore = available;
        ai.fence = fence;
        ai.deviceMask = 1;
        if (use2) OK(DEVICE(AcquireNextImage2KHR)(device, &ai, &i));
        else OK(DEVICE(AcquireNextImageKHR)(device, h, UINT64_MAX, available, fence, &i));
        assert(i < 3);
        consume(available);
        consume(fence);
        pixels[guest[i]] = color;
        layouts[guest[i]] = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        signal(done);
        dispatches.clear();
        indirect_groups.clear();
        reset_input_stats();
        copies.clear();
        swap_copies.clear();
        style_mode = 0;
        filtered_input = overlay_target = raw_reference = {};
        auto p = info<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
        p.swapchainCount = p.waitSemaphoreCount = 1;
        p.pSwapchains = &h;
        p.pImageIndices = &i;
        p.pWaitSemaphores = &done;
        VkResult result = VK_NOT_READY;
        p.pResults = &result;
        ++frame_id;
#ifdef VK_KHR_present_id
        auto id = info<VkPresentIdKHR>(VK_STRUCTURE_TYPE_PRESENT_ID_KHR);
        id.swapchainCount = 1;
        id.pPresentIds = &frame_id;
        p.pNext = &id;
#endif
#ifdef VK_EXT_swapchain_maintenance1
        auto fences = info<VkSwapchainPresentFenceInfoEXT>(VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT);
        fences.swapchainCount = 1;
        fences.pFences = &fence;
        fences.pNext = const_cast<void *>(p.pNext);
        p.pNext = &fences;
#endif
        auto r = DEVICE(QueuePresentKHR)(queue, &p);
#ifdef VK_EXT_swapchain_maintenance1
        consume(fence);
#endif
        assert(result == r && !signals.count(done) && layouts[guest[i]] == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        return r;
    }
};
void expect(std::initializer_list<std::string> calls) {
    assert(dispatches == std::vector<std::string>(calls));
}

void passthrough_tests() {
    using Mode = umeshu_display::AdaptivePassthrough::Mode;
    umeshu_display::AdaptivePassthrough state;
    unsigned discards = 0;
    auto begin = [&](Mode mode = Mode::Adaptive) {
        return state.begin(mode, [&] { ++discards; });
    };
    auto observe = [&](uint32_t action, uint32_t dirty, bool measured = true) {
        assert(!begin());
        umeshu_display_decision plan{};
        plan.action = action;
        plan.dirty_tiles = dirty;
        plan.total_tiles = UINT32_MAX;
        state.observe(plan, measured);
    };
    auto seven = [&] {
        for (int i = 0; i < 7; ++i)
            observe(UMESHU_DISPLAY_ACTION_INCREMENTAL, 1);
    };

    seven();
    observe(UMESHU_DISPLAY_ACTION_SKIP, 0);
    seven();
    observe(UMESHU_DISPLAY_ACTION_SKIP, 1);
    seven();
    observe(UMESHU_DISPLAY_ACTION_INCREMENTAL, 0);
    seven();
    observe(UMESHU_DISPLAY_ACTION_FULL_FRAME, 0);
    seven();
    observe(UMESHU_DISPLAY_ACTION_FULL_FRAME, UINT32_MAX, false);
    seven();
    observe(UMESHU_DISPLAY_ACTION_INCREMENTAL, 1, false);
    seven();
    observe(UMESHU_DISPLAY_ACTION_INCREMENTAL, 1);
    assert(discards == 0);
    for (int i = 1; i <= 30; ++i) {
        assert(begin());
        assert(discards == (i == 30 ? 2u : 1u));
    }
    assert(!begin());
    seven();
    observe(UMESHU_DISPLAY_ACTION_FULL_FRAME, 1);
    assert(discards == 2);
    for (int i = 1; i <= 30; ++i) {
        assert(begin());
        assert(discards == (i == 30 ? 4u : 3u));
    }
    assert(!begin());
    seven();
    state.reset();
    seven();
    assert(!begin(Mode::Disabled));
    seven();
    for (int i = 0; i < 35; ++i) assert(begin(Mode::Forced));
    assert(discards == 5 && !begin());
    seven();
    assert(!begin());
    std::puts("PASS continuous change streak, interruptions, invalidation, reprobe and forced bypass");
}

void region_tests() {
    using umeshu_display::DamageRegions;
    DamageRegions regions;
    for (uint32_t i = 0; i < 8; ++i) regions.include({32 * i, 0, 8, 8});
    assert(regions.size() == 8);
    regions.include({240, 0, 8, 8});
    assert(regions.size() == 8);
    uint32_t area = 0;
    for (auto r : regions) area += r.width * r.height;
    assert(area == 10 * 64); // One 8x8 gap at the cheapest pair.
    regions = DamageRegions({0, 0, 8, 24});
    regions.include({0, 16, 24, 8});
    regions.include({0, 16, 24, 8});
    area = 0;
    for (auto r : regions) area += r.width * r.height;
    assert(regions.size() == 2 && area == 5 * 64);

    regions = DamageRegions({25, 33, 4, 1});
    auto r = regions.aligned(41, 39, 12, 16).bounds();
    assert(r.x == 24 && r.y == 32 && r.width == 17 && r.height == 7);
    r = regions.aligned(41, 39, 1, 0).bounds();
    assert(r.x == 24 && r.y == 32 && r.width == 8 && r.height == 7);
    regions.include({35, 34, 1, 1});
    assert(regions.aligned(41, 39, 12, 16).size() == 1);
    std::puts("PASS eight regions, minimum-area overflow, exact overlap, tile alignment and edge clipping");
}

void single_pass(uint32_t mode) {
    umeshu_display::VkDisplayCore core;
    VkPhysicalDeviceMemoryProperties memory{};
    VkPhysicalDeviceProperties props{};
    GetPhysicalDeviceMemoryProperties(gpu, &memory);
    GetPhysicalDeviceProperties(gpu, &props);
    assert(core.init(device, gdpa, memory, props.limits, 2));
    core.set_upscaler_mode(mode);
    assert(core.configure(1280, 48));
    auto input = make<VkImage>(), output = make<VkImage>();
    auto view = make<VkImageView>();
    views[view] = input;
    layouts[input] = VK_IMAGE_LAYOUT_GENERAL;
    auto layout = layouts[output] = VK_IMAGE_LAYOUT_UNDEFINED;
    expected_cmd = make<VkCommandBuffer>();
    auto record = [&] {
        dispatches.clear();
        indirect_groups.clear();
        assert(core.recordDiffAndUpscaleSinglePass(expected_cmd, input, view, output, {}, layout));
        assert(copies.back().width == 2560 && layouts[output] == layout);
    };
    pixels[input] = 1;
    record();
    assert(dispatches.size() == 2 && indirect_groups.empty());
    for (int color : {1, 2}) {
        pixels[input] = color;
        record();
        if (mode == UMESHU_DISPLAY_UPSCALER_FSR1)
            expect({"tile_diff", "tile_expand", "tile_finalize_indirect", "fsr1_easu*", "fsr1_rcas*"});
        else
            expect({"tile_diff", "tile_expand", "tile_finalize_indirect", "anime4k_fast_luma*", "anime4k_fast_upscale*"});
        assert(indirect_groups == std::vector<uint32_t>(2, color == 1 ? 0 : 9));
    }
    core.set_video_hint(true);
    auto before = bilinear_dispatches;
    record();
    expect({"fsr1_easu"});
    assert(bilinear_dispatches == before + 1);
    core.set_video_hint(false);
    record();
    assert(dispatches.size() == 2 && indirect_groups.empty());
    // CPU slot histories must restart after a GPU-only frame.
    core.reset_diff_state();
    core.record_tile_diff(expected_cmd, view);
    assert(core.plan_from_diff(true).action == UMESHU_DISPLAY_ACTION_FULL_FRAME);
    // Exercise measured CPU planning and real filter selection together.
    const umeshu_display_rect whole{0, 0, 1280, 48}, empty{};
    auto cpu_frame = [&](const umeshu_display_rect &dirty) {
        dispatches.clear();
        auto p = core.plan_from_dirty_rects(&dirty, 1);
        if (p.action != UMESHU_DISPLAY_ACTION_SKIP) {
            umeshu_display::DamageRegions border;
            core.record_update_prev_input(expected_cmd, input, VK_IMAGE_LAYOUT_GENERAL, p.input_damage);
            core.record_render_to_output(expected_cmd, output, {}, layout, p, core.plan_regions(true), border);
        }
        return p.action;
    };
    for (int i = 0; i < 2; ++i) {
        assert(cpu_frame(whole) == UMESHU_DISPLAY_ACTION_FULL_FRAME);
        assert(dispatches.size() == 2);
    }
    assert(cpu_frame(whole) == UMESHU_DISPLAY_ACTION_FULL_FRAME);
    expect({"fsr1_easu"});
    assert(bilinear_dispatches == before + 2);
    for (int i = 0; i < 5; ++i) assert(cpu_frame(empty) == UMESHU_DISPLAY_ACTION_SKIP);
    assert(cpu_frame(empty) == UMESHU_DISPLAY_ACTION_FULL_FRAME);
    assert(dispatches.size() == 2 && bilinear_dispatches == before + 2);
    assert(core.plan_output_rects(false, nullptr, 0) == 1);
    core.set_effects(true, UMESHU_DISPLAY_STYLE_LCD);
    assert(core.outputs_need_recreate() && core.configure(1280, 48) && !core.can_run_diff());
    record();
    assert(dispatches.size() == 4 && dispatches.front() == "dedither" && dispatches.back() == "display_style");
    assert(style_mode == UMESHU_DISPLAY_STYLE_LCD);
    record();
    assert(indirect_groups == std::vector<uint32_t>(4, 0));
    core.set_video_hint(true);
    record();
    expect({"dedither", "fsr1_easu", "display_style"});
    // Effects require an output even with a video hint. Removing them
    // permits forced passthrough before Android imports the next buffer.
    assert(!core.should_passthrough(1280, 48) && core.has_retained_input());
    core.set_effects(false, UMESHU_DISPLAY_STYLE_NONE);
    core.set_upscaler_mode(UMESHU_DISPLAY_UPSCALER_OFF);
    assert(core.should_passthrough(1280, 48) && !core.has_retained_input());
    core.set_video_hint(false);
    assert(!core.should_passthrough(1280, 48) && !core.can_run_diff());
    core.set_dedup_enabled(false);
    assert(core.should_passthrough(640, 48));
    core.set_damage_overlay(true);
    assert(!core.should_passthrough(640, 48));
    drop(expected_cmd);
    expected_cmd = {};
    DestroyImageView(device, view, nullptr);
    DestroyImage(device, input, nullptr);
    DestroyImage(device, output, nullptr);
}
} // namespace

int main() {
    start();
    passthrough_tests();
    region_tests();
    single_pass(UMESHU_DISPLAY_UPSCALER_FSR1);
    single_pass(UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST);
    std::puts("PASS single command buffer, sampled layouts, zero and sparse indirect dispatch, video hint");
    unsetenv("UMESHU_DISPLAY_CONFIG_FILE");
    unsetenv("UMESHU_DISPLAY_DEDUP");
    unsetenv("UMESHU_DISPLAY_DAMAGE_OVERLAY");
    setenv("UMESHU_DISPLAY_UPSCALER", "fsr1", 1);
    {
        Swap s(2);
        assert(!acquired && !presented);
        OK(s.frame(10));
        expect({"fsr1_easu", "fsr1_rcas"});
        assert(acquired == 1 && presented == 1 && copies.back().width == 128);
        OK(s.frame(10, true));
        expect({"tile_diff"});
        assert(acquired == 1 && presented == 1 && copies.empty());
        OK(s.frame(20));
        expect({"tile_diff", "tile_expand", "tile_finalize_indirect", "fsr1_easu*", "fsr1_rcas*"});
        assert(acquired == 2 && presented == 2 && empty_submits >= 3 && copies.front().width == 8);
#if defined(VK_KHR_present_wait) && defined(VK_KHR_present_id)
        OK(DEVICE(WaitForPresentKHR)(device, s.h, 2, UINT64_MAX));
        assert(waited_id == 1);
        OK(DEVICE(WaitForPresentKHR)(device, s.h, 3, UINT64_MAX));
        assert(waited_id == 3);
#endif
        for (int color = 21; color < 26; ++color) OK(s.frame(color));
        assert(copies.back().width == 48 && copies.back().height == 48);
    }
    std::puts("PASS virtual 1x images, 2x FSR1, full -> skip -> incremental, out-of-order WSI");
    {
        Swap s(2);
        OK(s.frame(1));
        // Two separate 24x24 filter footprints exceed the raw 40x8 strip.
        dirty_indices = {17, 21};
        OK(s.frame(2));
        assert(input_transitions == 2 && input_copies.size() == 1);
        const auto &strip = input_copies.front();
        assert(strip.srcOffset.x == 8 && strip.srcOffset.y == 16 &&
               strip.extent.width == 40 && strip.extent.height == 8);
        dirty_indices = {0, 47};
        OK(s.frame(3));
        assert(input_transitions == 2 && input_copies.size() == 2);
        std::set<std::pair<int, int>> offsets;
        for (auto &r : input_copies) {
            assert(r.extent.width == 16 && r.extent.height == 16);
            offsets.emplace(r.srcOffset.x, r.srcOffset.y);
        }
        assert(offsets.count({0, 0}) && offsets.count({48, 32}));
        dirty_indices.clear();
    }
    std::puts("PASS smaller input cover and one batched reference copy");
    for (auto fmt : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB}) {
        // WSI returns 2, 0, 2. The third frame owes both corners to image 2,
        // even though the planner's third round-robin slot is still fresh.
        Swap s(2, fmt);
        OK(s.frame(1));
        dirty_indices = {0};
        OK(s.frame(2));
        dirty_indices = {47};
        OK(s.frame(3));
        auto check_corners = [] {
            std::set<std::pair<int, int>> offsets;
            for (const auto &r : swap_copies) {
                assert(r.extent.width == 32 && r.extent.height == 32);
                offsets.emplace(r.dstOffset.x, r.dstOffset.y);
            }
            assert(swap_copies.size() == 2 && offsets.count({0, 0}) && offsets.count({96, 64}));
        };
        check_corners();
        dirty_indices = {0, 47};
        OK(s.frame(4));
        OK(s.frame(5));
        check_corners();
        dirty_indices.clear();
    }
    std::puts("PASS opposite corners across frames and in one bitmap, RGBA and staged BGRA sRGB");
    setenv("UMESHU_DISPLAY_UPSCALER", "anime4k_fast", 1);
    setenv("UMESHU_DISPLAY_DAMAGE_OVERLAY", "on", 1);
    {
        Swap s(2);
        assert(!(last.imageUsage & VK_IMAGE_USAGE_STORAGE_BIT));
        OK(s.frame(1));
        assert(copies.back().width == 128);
        OK(s.frame(2));
        expect({"tile_diff", "tile_expand", "tile_finalize_indirect", "anime4k_fast_luma*",
                "anime4k_fast_upscale*", "damage_overlay*"});
        OK(s.frame(2));
        assert(acquired == 2);
    }
    storage = true;
    max_extent = 100;
    {
        Swap s(1);
        assert(last.imageUsage & VK_IMAGE_USAGE_STORAGE_BIT);
        OK(s.frame(1));
        expect({"tile_expand", "tile_finalize_indirect", "damage_overlay"});
    }
    max_extent = 4096;
    for (auto fmt : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB}) {
        Swap s(2, fmt);
        OK(s.frame(1));
        OK(s.frame(1));
        assert(presented == 1);
        OK(s.frame(2));
    }
    for (bool direct : {false, true}) {
        storage = direct;
        Swap s(2);
        OK(s.frame(1));
        if (direct) assert(overlay_target == swaps[s.h][2]);
        dirty_indices = {0};
        OK(s.frame(2));
        dirty_indices = {47};
        OK(s.frame(3));
        // Slot 2 originally held full-frame borders. Even a tiny new
        // update must erase those borders across the entire image.
        assert(swap_copies.size() == 1 && swap_copies[0].extent.width == 128 &&
               swap_copies[0].extent.height == 96);
        dirty_indices = {47};
        OK(s.frame(4));
        OK(s.frame(5));
        // Slot 0 (frame 2) still owes the old top-left tint on reuse.
        assert(swap_copies.size() == 2);
        assert(std::any_of(swap_copies.begin(), swap_copies.end(), [](const auto &r) {
            return r.dstOffset.x == 0 && r.dstOffset.y == 0 && r.extent.width == 32 && r.extent.height == 32;
        }));
        dirty_indices.clear();
        OK(s.frame(5));
        expect({"tile_diff"});
    }
    std::puts("PASS staged and storage overlays erase old borders on out-of-order slot reuse");
    std::puts("PASS Anime4K Fast, staged and storage HUD, extent clamp, BGRA and sRGB");
    unsetenv("UMESHU_DISPLAY_DAMAGE_OVERLAY");
    fail_view = 5;
    { Swap s(0); OK(s.frame(42, true)); }
    fail_swap = true;
    { Swap s(0); OK(s.frame(42)); }
    unsetenv("UMESHU_DISPLAY_UPSCALER");
    {
        Swap s(1);
        OK(s.frame(0));
        // A color change alone marks just one of the mock's 48 tiles.
        // An interrupting static frame resets the streak before passthrough.
        for (int color = 1; color <= 7; ++color) {
            OK(s.frame(color));
            expect({"tile_diff"});
        }
        OK(s.frame(7));
        expect({"tile_diff"});
        assert(presented == 8 && copies.empty());

        // Eight consecutive changed frames (even 1 tile each) enter passthrough.
        for (int color = 8; color <= 15; ++color) {
            OK(s.frame(color));
            expect({"tile_diff"});
        }
        for (int i = 0; i < 30; ++i) {
            OK(s.frame(16));
            assert(dispatches.empty() && copies.size() == 1 && copies.front().width == 64);
        }
        OK(s.frame(16)); // Refresh both the reference and the swapchain image.
        assert(dispatches.empty() && copies.size() == 2 && copies.front().width == 64);
        OK(s.frame(16));
        expect({"tile_diff"});
        assert(copies.empty() && presented == 47);
        std::puts("PASS intermittent updates, sustained small-area animation, passthrough and static reprobe");
    }
    {
        Swap s(1);
        std::set<uint32_t> held;
        uint32_t index = 0;
        for (int i = 0; i < 3; ++i) {
            OK(DEVICE(AcquireNextImageKHR)(device, s.h, 0, {}, s.fence, &index));
            consume(s.fence);
            assert(held.insert(index).second);
        }
        assert(DEVICE(AcquireNextImageKHR)(device, s.h, 0, {}, s.fence, &index) == VK_NOT_READY);
        assert(DEVICE(AcquireNextImageKHR)(device, s.h, 1000, {}, s.fence, &index) == VK_TIMEOUT);
        assert(!acquired && !signals.count(s.fence));
    }
    {
        Swap s(1);
        acquire_result = VK_ERROR_OUT_OF_DATE_KHR;
        assert(s.frame(1) == VK_ERROR_OUT_OF_DATE_KHR);
        acquire_result = VK_SUCCESS;
    }
    {
        Swap s(1);
        OK(s.frame(3));
        OK(s.frame(3));
        assert(acquired == 1);
        acquire_result = VK_ERROR_OUT_OF_DATE_KHR;
        assert(s.frame(4) == VK_ERROR_OUT_OF_DATE_KHR);
        acquire_result = VK_SUCCESS;
    }
    {
        Swap a(1), b(1);
        VkSwapchainKHR handles[] = {a.h, b.h};
        uint32_t indices[2]{};
        VkResult results[2]{};
        auto batch = info<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
        batch.swapchainCount = 2;
        batch.pSwapchains = handles;
        batch.pImageIndices = indices;
        batch.pResults = results;
        batch.waitSemaphoreCount = 1;
        batch.pWaitSemaphores = &a.done;
        for (int pass = 0; pass < 2; ++pass) {
            for (uint32_t i = 0; i < 2; ++i) {
                OK(DEVICE(AcquireNextImageKHR)(device, handles[i], UINT64_MAX, a.available, {}, &indices[i]));
                consume(a.available);
                auto im = (i ? b : a).guest[indices[i]];
                layouts[im] = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                pixels[im] = i ? pass : 0;
                results[i] = VK_NOT_READY;
            }
            signal(a.done);
            reset_input_stats();
            OK(DEVICE(QueuePresentKHR)(queue, &batch));
            assert(!signals.count(a.done) && results[0] == VK_SUCCESS && results[1] == VK_SUCCESS);
        }
        assert(acquired == 3 && presented == 3);
        std::puts("PASS two swapchains, shared semaphore wait and independent skip");
    }
    setenv("UMESHU_DISPLAY_UPSCALER", "off", 1);
    setenv("UMESHU_DISPLAY_DEDUP", "0", 1);
    {
        Swap s(0);
        OK(s.frame(1));
        OK(s.frame(1, true));
        assert(presented == 2 && acquired == 2 && !empty_submits && dispatches.empty());
    }
    std::puts("PASS rollback, dedup-only, WSI errors and transparent passthrough");
    setenv("UMESHU_DISPLAY_DAMAGE_OVERLAY", "on", 1);
    for (bool direct : {false, true}) {
        storage = direct;
        Swap s(1);
        OK(s.frame(1)); // Image 2 carries a full overlay.
        OK(s.frame(1)); // Image 0 receives clean pixels.
        OK(s.frame(1)); // Image 2 must erase the previous overlay.
        expect({"tile_diff", "tile_expand", "tile_finalize_indirect", "damage_overlay*"});
        assert(indirect_groups == std::vector<uint32_t>{0});
        assert(swap_copies.size() == 1 && swap_copies.front().extent.width == 64 &&
               swap_copies.front().extent.height == 48);
        OK(s.frame(1));
        OK(s.frame(1)); // Image 0 is current and has no borders to erase.
        assert(presented == 5 && copies.empty() && indirect_groups == std::vector<uint32_t>{0});
        dirty_indices = {47};
        OK(s.frame(2)); // Image 2 now carries only the bottom-right border.
        dirty_indices.clear();
        for (int i = 0; i < 2; ++i) {
            OK(s.frame(2)); // Update image 0, then restore image 2.
            assert(indirect_groups == std::vector<uint32_t>{0} && input_copies.empty());
            assert(swap_copies.size() == 1);
            const auto &r = swap_copies.front();
            assert(r.dstOffset.x == 56 && r.dstOffset.y == 40 && r.extent.width == 8 && r.extent.height == 8);
        }
    }
    unsetenv("UMESHU_DISPLAY_DAMAGE_OVERLAY");
    std::puts("PASS static 1x overlay erasure without redrawing borders");
    {
        char path[] = "layer-config-XXXXXX";
        int fd = mkstemp(path);
        assert(fd >= 0);
        auto stream = fdopen(fd, "w");
        assert(stream);
        std::fputs("UMESHU_DISPLAY_UPSCALER=fsr1\ndedup=true\ndedither=1\nstyle=crt\n", stream);
        std::fclose(stream);
        setenv("UMESHU_DISPLAY_CONFIG_FILE", path, 1);
        Swap s(2);
        OK(s.frame(1));
        expect({"dedither", "fsr1_easu", "fsr1_rcas", "display_style"});
        assert(style_mode == UMESHU_DISPLAY_STYLE_CRT);
        OK(s.frame(2));
        expect({"tile_diff", "tile_expand", "tile_finalize_indirect", "dedither*", "fsr1_easu*",
                "fsr1_rcas*", "display_style*"});
        stream = std::fopen(path, "w");
        assert(stream);
        std::fputs("upscaler=anime4k_fast\ndamage_overlay=true\ndedither=1\nstyle=lcd\n", stream);
        std::fclose(stream);
        sleep(1);
        OK(s.frame(1));
        expect({"tile_expand", "tile_finalize_indirect", "dedither", "anime4k_fast_luma",
                "anime4k_fast_upscale", "display_style", "damage_overlay"});
        assert(style_mode == UMESHU_DISPLAY_STYLE_LCD);
        assert(!std::remove(path));
        unsetenv("UMESHU_DISPLAY_CONFIG_FILE");
        std::puts("PASS config file reload at acquisition");
    }
    for (const char *config : {"dedither=1\nstyle=warm_paper", "dedither=0\nstyle=lcd",
                               "dedither=1\nstyle=none", "dedither=0\nstyle=none", "dedither=2\nstyle=unknown"}) {
        char path[] = "native-effects-XXXXXX";
        auto stream = fdopen(mkstemp(path), "w");
        assert(stream);
        std::fputs(config, stream);
        std::fclose(stream);
        setenv("UMESHU_DISPLAY_CONFIG_FILE", path, 1);
        const bool dedither = std::strstr(config, "dedither=1");
        const uint32_t mode = std::strstr(config, "warm_paper") ? UMESHU_DISPLAY_STYLE_WARM_PAPER :
                              std::strstr(config, "lcd") ? UMESHU_DISPLAY_STYLE_LCD : 0;
        Swap s(dedither || mode ? 1 : 0);
        OK(s.frame(7));
        assert(style_mode == mode && bool(filtered_input) == dedither);
        if (dedither || mode) {
            dirty_indices = {0};
            OK(s.frame(8));
            assert(style_mode == mode && bool(filtered_input) == dedither);
            assert(indirect_groups.back() == (dedither ? 4u : 1u));
            dirty_indices.clear();
            OK(s.frame(8));
            assert(indirect_groups == std::vector<uint32_t>(unsigned(dedither) + bool(mode), 0));
            assert(input_copies.empty() && !input_transitions);
            const unsigned side = dedither ? 16 : 8;
            assert(swap_copies.size() == 1 && swap_copies.front().extent.width == side &&
                   swap_copies.front().extent.height == side);
        } else assert(dispatches.empty());
        assert(!std::remove(path));
        unsetenv("UMESHU_DISPLAY_CONFIG_FILE");
    }
    std::puts("PASS native-scale effects, style modes, disabled and invalid configuration");
    DEVICE(DestroyDevice)(device, nullptr);
    INSTANCE(DestroyInstance)(instance, nullptr);
    assert(live.empty() && children.empty() && !api.pfnGetDeviceProcAddr(device, "vkCreateImage"));
    std::puts("PASS teardown, zero live ICD resources");
}

#if 0
// BEGIN MOCK HEADER
// Minimal test-only API for hosts without the SDK. Omitted fields, enum
// values and opaque handles are private to the mock, never a Vulkan ABI.
#pragma once
#include <cstddef>
#include <cstdint>
#define VKAPI_ATTR
#define VKAPI_CALL
#define VK_NULL_HANDLE nullptr
#define VK_QUEUE_FAMILY_IGNORED UINT32_MAX
#define VK_WHOLE_SIZE UINT64_MAX
using VkDeviceSize = uint64_t;
using VkResult = int;
using VkFlags = uint32_t;
using VkStructureType = uint32_t;
using VkFormat = uint32_t;
using VkLayerFunction = uint32_t;
using VkImageLayout = uint32_t;
using VkDescriptorType = uint32_t;
using VkFilter = uint32_t;
using VkPipelineBindPoint = uint32_t;
using VkBool32 = uint32_t;
using VkAccessFlags = uint32_t;
using VkBufferUsageFlags = uint32_t;
using VkCommandPoolResetFlags = uint32_t;
using VkDependencyFlags = uint32_t;
using VkImageUsageFlags = uint32_t;
using VkMemoryMapFlags = uint32_t;
using VkMemoryPropertyFlags = uint32_t;
using VkPipelineStageFlags = uint32_t;
using VkShaderStageFlags = uint32_t;
constexpr VkResult VK_ERROR_SURFACE_LOST_KHR = -6, VK_ERROR_OUT_OF_DATE_KHR = -5, VK_ERROR_LAYER_NOT_PRESENT = -4,
    VK_ERROR_INITIALIZATION_FAILED = -3, VK_ERROR_OUT_OF_DEVICE_MEMORY = -2, VK_ERROR_OUT_OF_HOST_MEMORY = -1,
    VK_SUCCESS = 0, VK_NOT_READY = 1, VK_TIMEOUT = 2, VK_INCOMPLETE = 3, VK_SUBOPTIMAL_KHR = 4;
enum : uint32_t {
    VK_FALSE = 0, VK_TRUE = 1, VK_LAYER_LINK_INFO = 0, VK_LOADER_DATA_CALLBACK,
    VK_IMAGE_LAYOUT_UNDEFINED = 0, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    VK_IMAGE_USAGE_TRANSFER_DST_BIT = 1, VK_IMAGE_USAGE_TRANSFER_SRC_BIT = 2,
    VK_IMAGE_USAGE_STORAGE_BIT = 4, VK_IMAGE_USAGE_SAMPLED_BIT = 8, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT = 16,
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT = 1, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT = 2,
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT = 4, VK_QUEUE_GRAPHICS_BIT = 1, VK_QUEUE_COMPUTE_BIT = 2,
    VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR = 1, VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR = 2,
    LAYER_NEGOTIATE_INTERFACE_STRUCT, VK_API_VERSION_1_1 = 0x401000,
    VK_ACCESS_HOST_READ_BIT = 1, VK_ACCESS_INDIRECT_COMMAND_READ_BIT = 2, VK_ACCESS_MEMORY_READ_BIT = 4,
    VK_ACCESS_MEMORY_WRITE_BIT = 8, VK_ACCESS_SHADER_READ_BIT = 16, VK_ACCESS_SHADER_WRITE_BIT = 32,
    VK_ACCESS_TRANSFER_READ_BIT = 64, VK_ACCESS_TRANSFER_WRITE_BIT = 128, VK_BUFFER_USAGE_TRANSFER_DST_BIT = 4,
    VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT = 8,
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_COMMAND_BUFFER_LEVEL_PRIMARY, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
    VK_FILTER_NEAREST, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT,
    VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
    VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_PIPELINE_BIND_POINT_COMPUTE,
    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT = 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT = 2, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT = 4,
    VK_PIPELINE_STAGE_HOST_BIT = 8, VK_PIPELINE_STAGE_TRANSFER_BIT = 16,
    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT = 32, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT = 64, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLE_COUNT_1_BIT,
    VK_SHADER_STAGE_COMPUTE_BIT, VK_SHARING_MODE_CONCURRENT,
    VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR, VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
    VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
    VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
    VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
    VK_STRUCTURE_TYPE_DEVICE_GROUP_PRESENT_INFO_KHR, VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
    VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2, VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
    VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
    VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
    VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, VK_STRUCTURE_TYPE_MEMORY_BARRIER, VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
    VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
    VK_STRUCTURE_TYPE_PRESENT_REGIONS_KHR, VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
    VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, VK_STRUCTURE_TYPE_SUBMIT_INFO, VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
    VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET
};
#define HANDLE(T) using Vk##T = struct T##_T *
HANDLE(Instance); HANDLE(PhysicalDevice); HANDLE(Device); HANDLE(Queue); HANDLE(Fence); HANDLE(Semaphore);
HANDLE(SurfaceKHR); HANDLE(SwapchainKHR); HANDLE(Image); HANDLE(ImageView); HANDLE(Buffer); HANDLE(DeviceMemory);
HANDLE(CommandPool); HANDLE(CommandBuffer); HANDLE(Pipeline); HANDLE(PipelineLayout); HANDLE(PipelineCache);
HANDLE(DescriptorPool); HANDLE(DescriptorSet); HANDLE(DescriptorSetLayout); HANDLE(ShaderModule); HANDLE(Sampler);
#undef HANDLE
struct VkAllocationCallbacks;
struct VkBindSparseInfo;
struct VkBufferMemoryBarrier;
struct VkCopyDescriptorSet;
struct VkExtensionProperties { char extensionName[256]; uint32_t specVersion; };
struct VkLayerProperties { char layerName[256]; uint32_t specVersion, implementationVersion; char description[256]; };
struct VkPhysicalDeviceLimits { uint32_t maxImageDimension2D, maxStorageBufferRange; };
struct VkPhysicalDeviceProperties { VkPhysicalDeviceLimits limits; };
struct VkPhysicalDeviceMemoryProperties { uint32_t memoryTypeCount; struct { VkFlags propertyFlags; } memoryTypes[32]; };
struct VkQueueFamilyProperties { VkFlags queueFlags; };
struct VkExtent2D { uint32_t width, height; };
struct VkExtent3D { uint32_t width, height, depth; };
struct VkOffset3D { int32_t x, y, z; };
struct VkSurfaceCapabilitiesKHR { VkExtent2D maxImageExtent; VkFlags supportedUsageFlags; };
struct VkMemoryRequirements { VkDeviceSize size, alignment; uint32_t memoryTypeBits; };
struct VkDispatchIndirectCommand { uint32_t x, y, z; };
struct VkPushConstantRange { uint32_t stageFlags, offset, size; };
struct VkDescriptorPoolSize { uint32_t type, descriptorCount; };
struct VkDescriptorImageInfo { VkSampler sampler; VkImageView imageView; VkImageLayout imageLayout; };
struct VkDescriptorBufferInfo { VkBuffer buffer; VkDeviceSize offset, range; };
struct VkDescriptorSetLayoutBinding { uint32_t binding, descriptorType, descriptorCount, stageFlags; const VkSampler *samplers; };
struct VkImageSubresourceLayers { uint32_t aspectMask, mipLevel, baseArrayLayer, layerCount; };
struct VkImageSubresourceRange { uint32_t aspectMask, baseMipLevel, levelCount, baseArrayLayer, layerCount; };
struct VkImageCopy { VkImageSubresourceLayers srcSubresource, dstSubresource; VkOffset3D srcOffset, dstOffset; VkExtent3D extent; };
struct VkImageBlit { VkImageSubresourceLayers srcSubresource, dstSubresource; VkOffset3D srcOffsets[2], dstOffsets[2]; };
struct VkBaseInStructure { uint32_t sType; const VkBaseInStructure *pNext; };
#define MOCK(T, ...) struct Vk##T { uint32_t sType; const void *pNext; __VA_ARGS__ }
MOCK(InstanceCreateInfo, VkFlags flags;);
MOCK(DeviceQueueCreateInfo, uint32_t flags, queueFamilyIndex, queueCount;);
MOCK(DeviceQueueInfo2, uint32_t queueFamilyIndex, queueIndex;);
MOCK(DeviceCreateInfo, uint32_t queueCreateInfoCount; const VkDeviceQueueCreateInfo *pQueueCreateInfos;);
MOCK(SwapchainCreateInfoKHR, VkSurfaceKHR surface; uint32_t flags, minImageCount, imageFormat, imageArrayLayers, imageUsage,
     imageSharingMode, queueFamilyIndexCount, clipped; const uint32_t *pQueueFamilyIndices; VkExtent2D imageExtent; VkSwapchainKHR oldSwapchain;);
MOCK(AcquireNextImageInfoKHR, VkSwapchainKHR swapchain; uint64_t timeout; VkSemaphore semaphore; VkFence fence; uint32_t deviceMask;);
MOCK(PresentInfoKHR, uint32_t waitSemaphoreCount, swapchainCount; const VkSemaphore *pWaitSemaphores;
     const VkSwapchainKHR *pSwapchains; const uint32_t *pImageIndices; VkResult *pResults;);
struct VkPresentRegionKHR { uint32_t rectangleCount; };
MOCK(PresentRegionsKHR, uint32_t swapchainCount; const VkPresentRegionKHR *pRegions;);
MOCK(DeviceGroupPresentInfoKHR, uint32_t swapchainCount; const uint32_t *pDeviceMasks;);
MOCK(SubmitInfo, uint32_t waitSemaphoreCount, signalSemaphoreCount, commandBufferCount;
     const VkSemaphore *pWaitSemaphores, *pSignalSemaphores; const VkFlags *pWaitDstStageMask; const VkCommandBuffer *pCommandBuffers;);
MOCK(FenceCreateInfo, VkFlags flags;);
MOCK(SemaphoreCreateInfo, VkFlags flags;);
MOCK(CommandPoolCreateInfo, uint32_t queueFamilyIndex;);
MOCK(CommandBufferAllocateInfo, VkCommandPool commandPool; uint32_t level, commandBufferCount;);
MOCK(CommandBufferBeginInfo, VkFlags flags;);
MOCK(ImageCreateInfo, uint32_t flags, imageType, format, mipLevels, arrayLayers, samples, tiling, usage, sharingMode,
     queueFamilyIndexCount; const uint32_t *pQueueFamilyIndices; VkExtent3D extent;);
MOCK(ImageViewCreateInfo, VkImage image; uint32_t viewType, format; VkImageSubresourceRange subresourceRange;);
MOCK(ImageMemoryBarrier, uint32_t oldLayout, newLayout, srcAccessMask, dstAccessMask, srcQueueFamilyIndex, dstQueueFamilyIndex;
     VkImage image; VkImageSubresourceRange subresourceRange;);
MOCK(MemoryBarrier, uint32_t srcAccessMask, dstAccessMask;);
MOCK(MemoryAllocateInfo, VkDeviceSize allocationSize; uint32_t memoryTypeIndex;);
MOCK(BufferCreateInfo, VkDeviceSize size; VkFlags usage;);
MOCK(SamplerCreateInfo, uint32_t minFilter, magFilter, addressModeU, addressModeV, addressModeW;);
MOCK(DescriptorPoolCreateInfo, uint32_t poolSizeCount, maxSets; const VkDescriptorPoolSize *pPoolSizes;);
MOCK(DescriptorSetLayoutCreateInfo, uint32_t bindingCount; const VkDescriptorSetLayoutBinding *pBindings;);
MOCK(DescriptorSetAllocateInfo, VkDescriptorPool descriptorPool; uint32_t descriptorSetCount; const VkDescriptorSetLayout *pSetLayouts;);
MOCK(PipelineLayoutCreateInfo, uint32_t setLayoutCount, pushConstantRangeCount;
     const VkDescriptorSetLayout *pSetLayouts; const VkPushConstantRange *pPushConstantRanges;);
MOCK(WriteDescriptorSet, VkDescriptorSet dstSet; uint32_t dstBinding, descriptorType, descriptorCount;
     const VkDescriptorBufferInfo *pBufferInfo; const VkDescriptorImageInfo *pImageInfo;);
MOCK(ShaderModuleCreateInfo, size_t codeSize; const uint32_t *pCode;);
MOCK(ComputePipelineCreateInfo, VkPipelineLayout layout; struct { uint32_t sType, stage; VkShaderModule module; const char *pName; } stage;);
using PFN_vkVoidFunction = void (*)();
using PFN_vkGetInstanceProcAddr = PFN_vkVoidFunction (*)(VkInstance, const char *);
using PFN_vkGetDeviceProcAddr = PFN_vkVoidFunction (*)(VkDevice, const char *);
using PFN_GetPhysicalDeviceProcAddr = PFN_vkGetInstanceProcAddr;
using PFN_vkSetDeviceLoaderData = VkResult (*)(VkDevice, void *);
struct VkLayerInstanceLink { VkLayerInstanceLink *pNext; PFN_vkGetInstanceProcAddr pfnNextGetInstanceProcAddr;
                             PFN_GetPhysicalDeviceProcAddr pfnNextGetPhysicalDeviceProcAddr; };
struct VkLayerDeviceLink { VkLayerDeviceLink *pNext; PFN_vkGetInstanceProcAddr pfnNextGetInstanceProcAddr;
                           PFN_vkGetDeviceProcAddr pfnNextGetDeviceProcAddr; };
MOCK(LayerInstanceCreateInfo, VkLayerFunction function; union { VkLayerInstanceLink *pLayerInfo; } u;);
MOCK(LayerDeviceCreateInfo, VkLayerFunction function; union { VkLayerDeviceLink *pLayerInfo; PFN_vkSetDeviceLoaderData pfnSetDeviceLoaderData; } u;);
MOCK(NegotiateLayerInterface, uint32_t loaderLayerInterfaceVersion; PFN_vkGetInstanceProcAddr pfnGetInstanceProcAddr;
     PFN_vkGetDeviceProcAddr pfnGetDeviceProcAddr; PFN_GetPhysicalDeviceProcAddr pfnGetPhysicalDeviceProcAddr;);
#undef MOCK
extern "C" VkResult vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *);
#define FN(type, name, ...) using PFN_vk##name = type (*)(__VA_ARGS__)
FN(VkResult, AcquireNextImage2KHR, VkDevice, const VkAcquireNextImageInfoKHR*, uint32_t*);
FN(VkResult, AcquireNextImageKHR, VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t*);
FN(VkResult, AllocateCommandBuffers, VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*);
FN(VkResult, AllocateDescriptorSets, VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet*);
FN(VkResult, AllocateMemory, VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory*);
FN(VkResult, BeginCommandBuffer, VkCommandBuffer, const VkCommandBufferBeginInfo*);
FN(VkResult, BindBufferMemory, VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize);
FN(VkResult, BindImageMemory, VkDevice, VkImage, VkDeviceMemory, VkDeviceSize);
FN(void, CmdBindDescriptorSets, VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkDescriptorSet*, uint32_t, const uint32_t*);
FN(void, CmdBindPipeline, VkCommandBuffer, VkPipelineBindPoint, VkPipeline);
FN(void, CmdBlitImage, VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout, uint32_t, const VkImageBlit*, VkFilter);
FN(void, CmdCopyImage, VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout, uint32_t, const VkImageCopy*);
FN(void, CmdDispatch, VkCommandBuffer, uint32_t, uint32_t, uint32_t);
FN(void, CmdFillBuffer, VkCommandBuffer, VkBuffer, VkDeviceSize, VkDeviceSize, uint32_t);
FN(void, CmdDispatchIndirect, VkCommandBuffer, VkBuffer, VkDeviceSize);
FN(void, CmdPipelineBarrier, VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t, const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*);
FN(void, CmdPushConstants, VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t, const void*);
FN(VkResult, CreateBuffer, VkDevice, const VkBufferCreateInfo*, const VkAllocationCallbacks*, VkBuffer*);
FN(VkResult, CreateCommandPool, VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*, VkCommandPool*);
FN(VkResult, CreateComputePipelines, VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline*);
FN(VkResult, CreateDescriptorPool, VkDevice, const VkDescriptorPoolCreateInfo*, const VkAllocationCallbacks*, VkDescriptorPool*);
FN(VkResult, CreateDescriptorSetLayout, VkDevice, const VkDescriptorSetLayoutCreateInfo*, const VkAllocationCallbacks*, VkDescriptorSetLayout*);
FN(VkResult, CreateDevice, VkPhysicalDevice, const VkDeviceCreateInfo*, const VkAllocationCallbacks*, VkDevice*);
FN(VkResult, CreateFence, VkDevice, const VkFenceCreateInfo*, const VkAllocationCallbacks*, VkFence*);
FN(VkResult, CreateImage, VkDevice, const VkImageCreateInfo*, const VkAllocationCallbacks*, VkImage*);
FN(VkResult, CreateImageView, VkDevice, const VkImageViewCreateInfo*, const VkAllocationCallbacks*, VkImageView*);
FN(VkResult, CreateInstance, const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance*);
FN(VkResult, CreatePipelineLayout, VkDevice, const VkPipelineLayoutCreateInfo*, const VkAllocationCallbacks*, VkPipelineLayout*);
FN(VkResult, CreateSampler, VkDevice, const VkSamplerCreateInfo*, const VkAllocationCallbacks*, VkSampler*);
FN(VkResult, CreateSemaphore, VkDevice, const VkSemaphoreCreateInfo*, const VkAllocationCallbacks*, VkSemaphore*);
FN(VkResult, CreateShaderModule, VkDevice, const VkShaderModuleCreateInfo*, const VkAllocationCallbacks*, VkShaderModule*);
FN(VkResult, CreateSwapchainKHR, VkDevice, const VkSwapchainCreateInfoKHR*, const VkAllocationCallbacks*, VkSwapchainKHR*);
FN(void, DestroyBuffer, VkDevice, VkBuffer, const VkAllocationCallbacks*);
FN(void, DestroyCommandPool, VkDevice, VkCommandPool, const VkAllocationCallbacks*);
FN(void, DestroyDescriptorPool, VkDevice, VkDescriptorPool, const VkAllocationCallbacks*);
FN(void, DestroyDescriptorSetLayout, VkDevice, VkDescriptorSetLayout, const VkAllocationCallbacks*);
FN(void, DestroyDevice, VkDevice, const VkAllocationCallbacks*);
FN(void, DestroyFence, VkDevice, VkFence, const VkAllocationCallbacks*);
FN(void, DestroyImage, VkDevice, VkImage, const VkAllocationCallbacks*);
FN(void, DestroyImageView, VkDevice, VkImageView, const VkAllocationCallbacks*);
FN(void, DestroyInstance, VkInstance, const VkAllocationCallbacks*);
FN(void, DestroyPipeline, VkDevice, VkPipeline, const VkAllocationCallbacks*);
FN(void, DestroyPipelineLayout, VkDevice, VkPipelineLayout, const VkAllocationCallbacks*);
FN(void, DestroySampler, VkDevice, VkSampler, const VkAllocationCallbacks*);
FN(void, DestroySemaphore, VkDevice, VkSemaphore, const VkAllocationCallbacks*);
FN(void, DestroyShaderModule, VkDevice, VkShaderModule, const VkAllocationCallbacks*);
FN(void, DestroySwapchainKHR, VkDevice, VkSwapchainKHR, const VkAllocationCallbacks*);
FN(VkResult, DeviceWaitIdle, VkDevice);
FN(VkResult, EndCommandBuffer, VkCommandBuffer);
FN(VkResult, EnumerateDeviceExtensionProperties, VkPhysicalDevice, const char*, uint32_t*, VkExtensionProperties*);
FN(VkResult, EnumerateInstanceExtensionProperties, const char*, uint32_t*, VkExtensionProperties*);
FN(VkResult, EnumerateInstanceLayerProperties, uint32_t*, VkLayerProperties*);
FN(void, FreeMemory, VkDevice, VkDeviceMemory, const VkAllocationCallbacks*);
FN(void, GetBufferMemoryRequirements, VkDevice, VkBuffer, VkMemoryRequirements*);
FN(void, GetDeviceQueue, VkDevice, uint32_t, uint32_t, VkQueue*);
FN(void, GetDeviceQueue2, VkDevice, const VkDeviceQueueInfo2*, VkQueue*);
FN(void, GetImageMemoryRequirements, VkDevice, VkImage, VkMemoryRequirements*);
FN(void, GetPhysicalDeviceMemoryProperties, VkPhysicalDevice, VkPhysicalDeviceMemoryProperties*);
FN(void, GetPhysicalDeviceProperties, VkPhysicalDevice, VkPhysicalDeviceProperties*);
FN(void, GetPhysicalDeviceQueueFamilyProperties, VkPhysicalDevice, uint32_t*, VkQueueFamilyProperties*);
FN(VkResult, GetPhysicalDeviceSurfaceCapabilitiesKHR, VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR*);
FN(VkResult, GetSwapchainImagesKHR, VkDevice, VkSwapchainKHR, uint32_t*, VkImage*);
FN(VkResult, MapMemory, VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void**);
FN(VkResult, QueueBindSparse, VkQueue, uint32_t, const VkBindSparseInfo*, VkFence);
FN(VkResult, QueuePresentKHR, VkQueue, const VkPresentInfoKHR*);
FN(VkResult, QueueSubmit, VkQueue, uint32_t, const VkSubmitInfo*, VkFence);
FN(VkResult, QueueWaitIdle, VkQueue);
FN(VkResult, ResetCommandPool, VkDevice, VkCommandPool, VkCommandPoolResetFlags);
FN(VkResult, ResetFences, VkDevice, uint32_t, const VkFence*);
FN(void, UnmapMemory, VkDevice, VkDeviceMemory);
FN(void, UpdateDescriptorSets, VkDevice, uint32_t, const VkWriteDescriptorSet*, uint32_t, const VkCopyDescriptorSet*);
FN(VkResult, WaitForFences, VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t);
#undef FN
// END MOCK HEADER
#endif
