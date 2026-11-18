//! 手写的最小 Vulkan FFI，只覆盖本层需要的类型、常量与函数指针。
//!
//! 布局对照 `vulkan_core.h` 与 `vk_layer.h`（Mesa 26.3.0 所附头文件，
//! 见 `upstream/src/mesa/include/vulkan/`）。不引入 `ash`，避免额外依赖。
//! 字段名改为 snake_case，类型名与常量名保持 Vulkan 原名。

#![allow(non_camel_case_types)]

use core::ffi::{c_char, c_void};

/// `VkResult`。
pub type VkResult = i32;
/// `VK_SUCCESS`。
pub const VK_SUCCESS: VkResult = 0;
/// `VK_INCOMPLETE`。
pub const VK_INCOMPLETE: VkResult = 5;
/// `VK_ERROR_OUT_OF_HOST_MEMORY`。
pub const VK_ERROR_OUT_OF_HOST_MEMORY: VkResult = -1;
/// `VK_ERROR_INITIALIZATION_FAILED`。
pub const VK_ERROR_INITIALIZATION_FAILED: VkResult = -3;
/// `VK_ERROR_LAYER_NOT_PRESENT`。
pub const VK_ERROR_LAYER_NOT_PRESENT: VkResult = -6;
/// `VK_SUBOPTIMAL_KHR`。
pub const VK_SUBOPTIMAL_KHR: VkResult = 1_000_001_003;

/// `VkStructureType`。
pub type VkStructureType = i32;
/// `VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO`。
pub const VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO: VkStructureType = 1;
/// `VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO`。
pub const VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO: VkStructureType = 3;
/// `VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO`（加载器在实例创建链中插入）。
pub const VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO: VkStructureType = 47;
/// `VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO`（加载器在设备创建链中插入）。
pub const VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO: VkStructureType = 48;
/// `VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR`。
pub const VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR: VkStructureType = 1_000_001_000;
/// `VK_STRUCTURE_TYPE_PRESENT_INFO_KHR`。
pub const VK_STRUCTURE_TYPE_PRESENT_INFO_KHR: VkStructureType = 1_000_001_001;

/// `VkFormat`。
pub type VkFormat = i32;
/// `VK_FORMAT_R8G8B8A8_UNORM`。
pub const VK_FORMAT_R8G8B8A8_UNORM: VkFormat = 37;
/// `VK_FORMAT_R8G8B8A8_SRGB`。
pub const VK_FORMAT_R8G8B8A8_SRGB: VkFormat = 43;
/// `VK_FORMAT_B8G8R8A8_UNORM`。
pub const VK_FORMAT_B8G8R8A8_UNORM: VkFormat = 44;
/// `VK_FORMAT_B8G8R8A8_SRGB`。
pub const VK_FORMAT_B8G8R8A8_SRGB: VkFormat = 50;

/// `VkBool32`。
pub type VkBool32 = u32;
/// `VkFlags`。
pub type VkFlags = u32;

/// `VK_MAX_EXTENSION_NAME_SIZE`。
pub const VK_MAX_EXTENSION_NAME_SIZE: usize = 256;
/// `VK_MAX_DESCRIPTION_SIZE`。
pub const VK_MAX_DESCRIPTION_SIZE: usize = 256;

/// 由主、次、补丁版本号组成 Vulkan API 版本（`VK_MAKE_API_VERSION(0, ...)`）。
#[must_use]
pub const fn make_api_version(major: u32, minor: u32, patch: u32) -> u32 {
    (major << 22) | (minor << 12) | patch
}

// ---- 句柄 ----
// 可分发句柄是指针，其指向对象的首个指针宽字段是加载器的分发表指针（即“分发键”）。
// 不可分发句柄统一按 `u64` 处理：64 位平台上它们是指针，按值传参的 ABI 与 `u64` 相同。

/// `VkInstance`（可分发）。
pub type VkInstance = *mut c_void;
/// `VkPhysicalDevice`（可分发，分发键与所属实例相同）。
pub type VkPhysicalDevice = *mut c_void;
/// `VkDevice`（可分发）。
pub type VkDevice = *mut c_void;
/// `VkQueue`（可分发，分发键与所属设备相同）。
pub type VkQueue = *mut c_void;
/// `VkSurfaceKHR`（不可分发）。
pub type VkSurfaceKHR = u64;
/// `VkSwapchainKHR`（不可分发）。
pub type VkSwapchainKHR = u64;
/// `VkImage`（不可分发）。
pub type VkImage = u64;
/// `VkSemaphore`（不可分发）。
pub type VkSemaphore = u64;
/// `VkFence`（不可分发）。
pub type VkFence = u64;
/// 空的不可分发句柄 `VK_NULL_HANDLE`。
pub const VK_NULL_HANDLE: u64 = 0;

