#include "umeshu_vk_display_core.hpp"
#include "all_display_shaders_spv.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <utility>
#include <vector>

namespace umeshu_display {
namespace {

constexpr uint32_t kTile = UMESHU_DISPLAY_TILE_SIZE;
constexpr VkFormat kRgba = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto kCompute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
constexpr auto kGeneral = VK_IMAGE_LAYOUT_GENERAL;
constexpr auto kSampled = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr auto kTransfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
using Rect = umeshu_display_rect;
using Decision = umeshu_display_decision;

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

uint32_t groups(uint32_t size) { return size / kTile + (size % kTile != 0); }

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

void require(bool ok, const char *operation) {
    if (!ok) throw std::runtime_error(operation);
}

void check(VkResult result, const char *operation) {
    require(result == VK_SUCCESS, operation);
}

#ifdef UMESHU_HAS_RUST_DISPLAY
struct DamageTracker {
    UmeshuDisplayDamageTracker *handle;
    explicit DamageTracker(uint32_t count) : handle(umeshu_display_damage_tracker_new(count)) {
        require(handle, "create damage tracker");
    }
    ~DamageTracker() { umeshu_display_damage_tracker_free(handle); }
    void invalidate() { umeshu_display_damage_tracker_invalidate(handle); }
    void set_dedup(bool enabled) { umeshu_display_damage_tracker_set_dedup(handle, enabled); }
    void configure(uint32_t w, uint32_t h, uint32_t mode, bool dedup, uint32_t &ow, uint32_t &oh) {
        require(umeshu_display_damage_tracker_reconfigure(handle, w, h, mode, dedup) &&
                umeshu_display_damage_tracker_output_size(handle, &ow, &oh), "configure damage tracker");
    }
    size_t rects(bool copies, Rect *out, size_t capacity) const {
        return umeshu_display_plan_output_damage_rects(handle, copies, out, capacity);
    }
    uint32_t effective() const { return umeshu_display_effective_upscaler(handle); }
    void video_hint(bool active) { umeshu_display_set_video_hint(handle, active); }
    Decision plan(const DiffHeader &d, const uint32_t *bits, size_t words) {
        Decision result{};
        if (!bits) {
            require(umeshu_display_damage_tracker_plan_full(handle, &result), "plan full refresh");
            return result;
        }
        if (d.dirty_tile_count) {
            require(umeshu_display_damage_tracker_plan_bitmap(handle, bits, words, &result), "plan tile bitmap");
            return result;
        }
        require(umeshu_display_damage_tracker_plan_frame(handle, d.dirty_tile_count, d.bbox_min_tx,
                d.bbox_min_ty, d.bbox_max_tx, d.bbox_max_ty, &result), "plan frame");
        return result;
    }
    umeshu_display_stats stats() const {
        umeshu_display_stats result{};
        umeshu_display_damage_tracker_get_stats(handle, &result);
        return result;
    }
};
#else
// Mirrors OutputPoolDamageTracker in crates/umeshu-display/src/damage.rs.
struct DamageTracker {
    uint32_t w = 0, h = 0, mode = 0, next = 0;
    bool valid = false, dedup = true;
    struct Slot { Rect debt{}; bool fresh = true; };
    std::vector<Slot> slots;
    explicit DamageTracker(uint32_t count) : slots(count) {}
    umeshu_display_stats counters{};
    Decision last{};
    size_t rects(bool copies, Rect *out, size_t capacity) const {
        const Rect &r = copies ? last.output_copy_rect : last.output_damage_rect;
        if (!r.width || !r.height) return 0;
        if (out && capacity) *out = r;
        return 1;
    }

