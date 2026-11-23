#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#include "vk_producer.h"
#include "umeshu_stage0_tiles.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define INSTANCE_FUNCTIONS(X) \
    X(DestroyInstance) X(CreateAndroidSurfaceKHR) X(DestroySurfaceKHR) \
    X(EnumeratePhysicalDevices) X(GetPhysicalDeviceQueueFamilyProperties) \
    X(GetPhysicalDeviceSurfaceSupportKHR) X(GetPhysicalDeviceSurfaceFormatsKHR) \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR) X(GetPhysicalDeviceMemoryProperties) \
    X(CreateDevice) X(GetDeviceProcAddr)

#define DEVICE_FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(DeviceWaitIdle) \
    X(CreateSwapchainKHR) X(DestroySwapchainKHR) X(GetSwapchainImagesKHR) \
    X(AcquireNextImageKHR) X(QueuePresentKHR) X(CreateBuffer) X(DestroyBuffer) \
    X(GetBufferMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(BindBufferMemory) \
    X(MapMemory) X(UnmapMemory) X(FlushMappedMemoryRanges) X(CreateCommandPool) \
    X(DestroyCommandPool) X(AllocateCommandBuffers) X(ResetCommandBuffer) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdPipelineBarrier) \
    X(CmdCopyBufferToImage) X(CreateFence) X(DestroyFence) X(WaitForFences) \
    X(ResetFences) X(CreateSemaphore) X(DestroySemaphore) X(QueueSubmit)

struct swapchain {
    VkSwapchainKHR handle;
    VkExtent2D extent;
    VkFormat format;
    uint32_t count;
    VkImage *images;
    VkSemaphore *present_ready; /* Reacquiring that image permits semaphore reuse. */
    VkSemaphore acquired;
    VkFence submitted;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkBuffer staging;
    VkDeviceMemory memory;
    uint32_t *pixels;
    VkBool32 coherent;
};

struct vk_producer {
    void *library;
    ANativeWindow *window;
    VkExtent2D requested;
    VkInstance instance;
    VkSurfaceKHR surface;
    VkPhysicalDevice physical;
    VkDevice device;
    uint32_t family;
    VkQueue queue;
    struct swapchain chain;
#define DECLARE(name) PFN_vk##name name;
    INSTANCE_FUNCTIONS(DECLARE)
    DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE
};

static int vk_error(VkResult result) {
    switch (result) {
    case VK_SUCCESS: return 0;
    case VK_TIMEOUT: return -ETIMEDOUT;
    case VK_ERROR_OUT_OF_DATE_KHR: case VK_INCOMPLETE: return -EAGAIN;
    case VK_ERROR_SURFACE_LOST_KHR: case VK_ERROR_DEVICE_LOST: return -ENODEV;
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return -EBUSY;
    case VK_ERROR_OUT_OF_HOST_MEMORY: case VK_ERROR_OUT_OF_DEVICE_MEMORY: return -ENOMEM;
    case VK_ERROR_EXTENSION_NOT_PRESENT: case VK_ERROR_FORMAT_NOT_SUPPORTED:
    case VK_ERROR_INCOMPATIBLE_DRIVER: return -ENOTSUP;
    default: return -EIO;
    }
}

static int open_instance(struct vk_producer *p, const char *path) {
    p->library = dlopen(path && path[0] ? path : "libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!p->library) return -ENOENT;
    PFN_vkGetInstanceProcAddr proc = (PFN_vkGetInstanceProcAddr)dlsym(p->library, "vkGetInstanceProcAddr");
    if (!proc) return -ENOTSUP;
    PFN_vkEnumerateInstanceVersion enum_ver =
        (PFN_vkEnumerateInstanceVersion)proc(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)proc(VK_NULL_HANDLE, "vkCreateInstance");
    if (!create) return -ENOTSUP;
    uint32_t api = VK_API_VERSION_1_0;
    if (enum_ver) {
        VkResult ver_rc = enum_ver(&api);
        if (ver_rc != VK_SUCCESS) return vk_error(ver_rc);
    }
    if (api > VK_API_VERSION_1_2) api = VK_API_VERSION_1_2;
    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Umeshu Stage 0",
        .apiVersion = api,
    };
    const char *extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
        .enabledExtensionCount = 2, .ppEnabledExtensionNames = extensions,
    };
    VkResult result = create(&info, NULL, &p->instance);
    if (result != VK_SUCCESS) return vk_error(result);
#define LOAD(name) p->name = (PFN_vk##name)proc(p->instance, "vk" #name); if (!p->name) return -ENOTSUP;
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    VkAndroidSurfaceCreateInfoKHR surface = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, .window = p->window,
    };
    return vk_error(p->CreateAndroidSurfaceKHR(p->instance, &surface, NULL, &p->surface));
}