/// `VkAllocationCallbacks`：本层只透传，不读取内容。
#[repr(C)]
pub struct VkAllocationCallbacks {
    _opaque: [u8; 0],
}

/// 取可分发句柄的分发键（对象首个指针宽字段）。
///
/// # Safety
/// `handle` 必须是加载器或驱动创建的有效可分发句柄。
#[must_use]
pub unsafe fn dispatch_key(handle: *mut c_void) -> usize {
    // SAFETY: 调用方保证 `handle` 是有效可分发句柄，其首字段是加载器写入的分发表指针。
    unsafe { handle.cast::<usize>().read() }
}

// ---- 函数指针 ----

/// `PFN_vkVoidFunction`。
pub type PFN_vkVoidFunction = Option<unsafe extern "system" fn()>;
/// `PFN_vkGetInstanceProcAddr`。
pub type PFN_vkGetInstanceProcAddr =
    Option<unsafe extern "system" fn(VkInstance, *const c_char) -> PFN_vkVoidFunction>;
/// `PFN_vkGetDeviceProcAddr`。
pub type PFN_vkGetDeviceProcAddr =
    Option<unsafe extern "system" fn(VkDevice, *const c_char) -> PFN_vkVoidFunction>;
/// `PFN_GetPhysicalDeviceProcAddr`（`vk_layer.h`）。
pub type PFN_GetPhysicalDeviceProcAddr =
    Option<unsafe extern "system" fn(VkInstance, *const c_char) -> PFN_vkVoidFunction>;
/// `PFN_vkCreateInstance`。
pub type PFN_vkCreateInstance = Option<
    unsafe extern "system" fn(
        *const VkInstanceCreateInfo,
        *const VkAllocationCallbacks,
        *mut VkInstance,
    ) -> VkResult,
>;
/// `PFN_vkDestroyInstance`。
pub type PFN_vkDestroyInstance =
    Option<unsafe extern "system" fn(VkInstance, *const VkAllocationCallbacks)>;
/// `PFN_vkCreateDevice`。
pub type PFN_vkCreateDevice = Option<
    unsafe extern "system" fn(
        VkPhysicalDevice,
        *const VkDeviceCreateInfo,
        *const VkAllocationCallbacks,
        *mut VkDevice,
    ) -> VkResult,
>;
/// `PFN_vkDestroyDevice`。
pub type PFN_vkDestroyDevice =
    Option<unsafe extern "system" fn(VkDevice, *const VkAllocationCallbacks)>;
/// `PFN_vkCreateSwapchainKHR`。
pub type PFN_vkCreateSwapchainKHR = Option<
    unsafe extern "system" fn(
        VkDevice,
        *const VkSwapchainCreateInfoKHR,
        *const VkAllocationCallbacks,
        *mut VkSwapchainKHR,
    ) -> VkResult,
>;
/// `PFN_vkDestroySwapchainKHR`。
pub type PFN_vkDestroySwapchainKHR =
    Option<unsafe extern "system" fn(VkDevice, VkSwapchainKHR, *const VkAllocationCallbacks)>;
/// `PFN_vkGetSwapchainImagesKHR`。
pub type PFN_vkGetSwapchainImagesKHR = Option<
    unsafe extern "system" fn(VkDevice, VkSwapchainKHR, *mut u32, *mut VkImage) -> VkResult,
>;
/// `PFN_vkAcquireNextImageKHR`。
pub type PFN_vkAcquireNextImageKHR = Option<
    unsafe extern "system" fn(
        VkDevice,
        VkSwapchainKHR,
        u64,
        VkSemaphore,
        VkFence,
        *mut u32,
    ) -> VkResult,
>;
/// `PFN_vkQueuePresentKHR`。
pub type PFN_vkQueuePresentKHR =
    Option<unsafe extern "system" fn(VkQueue, *const VkPresentInfoKHR) -> VkResult>;
/// `PFN_vkSetDeviceLoaderData`（`vk_layer.h`）。
pub type PFN_vkSetDeviceLoaderData =
    Option<unsafe extern "system" fn(VkDevice, *mut c_void) -> VkResult>;

// ---- 结构体 ----

/// `VkBaseInStructure`：遍历 `pNext` 链用。
#[repr(C)]
pub struct VkBaseInStructure {
    /// `sType`。
    pub s_type: VkStructureType,
    /// `pNext`。
    pub p_next: *const VkBaseInStructure,
}