    void invalidate() {
        last = {};
        valid = false;
        high = low = 0;
        std::fill(slots.begin(), slots.end(), Slot{});
    }
    void set_dedup(bool enabled) { dedup = enabled; }
    umeshu_display_stats stats() const { return counters; }
    void configure(uint32_t width, uint32_t height, uint32_t filter, bool enabled,
                   uint32_t &ow, uint32_t &oh) {
        const bool changed = w != width || h != height || mode != filter;
        w = width;
        h = height;
        mode = filter;
        if (changed) { invalidate(); bypass = eligible() && video; }
        dedup = enabled;
        ow = mode ? 2 * w : w;
        oh = mode ? 2 * h : h;
    }
    bool bypass = false, video = false;
    uint32_t high = 0, low = 0;
    bool eligible() const { return mode && (w >= 1280 || h >= 720); }
    uint32_t effective() const { return bypass ? UMESHU_DISPLAY_UPSCALER_BILINEAR : mode; }
    void video_hint(bool active) {
        if (active == video && (active || !bypass)) return;
        video = active;
        if (bypass != (eligible() && video)) invalidate();
        bypass = eligible() && video;
        high = low = 0;
    }
    // The standalone C++ build exposes a bounding box. Count the same expanded
    // bitmap as tile_expand, without treating clean space inside that box as dirty.
    bool full_dispatch(const Decision &p, const uint32_t *bits) const {
        const uint64_t limit = uint64_t(p.total_tiles) * 65 / 100;
        if (!bits || p.dirty_tiles > limit) return true;
        if (!p.dirty_tiles || !p.expand_radius_tiles) return false;
        const uint32_t cols = groups(w), rows = groups(h);
        const auto &r = p.expanded_input_damage;
        uint32_t active = 0;
        for (uint32_t y = r.y / kTile; y < groups(r.y + r.height); ++y) {
            for (uint32_t x = r.x / kTile; x < groups(r.x + r.width); ++x) {
                bool found = false;
                for (auto j = y ? y - 1 : 0; !found && j < std::min(y + 2, rows); ++j)
                    for (auto i = x ? x - 1 : 0; !found && i < std::min(x + 2, cols); ++i) {
                        const auto index = j * cols + i;
                        found = (bits[index / 32] >> (index % 32)) & 1;
                    }
                if (found && ++active > limit) return true;
            }
        }
        return false;
    }
    Decision plan(const DiffHeader &d, const uint32_t *bits, size_t) {
        Decision p{};
        p.output_slot = next;
        const uint32_t scale = p.scale_factor = mode ? 2 : 1;
        p.expand_radius_tiles = mode ? 1 : 0;
        p.dirty_tiles = counters.last_dirty_tiles = d.dirty_tile_count;
        p.total_tiles = counters.last_total_tiles = groups(w) * groups(h);
        if (!bits) high = low = 0;
        else if (eligible()) {
            const auto pct = uint64_t(p.dirty_tiles) * 100;
            const auto total = uint64_t(p.total_tiles);
            high = !bypass && pct >= total * 80 ? high + 1 : 0;
            low = bypass && pct <= total * 35 ? low + 1 : 0;
            if (high == 3 || low == 6) {
                bypass = !bypass;
                high = low = 0;
                invalidate();
            }
        }
        if (valid && !p.dirty_tiles && dedup) {
            ++counters.deduplicated_frames;
            p.action = UMESHU_DISPLAY_ACTION_SKIP;
            last = p;
            return p;
        }
        auto &slot = slots[next];
        next = (next + 1) % slots.size();
        const Rect input{0, 0, w, h}, output{0, 0, w * scale, h * scale};
        if (!valid || (!p.dirty_tiles && !mode)) {
            valid = true;
            p.input_damage = p.expanded_input_damage = input;
            p.output_copy_rect = p.output_damage_rect = output;
            p.action = UMESHU_DISPLAY_ACTION_FULL_FRAME;
        } else {
            if (p.dirty_tiles) {
                const uint32_t x = std::min(d.bbox_min_tx, groups(w)) * kTile;
                const uint32_t y = std::min(d.bbox_min_ty, groups(h)) * kTile;
                const uint32_t right = std::min(w, (std::min(d.bbox_max_tx, groups(w)) + 1) * kTile);
                const uint32_t bottom = std::min(h, (std::min(d.bbox_max_ty, groups(h)) + 1) * kTile);
                p.input_damage = p.dirty_tiles >= p.total_tiles || right <= x || bottom <= y
                    ? input : Rect{x, y, right - x, bottom - y};
            }
            const Rect r = p.expanded_input_damage = expand(p.input_damage, p.expand_radius_tiles * kTile, w, h);
            const bool full = full_dispatch(p, bits);
            p.action = full ? UMESHU_DISPLAY_ACTION_FULL_FRAME : UMESHU_DISPLAY_ACTION_INCREMENTAL;
            Rect damage{r.x * scale, r.y * scale, r.width * scale, r.height * scale};
            for (auto &s : slots) s.debt = unite(s.debt, damage);
            p.output_copy_rect = slot.fresh ? output : slot.debt;
            p.output_damage_rect = slot.fresh ? output : damage;
        }
        slot = {{}, false};
        if (p.action == UMESHU_DISPLAY_ACTION_FULL_FRAME) ++counters.full_frames;
        else ++counters.incremental_frames;
        last = p;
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
    X(CreateImage) X(DestroyImage) \
    X(GetImageMemoryRequirements) X(BindImageMemory) X(CreateImageView) X(DestroyImageView) \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(AllocateMemory) X(FreeMemory) X(MapMemory) X(UnmapMemory) X(CreateSampler) X(DestroySampler) \
    X(CreateDescriptorPool) X(DestroyDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) \
    X(DestroyPipelineLayout) X(CreateShaderModule) X(DestroyShaderModule) X(CreateComputePipelines) \
    X(DestroyPipeline) X(CmdPipelineBarrier) \
    X(CmdCopyImage) X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) \
    X(CmdDispatch) X(CmdDispatchIndirect)

struct DeviceFunctions {
#define DECLARE(name) PFN_vk##name name = nullptr;
    DEVICE_FUNCTIONS(DECLARE)
    DECLARE(CmdFillBuffer)
#ifdef VK_VERSION_1_0
    DECLARE(CmdCopyBufferToImage)
#endif
#undef DECLARE
};

struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
};
struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    VkDeviceSize size = 0;
    void *mapped = nullptr;
};
struct Binding {
    VkImageView view{};
    VkBuffer buffer{};
    VkImageLayout layout = kGeneral;
    Binding() = default;
    Binding(VkImageView v) : view(v) {}
    Binding(const Image &i) : view(i.view), layout(i.layout) {}
    Binding(const Buffer &b) : buffer(b.buffer) {}
    bool operator==(const Binding &o) const { return view == o.view && buffer == o.buffer && layout == o.layout; }
};
constexpr uint32_t kMaxCachedSets = 4;
struct Pipeline {
    VkDescriptorSetLayout set_layout{};
    VkDescriptorSet sets[kMaxCachedSets]{};
    std::array<Binding, 5> cached_bindings[kMaxCachedSets]{};
    bool cached_valid[kMaxCachedSets]{};
    uint32_t set_count = 1, next_slot = 0;
    VkPipelineLayout layout{};
    VkPipeline pipeline{};
    std::array<VkDescriptorType, 5> types{};
    uint32_t count = 0, push_size = 0;
};

} // namespace