static int open_device(struct vk_producer *p, VkPhysicalDevice physical) {
    uint32_t count = 0;
    p->GetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    if (!count) return -ENOTSUP;
    VkQueueFamilyProperties *families = calloc(count, sizeof(*families));
    if (!families) return -ENOMEM;
    p->GetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    VkResult result = VK_SUCCESS;
    for (; family < count; ++family) {
        VkBool32 present = VK_FALSE;
        result = p->GetPhysicalDeviceSurfaceSupportKHR(physical, family, p->surface, &present);
        if (result != VK_SUCCESS) break;
        if (present && families[family].queueCount && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) break;
    }
    free(families);
    if (result != VK_SUCCESS) return vk_error(result);
    if (family == count) return -ENOTSUP;
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority,
    };
    const char *extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = &extension,
    };
    result = p->CreateDevice(physical, &info, NULL, &p->device);
    if (result != VK_SUCCESS) return vk_error(result);
#define LOAD(name) p->name = (PFN_vk##name)p->GetDeviceProcAddr(p->device, "vk" #name); if (!p->name) return -ENOTSUP;
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    p->family = family;
    p->physical = physical;
    p->GetDeviceQueue(p->device, family, 0, &p->queue);
    return 0;
}

static int choose_format(struct vk_producer *p, VkSurfaceFormatKHR *out) {
    uint32_t count = 0;
    VkResult result = p->GetPhysicalDeviceSurfaceFormatsKHR(p->physical, p->surface, &count, NULL);
    if (result != VK_SUCCESS) return vk_error(result);
    if (!count) return -ENOTSUP;
    VkSurfaceFormatKHR *formats = calloc(count, sizeof(*formats));
    if (!formats) return -ENOMEM;
    result = p->GetPhysicalDeviceSurfaceFormatsKHR(p->physical, p->surface, &count, formats);
    int status = vk_error(result);
    if (!status) {
        const VkFormat preferred[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB,
                                      VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB};
        status = -ENOTSUP;
        for (size_t i = 0; status && i < sizeof(preferred) / sizeof(preferred[0]); ++i) {
            for (uint32_t j = 0; j < count; ++j) {
                if (formats[j].format == preferred[i] || formats[j].format == VK_FORMAT_UNDEFINED) {
                    *out = formats[j];
                    out->format = preferred[i];
                    status = 0;
                    break;
                }
            }
        }
    }
    free(formats);
    return status;
}

static void close_chain(struct vk_producer *p) {
    struct swapchain *s = &p->chain;
    if (s->handle) p->DeviceWaitIdle(p->device);
    if (s->pool) p->DestroyCommandPool(p->device, s->pool, NULL);
    if (s->submitted) p->DestroyFence(p->device, s->submitted, NULL);
    if (s->acquired) p->DestroySemaphore(p->device, s->acquired, NULL);
    if (s->present_ready) {
        for (uint32_t i = 0; i < s->count; ++i) {
            if (s->present_ready[i]) p->DestroySemaphore(p->device, s->present_ready[i], NULL);
        }
    }
    free(s->present_ready);
    free(s->images);
    if (s->pixels) p->UnmapMemory(p->device, s->memory);
    if (s->staging) p->DestroyBuffer(p->device, s->staging, NULL);
    if (s->memory) p->FreeMemory(p->device, s->memory, NULL);
    if (s->handle) p->DestroySwapchainKHR(p->device, s->handle, NULL);
    memset(s, 0, sizeof(*s));
}

static int create_staging(struct vk_producer *p) {
    struct swapchain *s = &p->chain;
    uint64_t pixels = (uint64_t)s->extent.width * s->extent.height;
    if (pixels > SIZE_MAX / sizeof(uint32_t)) return -EOVERFLOW;
    VkBufferCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = pixels * sizeof(uint32_t),
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VkResult result = p->CreateBuffer(p->device, &info, NULL, &s->staging);
    if (result != VK_SUCCESS) return vk_error(result);
    VkMemoryRequirements req;
    VkPhysicalDeviceMemoryProperties props;
    p->GetBufferMemoryRequirements(p->device, s->staging, &req);
    p->GetPhysicalDeviceMemoryProperties(p->physical, &props);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
        VkMemoryPropertyFlags flags = props.memoryTypes[i].propertyFlags;
        if ((req.memoryTypeBits & (1u << i)) && (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            type = i;
            s->coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
            if (s->coherent) break;
        }
    }
    if (type == UINT32_MAX) return -ENOTSUP;
    VkMemoryAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type,
    };
    result = p->AllocateMemory(p->device, &alloc, NULL, &s->memory);
    if (result != VK_SUCCESS) return vk_error(result);
    result = p->BindBufferMemory(p->device, s->staging, s->memory, 0);
    if (result != VK_SUCCESS) return vk_error(result);
    void *mapping = NULL;
    result = p->MapMemory(p->device, s->memory, 0, VK_WHOLE_SIZE, 0, &mapping);
    if (result == VK_SUCCESS) s->pixels = mapping;
    return vk_error(result);
}