/// `VkExtent2D`。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct VkExtent2D {
    /// 宽（像素）。
    pub width: u32,
    /// 高（像素）。
    pub height: u32,
}

/// `VkInstanceCreateInfo`。
#[repr(C)]
pub struct VkInstanceCreateInfo {
    /// `sType`。
    pub s_type: VkStructureType,
    /// `pNext`。
    pub p_next: *const c_void,
    /// `flags`。
    pub flags: VkFlags,
    /// `pApplicationInfo`（本层不读取）。
    pub p_application_info: *const c_void,
    /// `enabledLayerCount`。
    pub enabled_layer_count: u32,
    /// `ppEnabledLayerNames`。
    pub pp_enabled_layer_names: *const *const c_char,
    /// `enabledExtensionCount`。
    pub enabled_extension_count: u32,
    /// `ppEnabledExtensionNames`。
    pub pp_enabled_extension_names: *const *const c_char,
}

/// `VkDeviceCreateInfo`。
#[repr(C)]
pub struct VkDeviceCreateInfo {
    /// `sType`。
    pub s_type: VkStructureType,
    /// `pNext`。
    pub p_next: *const c_void,
    /// `flags`。
    pub flags: VkFlags,
    /// `queueCreateInfoCount`。
    pub queue_create_info_count: u32,
    /// `pQueueCreateInfos`（本层不读取）。
    pub p_queue_create_infos: *const c_void,
    /// `enabledLayerCount`（已废弃）。
    pub enabled_layer_count: u32,
    /// `ppEnabledLayerNames`（已废弃）。
    pub pp_enabled_layer_names: *const *const c_char,
    /// `enabledExtensionCount`。
    pub enabled_extension_count: u32,
    /// `ppEnabledExtensionNames`。
    pub pp_enabled_extension_names: *const *const c_char,
    /// `pEnabledFeatures`（本层不读取）。
    pub p_enabled_features: *const c_void,
}

/// `VkSwapchainCreateInfoKHR`。
#[repr(C)]
pub struct VkSwapchainCreateInfoKHR {
    /// `sType`。
    pub s_type: VkStructureType,
    /// `pNext`。
    pub p_next: *const c_void,
    /// `flags`。
    pub flags: VkFlags,
    /// `surface`。
    pub surface: VkSurfaceKHR,
    /// `minImageCount`。
    pub min_image_count: u32,
    /// `imageFormat`。
    pub image_format: VkFormat,
    /// `imageColorSpace`。
    pub image_color_space: i32,
    /// `imageExtent`。
    pub image_extent: VkExtent2D,
    /// `imageArrayLayers`。
    pub image_array_layers: u32,
    /// `imageUsage`。
    pub image_usage: VkFlags,
    /// `imageSharingMode`。
    pub image_sharing_mode: i32,
    /// `queueFamilyIndexCount`。
    pub queue_family_index_count: u32,
    /// `pQueueFamilyIndices`。
    pub p_queue_family_indices: *const u32,
    /// `preTransform`。
    pub pre_transform: u32,
    /// `compositeAlpha`。
    pub composite_alpha: u32,
    /// `presentMode`。
    pub present_mode: i32,
    /// `clipped`。
    pub clipped: VkBool32,
    /// `oldSwapchain`。
    pub old_swapchain: VkSwapchainKHR,
}

/// `VkPresentInfoKHR`。
#[repr(C)]
pub struct VkPresentInfoKHR {
    /// `sType`。
    pub s_type: VkStructureType,
    /// `pNext`。
    pub p_next: *const c_void,
    /// `waitSemaphoreCount`。
    pub wait_semaphore_count: u32,
    /// `pWaitSemaphores`。
    pub p_wait_semaphores: *const VkSemaphore,
    /// `swapchainCount`。
    pub swapchain_count: u32,
    /// `pSwapchains`。
    pub p_swapchains: *const VkSwapchainKHR,
    /// `pImageIndices`。
    pub p_image_indices: *const u32,
    /// `pResults`（可为空）。
    pub p_results: *mut VkResult,
}

/// `VkLayerProperties`。
#[repr(C)]
pub struct VkLayerProperties {
    /// `layerName`。
    pub layer_name: [c_char; VK_MAX_EXTENSION_NAME_SIZE],
    /// `specVersion`。
    pub spec_version: u32,
    /// `implementationVersion`。
    pub implementation_version: u32,
    /// `description`。
    pub description: [c_char; VK_MAX_DESCRIPTION_SIZE],
}