struct VkDisplayCore::Impl {
    explicit Impl(uint32_t slots) : tracker(slots) {}
    DamageTracker tracker;
    uint32_t upscaler_mode_ = UMESHU_DISPLAY_UPSCALER_OFF;
    bool damage_overlay_ = false, dedup_enabled_ = true;
    bool prev_input_valid_ = false, force_full = true, outputs_dirty = true;
    uint32_t width = 0, height = 0, out_w = 0, out_h = 0, tiles_x = 0, tiles_y = 0;

    VkDevice device{};
    DeviceFunctions vk;
    VkPhysicalDeviceMemoryProperties memory_properties{};
    VkPhysicalDeviceLimits limits{};
    VkSampler sampler{};
    VkDescriptorPool descriptors{};
    Pipeline diff, expand_tiles, finalize, easu, rcas, luma, anime, overlay;

    Image prev_input_image_, intermediate_image_, retained_upscaled_image_;
    Buffer diff_state_buf_, active_tiles_buf_, indirect_cmd_buf_;
    Rect last_overlay{};

    ~Impl();
    void init(PFN_vkGetDeviceProcAddr gdpa);
    void create_pipelines();
    void create_pipeline(Pipeline &, const uint32_t *, size_t, std::initializer_list<VkDescriptorType>,
                         uint32_t, uint32_t set_count = 1);
    void clear_descriptor_cache();
    void destroy(Image &);
    void destroy(Buffer &);
    void free_outputs();
    void free_inputs();
    bool allocate(VkDeviceMemory &, VkDeviceSize, uint32_t, VkMemoryPropertyFlags, const void * = nullptr);
    void create_image(Image &, uint32_t, uint32_t, VkFormat, VkImageUsageFlags);
    void create_buffer(Buffer &, VkDeviceSize, bool host = false, VkBufferUsageFlags extra = 0);
    void rebuild(uint32_t, uint32_t, bool resized);