static int create_commands(struct vk_producer *p) {
    struct swapchain *s = &p->chain;
    VkResult result = p->GetSwapchainImagesKHR(p->device, s->handle, &s->count, NULL);
    if (result != VK_SUCCESS) return vk_error(result);
    if (!s->count) return -EIO;
    s->images = calloc(s->count, sizeof(*s->images));
    s->present_ready = calloc(s->count, sizeof(*s->present_ready));
    if (!s->images || !s->present_ready) return -ENOMEM;
    result = p->GetSwapchainImagesKHR(p->device, s->handle, &s->count, s->images);
    if (result != VK_SUCCESS) return vk_error(result);
    VkSemaphoreCreateInfo sem = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < s->count; ++i) {
        result = p->CreateSemaphore(p->device, &sem, NULL, &s->present_ready[i]);
        if (result != VK_SUCCESS) return vk_error(result);
    }
    result = p->CreateSemaphore(p->device, &sem, NULL, &s->acquired);
    if (result != VK_SUCCESS) return vk_error(result);
    VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    result = p->CreateFence(p->device, &fence, NULL, &s->submitted);
    if (result != VK_SUCCESS) return vk_error(result);
    VkCommandPoolCreateInfo pool = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = p->family,
    };
    result = p->CreateCommandPool(p->device, &pool, NULL, &s->pool);
    if (result != VK_SUCCESS) return vk_error(result);
    VkCommandBufferAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = s->pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    return vk_error(p->AllocateCommandBuffers(p->device, &alloc, &s->cmd));
}

static uint32_t clamp_extent(uint32_t value, uint32_t low, uint32_t high) {
    return value < low ? low : (value > high ? high : value);
}

static int open_chain(struct vk_producer *p) {
    struct swapchain *s = &p->chain;
    VkSurfaceCapabilitiesKHR caps;
    VkResult result = p->GetPhysicalDeviceSurfaceCapabilitiesKHR(p->physical, p->surface, &caps);
    if (result != VK_SUCCESS) return vk_error(result);
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) || !caps.supportedCompositeAlpha) return -ENOTSUP;
    VkSurfaceFormatKHR format;
    int status = choose_format(p, &format);
    if (status) return status;
    s->format = format.format;
    s->extent = caps.currentExtent;
    if (s->extent.width == UINT32_MAX) {
        s->extent.width = clamp_extent(p->requested.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        s->extent.height = clamp_extent(p->requested.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (!s->extent.width || !s->extent.height) return -EAGAIN;
    /* Advertised alpha modes are individual bits, with OPAQUE the lowest. */
    VkCompositeAlphaFlagsKHR alpha = caps.supportedCompositeAlpha & (0u - caps.supportedCompositeAlpha);
    VkSwapchainCreateInfoKHR info = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = p->surface,
        .minImageCount = caps.minImageCount, .imageFormat = s->format, .imageColorSpace = format.colorSpace,
        .imageExtent = s->extent, .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
            ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform,
        .compositeAlpha = (VkCompositeAlphaFlagBitsKHR)alpha,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE,
    };
    result = p->CreateSwapchainKHR(p->device, &info, NULL, &s->handle);
    if (result != VK_SUCCESS) return vk_error(result);
    status = create_staging(p);
    return status ? status : create_commands(p);
}

int vk_producer_create(struct vk_producer **out, ANativeWindow *window,
                       int32_t width, int32_t height, const char *turnip_path) {
    if (!out) return -EINVAL;
    *out = NULL;
    if (!window || width <= 0 || height <= 0) return -EINVAL;
    struct vk_producer *p = calloc(1, sizeof(*p));
    if (!p) return -ENOMEM;
    ANativeWindow_acquire(window);
    p->window = window;
    p->requested = (VkExtent2D){(uint32_t)width, (uint32_t)height};
    int status = open_instance(p, turnip_path);
    if (status) goto failed;
    uint32_t count = 0;
    status = vk_error(p->EnumeratePhysicalDevices(p->instance, &count, NULL));
    if (status) goto failed;
    if (!count) { status = -ENODEV; goto failed; }
    VkPhysicalDevice *devices = calloc(count, sizeof(*devices));
    if (!devices) { status = -ENOMEM; goto failed; }
    status = vk_error(p->EnumeratePhysicalDevices(p->instance, &count, devices));
    if (!status) {
        status = -ENODEV;
        for (uint32_t i = 0; i < count; ++i) {
            status = open_device(p, devices[i]);
            if (!status) status = open_chain(p);
            if (!status) break;
            close_chain(p);
            if (p->device && p->DestroyDevice) p->DestroyDevice(p->device, NULL);
            p->device = VK_NULL_HANDLE;
            if (status != -ENOTSUP) break;
        }
    }
    free(devices);
    if (status) goto failed;
    *out = p;
    return 0;
failed:
    vk_producer_destroy(p);
    return status;
}

static VkResult record_copy(struct vk_producer *p, VkImage image) {
    struct swapchain *s = &p->chain;
    VkResult result = p->ResetCommandBuffer(s->cmd, 0);
    if (result != VK_SUCCESS) return result;
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    result = p->BeginCommandBuffer(s->cmd, &begin);
    if (result != VK_SUCCESS) return result;
    /* All pixels are replaced, so previous image contents may be discarded. */
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1},
    };
    p->CmdPipelineBarrier(s->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          0, 0, NULL, 0, NULL, 1, &barrier);
    VkBufferImageCopy copy = {
        .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
        .imageExtent = {s->extent.width, s->extent.height, 1},
    };
    p->CmdCopyBufferToImage(s->cmd, s->staging, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = 0;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    p->CmdPipelineBarrier(s->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                          0, 0, NULL, 0, NULL, 1, &barrier);
    return p->EndCommandBuffer(s->cmd);
}