/// `VkExtensionProperties`。
#[repr(C)]
pub struct VkExtensionProperties {
    /// `extensionName`。
    pub extension_name: [c_char; VK_MAX_EXTENSION_NAME_SIZE],
    /// `specVersion`。
    pub spec_version: u32,
}

// ---- vk_layer.h ----

/// `CURRENT_LOADER_LAYER_INTERFACE_VERSION`：本层支持的最高加载器-层接口版本。
pub const CURRENT_LOADER_LAYER_INTERFACE_VERSION: u32 = 2;

/// `VkNegotiateLayerStructType`。
pub type VkNegotiateLayerStructType = i32;
/// `LAYER_NEGOTIATE_INTERFACE_STRUCT`。
pub const LAYER_NEGOTIATE_INTERFACE_STRUCT: VkNegotiateLayerStructType = 1;

/// `VkNegotiateLayerInterface`。
#[repr(C)]
pub struct VkNegotiateLayerInterface {
    /// `sType`，必须为 [`LAYER_NEGOTIATE_INTERFACE_STRUCT`]。
    pub s_type: VkNegotiateLayerStructType,
    /// `pNext`。
    pub p_next: *mut c_void,
    /// 双向协商的接口版本。
    pub loader_layer_interface_version: u32,
    /// 层的 `vkGetInstanceProcAddr`。
    pub pfn_get_instance_proc_addr: PFN_vkGetInstanceProcAddr,
    /// 层的 `vkGetDeviceProcAddr`。
    pub pfn_get_device_proc_addr: PFN_vkGetDeviceProcAddr,
    /// 层的 `vk_layerGetPhysicalDeviceProcAddr`（本层不提供）。
    pub pfn_get_physical_device_proc_addr: PFN_GetPhysicalDeviceProcAddr,
}

/// `VkLayerFunction`。
pub type VkLayerFunction = i32;
/// `VK_LAYER_LINK_INFO`：链节点携带下一层的 `GetProcAddr`。
pub const VK_LAYER_LINK_INFO: VkLayerFunction = 0;

/// `VkLayerInstanceLink`。
#[repr(C)]
pub struct VkLayerInstanceLink {
    /// 下一个链节点。
    pub p_next: *mut VkLayerInstanceLink,
    /// 下一层的 `vkGetInstanceProcAddr`。
    pub pfn_next_get_instance_proc_addr: PFN_vkGetInstanceProcAddr,
    /// 下一层的 `GetPhysicalDeviceProcAddr`。
    pub pfn_next_get_physical_device_proc_addr: PFN_GetPhysicalDeviceProcAddr,
}

/// `VkLayerInstanceCreateInfo::u`。
///
/// C 侧联合体中最大的成员是两个函数指针组成的 `layerDevice`，这里用占位数组保持大小一致。
#[repr(C)]
#[derive(Clone, Copy)]
pub union VkLayerInstanceCreateInfoUnion {
    /// `function == VK_LAYER_LINK_INFO` 时有效。
    pub p_layer_info: *mut VkLayerInstanceLink,
    /// 其余成员（`pfnSetInstanceLoaderData`、`layerDevice`、`loaderFeatures`）的占位。
    pub other: [*const c_void; 2],
}

/// `VkLayerInstanceCreateInfo`。
#[repr(C)]
pub struct VkLayerInstanceCreateInfo {
    /// [`VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO`]。
    pub s_type: VkStructureType,
    /// `pNext`。
    pub p_next: *const c_void,
    /// 联合体判别字段。
    pub function: VkLayerFunction,
    /// 联合体。
    pub u: VkLayerInstanceCreateInfoUnion,
}

/// `VkLayerDeviceLink`。
#[repr(C)]
pub struct VkLayerDeviceLink {
    /// 下一个链节点。
    pub p_next: *mut VkLayerDeviceLink,
    /// 下一层的 `vkGetInstanceProcAddr`。
    pub pfn_next_get_instance_proc_addr: PFN_vkGetInstanceProcAddr,
    /// 下一层的 `vkGetDeviceProcAddr`。
    pub pfn_next_get_device_proc_addr: PFN_vkGetDeviceProcAddr,
}

/// `VkLayerDeviceCreateInfo::u`。
#[repr(C)]
#[derive(Clone, Copy)]
pub union VkLayerDeviceCreateInfoUnion {
    /// `function == VK_LAYER_LINK_INFO` 时有效。
    pub p_layer_info: *mut VkLayerDeviceLink,
    /// `function == VK_LOADER_DATA_CALLBACK` 时有效。
    pub pfn_set_device_loader_data: PFN_vkSetDeviceLoaderData,
}

