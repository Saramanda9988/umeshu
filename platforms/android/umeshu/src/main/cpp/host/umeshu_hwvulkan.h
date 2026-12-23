#ifndef UMESHU_HWVULKAN_H
#define UMESHU_HWVULKAN_H

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>

// AOSP Android Vulkan HAL ABI (hardware/hardware.h & hardware/hwvulkan.h).
// Mesa built with -Dplatforms=android exports only the HAL_MODULE_INFO_SYM ("HMI")
// symbol via vulkan-android.sym rather than vk_icdGetInstanceProcAddr.
struct UmeshuHwDevice;
struct UmeshuHwModule;

struct UmeshuHwModuleMethods {
    int (*open)(const UmeshuHwModule *module, const char *id, UmeshuHwDevice **device);
};

struct UmeshuHwModule {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char *id;
    const char *name;
    const char *author;
    UmeshuHwModuleMethods *methods;
    void *dso;
#if defined(__LP64__)
    uint64_t reserved[32 - 7];
#else
    uint32_t reserved[32 - 7];
#endif
};

struct UmeshuHwDevice {
    uint32_t tag;
    uint32_t version;
    UmeshuHwModule *module;
#if defined(__LP64__)
    uint64_t reserved[12];
#else
    uint32_t reserved[12];
#endif
    int (*close)(UmeshuHwDevice *device);
};

struct UmeshuHwVulkanModule {
    UmeshuHwModule common;
};

struct UmeshuHwVulkanDevice {
    UmeshuHwDevice common;
    PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
    PFN_vkCreateInstance CreateInstance;
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
};

using PFN_umeshu_vk_icdNegotiateLoaderICDInterfaceVersion =
    VkResult (VKAPI_PTR *)(uint32_t *pSupportedVersion);

#if defined(__LP64__)
static_assert(offsetof(UmeshuHwModule, methods) == 32, "hw_module_t::methods 64-bit offset");
static_assert(sizeof(UmeshuHwModule) == 248, "hw_module_t 64-bit size");
static_assert(sizeof(UmeshuHwDevice) == 120, "hw_device_t 64-bit size");
static_assert(offsetof(UmeshuHwVulkanDevice, GetInstanceProcAddr) == 136,
              "hwvulkan_device_t::GetInstanceProcAddr 64-bit offset");
#endif

#endif