static VkResult present_frame(struct vk_producer *p, const struct umeshu_stage0_frame *frame) {
    struct swapchain *s = &p->chain;
    const uint64_t timeout_ns = 1000000000;
    VkResult result = p->WaitForFences(p->device, 1, &s->submitted, VK_TRUE, timeout_ns);
    if (result != VK_SUCCESS) return result;
    umeshu_stage0_render_tiles(s->pixels, s->extent.width, s->extent.width, s->extent.height, frame, NULL);
    if (s->format == VK_FORMAT_B8G8R8A8_UNORM || s->format == VK_FORMAT_B8G8R8A8_SRGB) {
        size_t count = (size_t)s->extent.width * s->extent.height;
        for (size_t i = 0; i < count; ++i) {
            uint32_t c = s->pixels[i];
            s->pixels[i] = (c & 0xff00ff00u) | ((c & 0xffu) << 16) | ((c >> 16) & 0xffu);
        }
    }
    if (!s->coherent) {
        VkMappedMemoryRange range = {
            .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = s->memory, .size = VK_WHOLE_SIZE,
        };
        result = p->FlushMappedMemoryRanges(p->device, 1, &range);
        if (result != VK_SUCCESS) return result;
    }
    uint32_t index;
    result = p->AcquireNextImageKHR(p->device, s->handle, timeout_ns, s->acquired, VK_NULL_HANDLE, &index);
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) return result;
    result = record_copy(p, s->images[index]);
    if (result != VK_SUCCESS) return result;
    result = p->ResetFences(p->device, 1, &s->submitted);
    if (result != VK_SUCCESS) return result;
    const VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &s->acquired,
        .pWaitDstStageMask = &wait, .commandBufferCount = 1, .pCommandBuffers = &s->cmd,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &s->present_ready[index],
    };
    result = p->QueueSubmit(p->queue, 1, &submit, s->submitted);
    if (result != VK_SUCCESS) return result;
    VkPresentInfoKHR present = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &s->present_ready[index],
        .swapchainCount = 1, .pSwapchains = &s->handle, .pImageIndices = &index,
    };
    return p->QueuePresentKHR(p->queue, &present);
}

int vk_producer_render(struct vk_producer *p, const struct umeshu_stage0_frame *frame) {
    if (!p || !frame) return -EINVAL;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!p->chain.handle) {
            int status = open_chain(p);
            if (status) { close_chain(p); return status; }
        }
        VkResult result = present_frame(p, frame);
        if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) return 0;
        if (result == VK_TIMEOUT) return -ETIMEDOUT;
        close_chain(p);
        if (result != VK_ERROR_OUT_OF_DATE_KHR) return vk_error(result);
    }
    return -EAGAIN;
}

void vk_producer_destroy(struct vk_producer *p) {
    if (!p) return;
    close_chain(p);
    if (p->device && p->DestroyDevice) p->DestroyDevice(p->device, NULL);
    if (p->surface) p->DestroySurfaceKHR(p->instance, p->surface, NULL);
    if (p->instance && p->DestroyInstance) p->DestroyInstance(p->instance, NULL);
    if (p->window) ANativeWindow_release(p->window);
    if (p->library) dlclose(p->library);
    free(p);
}