/// `VkLayerDeviceCreateInfo`。
#[repr(C)]
pub struct VkLayerDeviceCreateInfo {
    /// [`VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO`]。
    pub s_type: VkStructureType,
    /// `pNext`。
    pub p_next: *const c_void,
    /// 联合体判别字段。
    pub function: VkLayerFunction,
    /// 联合体。
    pub u: VkLayerDeviceCreateInfoUnion,
}

/// 在 `pNext` 链上查找第一个 `sType == s_type` 且 `function == VK_LAYER_LINK_INFO` 的加载器节点。
///
/// 返回 `*mut`：按加载器约定，各层要原地推进节点里的 `pLayerInfo`，
/// 这块内存由加载器分配且可写，只是在 API 中以 `const void*` 传递。
///
/// # Safety
/// `p_next` 必须为空，或指向一条以空指针结尾、每个节点都以 `VkBaseInStructure` 开头的有效链；
/// 且 `s_type` 只能是 [`VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO`] 或
/// [`VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO`]，二者头部布局相同。
#[must_use]
pub unsafe fn find_loader_link_info(
    p_next: *const c_void,
    s_type: VkStructureType,
) -> *mut VkLayerInstanceCreateInfo {
    let mut node = p_next.cast::<VkBaseInStructure>();
    while !node.is_null() {
        // SAFETY: 调用方保证链上每个非空节点都以 `VkBaseInStructure` 开头。
        let base = unsafe { &*node };
        if base.s_type == s_type {
            let info = node.cast::<VkLayerInstanceCreateInfo>().cast_mut();
            // SAFETY: `sType` 匹配说明节点就是加载器节点；实例与设备两种节点的
            // `sType`/`pNext`/`function` 前缀布局一致，读取 `function` 合法。
            if unsafe { (*info).function } == VK_LAYER_LINK_INFO {
                return info;
            }
        }
        node = base.p_next;
    }
    core::ptr::null_mut()
}

#[cfg(test)]
mod tests {
    use super::*;
    use core::mem::{offset_of, size_of};

    #[test]
    fn layouts_match_c_headers_on_64bit() {
        if size_of::<usize>() != 8 {
            return;
        }
        assert_eq!(size_of::<VkNegotiateLayerInterface>(), 48);
        assert_eq!(size_of::<VkLayerInstanceLink>(), 24);
        assert_eq!(size_of::<VkLayerInstanceCreateInfo>(), 40);
        assert_eq!(offset_of!(VkLayerInstanceCreateInfo, u), 24);
        assert_eq!(size_of::<VkLayerDeviceCreateInfo>(), 32);
        assert_eq!(size_of::<VkSwapchainCreateInfoKHR>(), 104);
        assert_eq!(offset_of!(VkSwapchainCreateInfoKHR, image_extent), 36);
        assert_eq!(offset_of!(VkSwapchainCreateInfoKHR, old_swapchain), 96);
        assert_eq!(size_of::<VkPresentInfoKHR>(), 64);
        assert_eq!(size_of::<VkInstanceCreateInfo>(), 64);
        assert_eq!(size_of::<VkDeviceCreateInfo>(), 72);
        assert_eq!(size_of::<VkLayerProperties>(), 520);
        assert_eq!(size_of::<VkExtensionProperties>(), 260);
    }

    #[test]
    fn finds_link_info_in_chain() {
        let mut link = VkLayerInstanceLink {
            p_next: core::ptr::null_mut(),
            pfn_next_get_instance_proc_addr: None,
            pfn_next_get_physical_device_proc_addr: None,
        };
        let loader_data = VkLayerInstanceCreateInfo {
            s_type: VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
            p_next: core::ptr::null(),
            function: 1, // VK_LOADER_DATA_CALLBACK，应被跳过
            u: VkLayerInstanceCreateInfoUnion {
                other: [core::ptr::null(); 2],
            },
        };
        let link_info = VkLayerInstanceCreateInfo {
            s_type: VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
            p_next: core::ptr::from_ref(&loader_data).cast(),
            function: VK_LAYER_LINK_INFO,
            u: VkLayerInstanceCreateInfoUnion {
                p_layer_info: &raw mut link,
            },
        };
        // SAFETY: 链由栈上合法结构体组成并以空指针结尾。
        let found = unsafe {
            find_loader_link_info(
                core::ptr::from_ref(&link_info).cast(),
                VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
            )
        };
        assert_eq!(found.cast_const(), core::ptr::from_ref(&link_info));
        // SAFETY: 同上。
        let missing = unsafe {
            find_loader_link_info(
                core::ptr::from_ref(&loader_data).cast(),
                VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
            )
        };
        assert!(missing.is_null());
    }
}