    void barrier(VkCommandBuffer, VkPipelineStageFlags, VkAccessFlags, VkPipelineStageFlags, VkAccessFlags);
    void transition(VkCommandBuffer, Image &, VkImageLayout);
    void tile_diff(VkCommandBuffer, VkImageView, bool host_read);
    void copy(VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout, Rect);
    void dispatch(VkCommandBuffer, Pipeline &, std::initializer_list<Binding>, const void *,
                  uint32_t, uint32_t);
    template<class Copy>
    void update_input(VkCommandBuffer cmd, Copy copy_region) {
        auto &prev = prev_input_image_;
        transition(cmd, prev, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        copy_region(prev);
        transition(cmd, prev, kSampled);
        prev_input_valid_ = true;
        // Off without an overlay presents the original and has no render pass.
        if (!upscaler_mode_ && !damage_overlay_) force_full = false;
    }
    void upscale(VkCommandBuffer, const Decision &);
    void invalidate(bool discard) {
        tracker.invalidate();
        force_full = true;
        clear_descriptor_cache();
        if (discard) prev_input_valid_ = false;
    }
};

VkDisplayCore::VkDisplayCore() = default;
VkDisplayCore::~VkDisplayCore() = default;

bool VkDisplayCore::init(VkDevice device, PFN_vkGetDeviceProcAddr gdpa,
                         const VkPhysicalDeviceMemoryProperties &mem_props,
                         const VkPhysicalDeviceLimits &limits, uint32_t pool_slots) {
    if (impl_ || !device || !gdpa || pool_slots < 2 || pool_slots > 8) return false;
    try {
        auto state = std::make_unique<Impl>(pool_slots);
        state->device = device;
        state->memory_properties = mem_props;
        state->limits = limits;
        state->init(gdpa);
        impl_ = std::move(state);
        return true;
    } catch (const std::exception &) {
        return false;
    }
}

void VkDisplayCore::destroy() { impl_.reset(); }

void VkDisplayCore::Impl::init(PFN_vkGetDeviceProcAddr gdpa) {
#define LOAD(name) vk.name = reinterpret_cast<PFN_vk##name>(gdpa(device, "vk" #name)); \
    require(vk.name, "vk" #name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
#undef DEVICE_FUNCTIONS
    vk.CmdFillBuffer = reinterpret_cast<PFN_vkCmdFillBuffer>(gdpa(device, "vkCmdFillBuffer"));
#ifdef VK_VERSION_1_0
    // Image-only clients can run without the staging upload entry point.
    vk.CmdCopyBufferToImage = reinterpret_cast<PFN_vkCmdCopyBufferToImage>(gdpa(device, "vkCmdCopyBufferToImage"));
#endif
    auto sc = info<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sc.magFilter = sc.minFilter = VK_FILTER_NEAREST;
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check(vk.CreateSampler(device, &sc, nullptr, &sampler), "sampler");
    create_pipelines();
}

void VkDisplayCore::Impl::create_pipelines() {
    constexpr auto sample = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    constexpr auto store = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    constexpr auto ssbo = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    VkDescriptorPoolSize sizes[] = {{sample, 13}, {store, 8}, {ssbo, 24}};
    auto pool = info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool.poolSizeCount = 3;
    pool.pPoolSizes = sizes;
    pool.maxSets = 14;
    check(vk.CreateDescriptorPool(device, &pool, nullptr, &descriptors), "descriptor pool");
#define SHADER(name) umeshu_display_shaders::kShader_##name##_spv, umeshu_display_shaders::kShader_##name##_spv_bytes
    create_pipeline(diff, SHADER(tile_diff), {sample, sample, ssbo}, sizeof(DiffPush), kMaxCachedSets);
    create_pipeline(expand_tiles, SHADER(tile_expand), {ssbo, ssbo}, sizeof(ExpandPush));
    create_pipeline(finalize, SHADER(tile_finalize_indirect), {ssbo, ssbo}, 0);
    create_pipeline(easu, SHADER(fsr1_easu), {sample, store, ssbo, ssbo}, sizeof(ScalePush));
    create_pipeline(rcas, SHADER(fsr1_rcas), {sample, store, ssbo, ssbo}, sizeof(RcasPush));
    create_pipeline(luma, SHADER(anime4k_fast_luma), {sample, store, ssbo, ssbo}, sizeof(LumaPush));
    create_pipeline(anime, SHADER(anime4k_fast_upscale), {sample, sample, store, ssbo, ssbo}, sizeof(ScalePush));
    create_pipeline(overlay, SHADER(damage_overlay), {store, ssbo, ssbo}, sizeof(OverlayPush), kMaxCachedSets);
#undef SHADER
}

void VkDisplayCore::Impl::clear_descriptor_cache() {
    for (auto *p : {&diff, &expand_tiles, &finalize, &easu, &rcas, &luma, &anime, &overlay}) {
        for (uint32_t i = 0; i < kMaxCachedSets; ++i) p->cached_valid[i] = false;
        p->next_slot = 0;
    }
}

void VkDisplayCore::Impl::create_pipeline(Pipeline &p, const uint32_t *code, size_t bytes,
        std::initializer_list<VkDescriptorType> types, uint32_t push_size, uint32_t set_count) {
    require(set_count >= 1 && set_count <= kMaxCachedSets, "descriptor set count");
    p.set_count = set_count;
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
    for (uint32_t i = 0; i < set_count; ++i)
        check(vk.AllocateDescriptorSets(device, &alloc, &p.sets[i]), "descriptor allocation");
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

void VkDisplayCore::Impl::destroy(Image &i) {
    if (i.view) vk.DestroyImageView(device, i.view, nullptr);
    if (i.image) vk.DestroyImage(device, i.image, nullptr);
    if (i.memory) vk.FreeMemory(device, i.memory, nullptr);
    i = {};
}

void VkDisplayCore::Impl::destroy(Buffer &b) {
    if (b.mapped) vk.UnmapMemory(device, b.memory);
    if (b.buffer) vk.DestroyBuffer(device, b.buffer, nullptr);
    if (b.memory) vk.FreeMemory(device, b.memory, nullptr);
    b = {};
}

void VkDisplayCore::Impl::free_inputs() {
    clear_descriptor_cache();
    destroy(prev_input_image_);
    destroy(diff_state_buf_);
    destroy(active_tiles_buf_);
    destroy(indirect_cmd_buf_);
    prev_input_valid_ = false;
}

void VkDisplayCore::Impl::free_outputs() {
    clear_descriptor_cache();
    destroy(intermediate_image_);
    destroy(retained_upscaled_image_);
    last_overlay = {};
}

VkDisplayCore::Impl::~Impl() {
    if (descriptors) vk.DestroyDescriptorPool(device, descriptors, nullptr);
    for (auto *p : {&diff, &expand_tiles, &finalize, &easu, &rcas, &luma, &anime, &overlay}) {
        if (p->pipeline) vk.DestroyPipeline(device, p->pipeline, nullptr);
        if (p->layout) vk.DestroyPipelineLayout(device, p->layout, nullptr);
        if (p->set_layout) vk.DestroyDescriptorSetLayout(device, p->set_layout, nullptr);
    }
    free_outputs();
    free_inputs();
    if (sampler) vk.DestroySampler(device, sampler, nullptr);
}

bool VkDisplayCore::Impl::allocate(VkDeviceMemory &memory, VkDeviceSize size, uint32_t bits,
                                   VkMemoryPropertyFlags flags, const void *chain) {
    auto alloc = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    alloc.pNext = chain;
    alloc.allocationSize = size;
    for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (memory_properties.memoryTypes[i].propertyFlags & flags) == flags) {
            alloc.memoryTypeIndex = i;
            VkDeviceMemory result{};
            if (vk.AllocateMemory(device, &alloc, nullptr, &result) != VK_SUCCESS) return false;
            memory = result;
            return true;
        }
    }
    return false;
}

bool VkDisplayCore::allocate_memory(VkDeviceMemory &memory, VkDeviceSize size, uint32_t bits,
                                    VkMemoryPropertyFlags flags, const void *chain) const {
    return impl_ && impl_->allocate(memory, size, bits, flags, chain);
}

void VkDisplayCore::Impl::create_image(Image &i, uint32_t w, uint32_t h, VkFormat format,
                                       VkImageUsageFlags usage) {
    auto ci = info<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {w, h, 1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    check(vk.CreateImage(device, &ci, nullptr, &i.image), "vkCreateImage");
    VkMemoryRequirements req{};
    vk.GetImageMemoryRequirements(device, i.image, &req);
    require(allocate(i.memory, req.size, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
            "allocate image memory");
    check(vk.BindImageMemory(device, i.image, i.memory, 0), "vkBindImageMemory");
    auto view = info<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = i.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check(vk.CreateImageView(device, &view, nullptr, &i.view), "vkCreateImageView");
}

void VkDisplayCore::Impl::create_buffer(Buffer &b, VkDeviceSize size, bool host, VkBufferUsageFlags extra) {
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
    require(allocate(b.memory, req.size, req.memoryTypeBits, flags), "allocate buffer memory");
    check(vk.BindBufferMemory(device, b.buffer, b.memory, 0), "vkBindBufferMemory");
    if (host) check(vk.MapMemory(device, b.memory, 0, size, 0, &b.mapped), "vkMapMemory");
}

void VkDisplayCore::Impl::rebuild(uint32_t w, uint32_t h, bool resized) {
    require(w && h && w <= limits.maxImageDimension2D && h <= limits.maxImageDimension2D &&
            groups(w) <= 65535 && groups(h) <= 65535, "invalid input dimensions");
    tracker.configure(w, h, upscaler_mode_, dedup_enabled_, out_w, out_h);
    require(out_w <= limits.maxImageDimension2D && out_h <= limits.maxImageDimension2D, "output too large");
    free_outputs();
    invalidate(resized);
    if (resized) {
        free_inputs();
        width = w;
        height = h;
        tiles_x = groups(width);
        tiles_y = groups(height);
        const uint64_t total = uint64_t(tiles_x) * tiles_y;
        create_image(prev_input_image_, w, h, kRgba, VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        create_buffer(diff_state_buf_, sizeof(DiffHeader) + ((total + 31) / 32) * 4, true, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        create_buffer(active_tiles_buf_, total * 4);
        create_buffer(indirect_cmd_buf_, sizeof(VkDispatchIndirectCommand), false, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    }
    if (upscaler_mode_ || damage_overlay_) {
        constexpr auto intermediate = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (upscaler_mode_ == UMESHU_DISPLAY_UPSCALER_FSR1)
            create_image(intermediate_image_, out_w, out_h, kRgba, intermediate);
        else if (upscaler_mode_ == UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST)
            create_image(intermediate_image_, w, h, VK_FORMAT_R16G16B16A16_SFLOAT, intermediate);
        create_image(retained_upscaled_image_, out_w, out_h, kRgba, VK_IMAGE_USAGE_STORAGE_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    }
}

bool VkDisplayCore::configure(uint32_t w, uint32_t h, bool *out_resized, bool *out_outputs_rebuilt) {
    if (!impl_) return false;
    const bool resized = w != width() || h != height();
    const bool rebuild = resized || outputs_need_recreate();
    try {
        if (rebuild) impl_->rebuild(w, h, resized);
    } catch (const std::exception &) {
        // A partial allocation must never be reused on the next attempt.
        impl_->free_outputs();
        impl_->free_inputs();
        impl_->width = impl_->height = impl_->out_w = impl_->out_h = 0;
        impl_->outputs_dirty = true;
        impl_->invalidate(true);
        return false;
    }
    clear_outputs_dirty();
    if (out_resized) *out_resized = resized;
    if (out_outputs_rebuilt) *out_outputs_rebuilt = rebuild;
    return true;
}

bool VkDisplayCore::has_retained_input() const {
    return impl_ && impl_->prev_input_valid_;
}

bool VkDisplayCore::can_run_diff() const { return has_retained_input() && !impl_->force_full; }
bool VkDisplayCore::outputs_need_recreate() const { return impl_ && impl_->outputs_dirty; }
void VkDisplayCore::clear_outputs_dirty() { if (impl_) impl_->outputs_dirty = false; }
bool VkDisplayCore::needs_output_pool() const { return upscaler_mode() || damage_overlay(); }
uint32_t VkDisplayCore::upscaler_mode() const { return impl_ ? impl_->upscaler_mode_ : UMESHU_DISPLAY_UPSCALER_OFF; }
bool VkDisplayCore::damage_overlay() const { return impl_ && impl_->damage_overlay_; }
uint32_t VkDisplayCore::width() const { return impl_ ? impl_->width : 0; }
uint32_t VkDisplayCore::height() const { return impl_ ? impl_->height : 0; }
uint32_t VkDisplayCore::out_width() const { return impl_ ? impl_->out_w : 0; }
uint32_t VkDisplayCore::out_height() const { return impl_ ? impl_->out_h : 0; }

umeshu_display_stats VkDisplayCore::stats() const {
    return impl_ ? impl_->tracker.stats() : umeshu_display_stats{};
}

size_t VkDisplayCore::plan_output_rects(bool slot_copy, Rect *out, size_t capacity) const {
    return impl_ ? impl_->tracker.rects(slot_copy, out, capacity) : 0;
}

void VkDisplayCore::invalidate(bool discard_input) {
    if (impl_) impl_->invalidate(discard_input);
}

void VkDisplayCore::set_upscaler_mode(uint32_t mode) {
    if (impl_ && mode <= UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST && impl_->upscaler_mode_ != mode) {
        impl_->upscaler_mode_ = mode;
        impl_->outputs_dirty = true;
        invalidate();
    }
}

void VkDisplayCore::set_damage_overlay(bool enabled) {
    if (impl_ && impl_->damage_overlay_ != enabled) {
        impl_->damage_overlay_ = enabled;
        impl_->outputs_dirty = true;
        invalidate();
    }
}

void VkDisplayCore::set_video_hint(bool active) {
    if (!impl_) return;
    const auto before = impl_->tracker.effective();
    impl_->tracker.video_hint(active);
    if (impl_->tracker.effective() != before) invalidate();
}

void VkDisplayCore::set_dedup_enabled(bool enabled) {
    if (impl_ && impl_->dedup_enabled_ != enabled) {
        impl_->dedup_enabled_ = enabled;
        impl_->tracker.set_dedup(enabled);
    }
}

void VkDisplayCore::Impl::barrier(VkCommandBuffer cmd, VkPipelineStageFlags src, VkAccessFlags before,
                                  VkPipelineStageFlags dst, VkAccessFlags after) {
    auto b = info<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    b.srcAccessMask = before;
    b.dstAccessMask = after;
    vk.CmdPipelineBarrier(cmd, src, dst, 0, 1, &b, 0, nullptr, 0, nullptr);
}

namespace {
struct AccessScope { VkPipelineStageFlags stage; VkAccessFlags access; };
AccessScope image_scope(VkImageLayout layout) {
    switch (layout) {
    case VK_IMAGE_LAYOUT_UNDEFINED: return {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0};
    case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR: return {VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0};
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return {kTransfer, VK_ACCESS_TRANSFER_READ_BIT};
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return {kTransfer, VK_ACCESS_TRANSFER_WRITE_BIT};
    case kSampled: return {kCompute, VK_ACCESS_SHADER_READ_BIT};
    case kGeneral: return {kCompute, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    default:
        // External outputs are acquired and made available by the caller.
        return {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0};
    }
}
} // namespace

void VkDisplayCore::Impl::transition(VkCommandBuffer cmd, Image &i, VkImageLayout layout) {
    const auto before = image_scope(i.layout), after = image_scope(layout);
    auto b = info<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    b.srcAccessMask = before.access;
    b.dstAccessMask = after.access;
    b.oldLayout = i.layout;
    b.newLayout = layout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = i.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vk.CmdPipelineBarrier(cmd, before.stage, after.stage,
                          0, 0, nullptr, 0, nullptr, 1, &b);
    i.layout = layout;
}

void VkDisplayCore::Impl::copy(VkCommandBuffer cmd, VkImage src, VkImageLayout src_layout,
                                VkImage dst, VkImageLayout dst_layout, Rect r) {
    if (!r.width || !r.height) return;
    VkImageCopy region{};
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.srcOffset = region.dstOffset = {int32_t(r.x), int32_t(r.y), 0};
    region.extent = {r.width, r.height, 1};
    vk.CmdCopyImage(cmd, src, src_layout, dst, dst_layout, 1, &region);
}

void VkDisplayCore::Impl::dispatch(VkCommandBuffer cmd, Pipeline &p,
                                   std::initializer_list<Binding> resources, const void *push,
                                   uint32_t x, uint32_t y) {
    require(resources.size() == p.count, "descriptor count");
    std::array<Binding, 5> requested{};
    uint32_t n = 0;
    for (const auto &r : resources) requested[n++] = r;

    uint32_t chosen = UINT32_MAX;
    bool hit = false;
    for (uint32_t slot = 0; slot < p.set_count; ++slot) {
        if (!p.cached_valid[slot]) {
            if (chosen == UINT32_MAX) chosen = slot;
            continue;
        }
        bool match = true;
        for (uint32_t i = 0; i < n; ++i) {
            if (!(p.cached_bindings[slot][i] == requested[i])) {
                match = false;
                break;
            }
        }
        if (match) {
            chosen = slot;
            hit = true;
            break;
        }
    }

    if (!hit) {
        if (chosen == UINT32_MAX) {
            chosen = p.next_slot;
            p.next_slot = (p.next_slot + 1) % p.set_count;
        }
        VkWriteDescriptorSet writes[5]{};
        VkDescriptorImageInfo images[5]{};
        VkDescriptorBufferInfo buffers[5]{};
        for (uint32_t i = 0; i < n; ++i) {
            const auto &r = requested[i];
            auto &write = writes[i];
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = p.sets[chosen];
            write.dstBinding = i;
            write.descriptorType = p.types[i];
            write.descriptorCount = 1;
            if (r.buffer) {
                buffers[i] = {r.buffer, 0, VK_WHOLE_SIZE};
                write.pBufferInfo = &buffers[i];
            } else {
                images[i].imageView = r.view;
                images[i].imageLayout = r.layout;
                if (p.types[i] == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) images[i].sampler = sampler;
                write.pImageInfo = &images[i];
            }
        }
        vk.UpdateDescriptorSets(device, n, writes, 0, nullptr);
        p.cached_bindings[chosen] = requested;
        p.cached_valid[chosen] = true;
    }

    vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
    vk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &p.sets[chosen], 0, nullptr);
    if (p.push_size) vk.CmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, p.push_size, push);
    if (x) vk.CmdDispatch(cmd, x, y, 1);
    else vk.CmdDispatchIndirect(cmd, indirect_cmd_buf_.buffer, 0);
}

void VkDisplayCore::reset_diff_state() {
    const DiffHeader header{0, UINT32_MAX, UINT32_MAX, 0, 0, 0, {}};
    const auto &state = impl_->diff_state_buf_;
    std::memset(state.mapped, 0, state.size);
    std::memcpy(state.mapped, &header, sizeof(header));
}

void VkDisplayCore::record_tile_diff(VkCommandBuffer cmd, VkImageView current_view) {
    impl_->tile_diff(cmd, current_view, true);
}

void VkDisplayCore::Impl::tile_diff(VkCommandBuffer cmd, VkImageView current_view, bool host_read) {
    const DiffPush pc{width, height, tiles_x, tiles_y};
    dispatch(cmd, diff, {current_view, prev_input_image_, diff_state_buf_}, &pc, tiles_x, tiles_y);
    barrier(cmd, kCompute, VK_ACCESS_SHADER_WRITE_BIT,
            host_read ? (kCompute | VK_PIPELINE_STAGE_HOST_BIT) : kCompute,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                (host_read ? VkAccessFlags(VK_ACCESS_HOST_READ_BIT) : VkAccessFlags(0)));
}

bool VkDisplayCore::recordDiffAndUpscaleSinglePass(VkCommandBuffer cmd, VkImage current,
        VkImageView current_view, VkImage output, VkImageView output_view, VkImageLayout &output_layout) {
    if (!impl_ || !impl_->vk.CmdFillBuffer || !cmd || !current || !current_view || !output || !upscaler_mode() ||
        !width() || outputs_need_recreate() || (damage_overlay() && !output_view)) return false;
    auto &s = *impl_;
    // A GPU-only plan cannot assign CPU slot debt. The next CPU plan must
    // refresh all slots, while successive GPU frames keep the retained canvas.
    s.tracker.invalidate();
    const bool diff = can_run_diff();
    const auto &state = s.diff_state_buf_;
    // Three disjoint fills initialize both bbox minima to UINT_MAX and clear
    // all counters and bitmap words without a host mapping or readback.
    s.vk.CmdFillBuffer(cmd, state.buffer, 0, 4, 0);
    s.vk.CmdFillBuffer(cmd, state.buffer, 4, 8, UINT32_MAX);
    s.vk.CmdFillBuffer(cmd, state.buffer, 12, state.size - 12, 0);
    s.barrier(cmd, kTransfer, VK_ACCESS_TRANSFER_WRITE_BIT, kCompute,
              VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    if (diff) s.tile_diff(cmd, current_view, false);
    Decision p{};
    p.action = diff ? UMESHU_DISPLAY_ACTION_INCREMENTAL : UMESHU_DISPLAY_ACTION_FULL_FRAME;
    p.scale_factor = 2;
    p.expand_radius_tiles = 1;
    p.input_damage = {0, 0, width(), height()};
    p.output_copy_rect = {0, 0, out_width(), out_height()};
    record_update_prev_input(cmd, current, kGeneral, p.input_damage);
    Rect border{};
    record_render_to_output(cmd, current, kGeneral, output, output_view, output_layout, p, border, false);
    return true;
}

Decision VkDisplayCore::plan_from_diff(bool ran_diff) {
    auto &s = *impl_;
    DiffHeader header{s.tiles_x * s.tiles_y, 0, 0, s.tiles_x - 1, s.tiles_y - 1, 0, {}};
    if (ran_diff) std::memcpy(&header, s.diff_state_buf_.mapped, sizeof(header));
    const auto *bits = static_cast<const uint32_t *>(s.diff_state_buf_.mapped) + sizeof(header) / 4;
    return s.tracker.plan(header, ran_diff ? bits : nullptr, (s.diff_state_buf_.size - sizeof(header)) / 4);
}

Decision VkDisplayCore::plan_from_dirty_rects(const Rect *rects, uint32_t rect_count) {
    auto &s = *impl_;
    reset_diff_state();
    auto &state = s.diff_state_buf_;
    DiffHeader header{};
    std::memcpy(&header, state.mapped, sizeof(header));
    auto *bitmap = reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(state.mapped) + sizeof(header));
    const bool implicit_full = !can_run_diff() || !rect_count || !rects;
    if (implicit_full) {
        // Full dispatch uses force_all, so no per-tile stores are necessary.
        header = {s.tiles_x * s.tiles_y, 0, 0, s.tiles_x - 1, s.tiles_y - 1, 0, {}};
    } else {
        for (uint32_t i = 0; i < rect_count; ++i) {
            const auto &r = rects[i];
            if (!r.width || !r.height || r.x >= s.width || r.y >= s.height) continue;
            const auto left = r.x / kTile, top = r.y / kTile;
            const auto right = groups(r.x + std::min(r.width, s.width - r.x));
            const auto bottom = groups(r.y + std::min(r.height, s.height - r.y));
            header.bbox_min_tx = std::min(header.bbox_min_tx, left);
            header.bbox_min_ty = std::min(header.bbox_min_ty, top);
            header.bbox_max_tx = std::max(header.bbox_max_tx, right - 1);
            header.bbox_max_ty = std::max(header.bbox_max_ty, bottom - 1);
            for (auto y = top; y < bottom; ++y) {
                for (auto x = left; x < right; ++x) {
                    const uint32_t index = y * s.tiles_x + x, bit = 1u << (index % 32);
                    auto &word = bitmap[index / 32];
                    if (!(word & bit)) ++header.dirty_tile_count;
                    word |= bit;
                }
            }
        }
    }
    std::memcpy(state.mapped, &header, sizeof(header));
    return s.tracker.plan(header, implicit_full ? nullptr : bitmap, (state.size - sizeof(header)) / 4);
}

void VkDisplayCore::record_upload_prev_input(VkCommandBuffer cmd, VkBuffer staging_buf,
        VkDeviceSize staging_offset, uint32_t buffer_row_length, const Rect &rect) {
#ifdef VK_VERSION_1_0
    if (!rect.width || !rect.height) return;
    auto &s = *impl_;
    require(s.vk.CmdCopyBufferToImage, "vkCmdCopyBufferToImage");
    VkBufferImageCopy region{};
    region.bufferOffset = staging_offset;
    region.bufferRowLength = buffer_row_length;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageOffset = {int32_t(rect.x), int32_t(rect.y), 0};
    region.imageExtent = {rect.width, rect.height, 1};
    s.update_input(cmd, [&](const Image &prev) {
        s.vk.CmdCopyBufferToImage(cmd, staging_buf, prev.image, prev.layout, 1, &region);
    });
#else
    (void)cmd; (void)staging_buf; (void)staging_offset; (void)buffer_row_length; (void)rect;
    throw std::runtime_error("Vulkan upload unavailable");
#endif
}

void VkDisplayCore::record_update_prev_input(VkCommandBuffer cmd, VkImage current_img,
                                             VkImageLayout current_layout, const Rect &rect) {
    if (!rect.width || !rect.height) return;
    auto &s = *impl_;
    s.update_input(cmd, [&](const Image &prev) {
        s.copy(cmd, current_img, current_layout, prev.image, prev.layout, rect);
    });
}

void VkDisplayCore::record_copy_retained_input(VkCommandBuffer cmd, VkImage dst_img, VkImageLayout dst_layout) {
    auto &prev = impl_->prev_input_image_;
    impl_->transition(cmd, prev, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    impl_->copy(cmd, prev.image, prev.layout, dst_img, dst_layout, {0, 0, width(), height()});
    impl_->transition(cmd, prev, kSampled);
    impl_->force_full = false;
}

void VkDisplayCore::Impl::upscale(VkCommandBuffer cmd, const Decision &p) {
    const uint32_t full = p.action == UMESHU_DISPLAY_ACTION_FULL_FRAME;
    if (!full || damage_overlay_) {
        const ExpandPush pc{tiles_x, tiles_y, p.expand_radius_tiles, full};
        dispatch(cmd, expand_tiles, {diff_state_buf_, active_tiles_buf_}, &pc, groups(tiles_x), groups(tiles_y));
        barrier(cmd, kCompute, VK_ACCESS_SHADER_WRITE_BIT, kCompute, VK_ACCESS_SHADER_READ_BIT);
        dispatch(cmd, finalize, {diff_state_buf_, indirect_cmd_buf_}, nullptr, 1, 1);
        barrier(cmd, kCompute, VK_ACCESS_SHADER_WRITE_BIT, kCompute | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
    }

    if (!upscaler_mode_) return;

    auto &canvas = retained_upscaled_image_;
    auto &mid = intermediate_image_;
    transition(cmd, canvas, kGeneral);
    const uint32_t x = full ? tiles_x : 0;
    const ScalePush scale{width, height, out_w, out_h, full, tiles_x};
    if (tracker.effective() == UMESHU_DISPLAY_UPSCALER_BILINEAR) {
        auto linear = scale;
        linear.full_frame |= 2u;
        dispatch(cmd, easu, {prev_input_image_, canvas, active_tiles_buf_, diff_state_buf_}, &linear, x, tiles_y);
        transition(cmd, canvas, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        return;
    }
    transition(cmd, mid, kGeneral);
    const auto first = {Binding(prev_input_image_), Binding(mid), Binding(active_tiles_buf_), Binding(diff_state_buf_)};
    if (upscaler_mode_ == UMESHU_DISPLAY_UPSCALER_FSR1) {
        dispatch(cmd, easu, first, &scale, x, tiles_y);
        transition(cmd, mid, kSampled);
        const RcasPush sharpen{out_w, out_h, full, tiles_x, 0.2f, 0};
        dispatch(cmd, rcas, {mid, canvas, active_tiles_buf_, diff_state_buf_}, &sharpen, x, tiles_y);
    } else {
        const LumaPush gradient{width, height, full, tiles_x, {}};
        dispatch(cmd, luma, first, &gradient, x, tiles_y);
        transition(cmd, mid, kSampled);
        dispatch(cmd, anime, {prev_input_image_, mid, canvas, active_tiles_buf_, diff_state_buf_}, &scale, x, tiles_y);
    }
    transition(cmd, canvas, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
}

void VkDisplayCore::record_render_to_output(VkCommandBuffer cmd, VkImage current_img,
        VkImageLayout current_layout, VkImage output_img, VkImageView output_view, VkImageLayout &output_layout,
        Decision &decision, Rect &slot_overlay_rect, bool is_retained_reprocess) {
    auto &s = *impl_;
    auto &canvas = s.retained_upscaled_image_;
    if (!upscaler_mode()) {
        auto &prev = s.prev_input_image_;
        s.transition(cmd, canvas, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const bool retained = is_retained_reprocess || !current_img;
        if (retained) s.transition(cmd, prev, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        s.copy(cmd, retained ? prev.image : current_img, retained ? prev.layout : current_layout,
               canvas.image, canvas.layout, decision.input_damage);
        if (retained) s.transition(cmd, prev, kSampled);
        s.transition(cmd, canvas, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }
    s.upscale(cmd, decision);

    Image dst{output_img, {}, output_view, output_layout};
    if (dst.layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
        s.transition(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    // Restore the old borders in this slot, even outside this frame's damage.
    s.copy(cmd, canvas.image, canvas.layout, dst.image, dst.layout,
           unite(decision.output_copy_rect, slot_overlay_rect));
    slot_overlay_rect = {};
    if (damage_overlay()) {
        const uint32_t full = decision.action == UMESHU_DISPLAY_ACTION_FULL_FRAME;
        s.transition(cmd, dst, kGeneral);
        const OverlayPush pc{s.out_w, s.out_h, decision.scale_factor, full, s.tiles_x,
                             full ? 0xB000BFFFu : 0xB0FFFF00u};
        s.dispatch(cmd, s.overlay, {dst, s.active_tiles_buf_, s.diff_state_buf_}, &pc,
                   full ? s.tiles_x : 0, s.tiles_y);
        const Rect r = expand(decision.input_damage, decision.expand_radius_tiles * kTile, width(), height());
        const auto scale = decision.scale_factor;
        slot_overlay_rect = full ? Rect{0, 0, s.out_w, s.out_h}
                                 : Rect{r.x * scale, r.y * scale, r.width * scale, r.height * scale};
        decision.output_damage_rect = unite(decision.output_damage_rect, unite(s.last_overlay, slot_overlay_rect));
        s.last_overlay = slot_overlay_rect;
    }
    output_layout = dst.layout;
    s.force_full = false;
}

} // namespace umeshu_display
