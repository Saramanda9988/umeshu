#define WINE_UNIX_LIB 1
#define _WIN64 1
#define UMESHU_GUEST_EXPERIMENTAL 1

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "region.h"
#include <unistd.h>

#include "config.h"
#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wine/vulkan.h"
#include "wine/vulkan_driver.h"
#include "wine/unixlib.h"
#include "wine/umeshu_diagnostic_unix.h"
#include "vulkan_loader.h"
#include "vulkan_private.h"

extern const unixlib_entry_t __wine_unix_call_wow64_funcs[];

/* ==================== Controllable layout provider ==================== */

static umeshu_guest_layout_v1 g_layout;
static NTSTATUS g_layout_status = STATUS_SUCCESS;

__attribute__((visibility("default")))
NTSTATUS CDECL __wine_umeshu_guest_layout( umeshu_guest_layout_v1 *out, UINT size, UINT version )
{
    if (!out || size != sizeof(*out)) return STATUS_INFO_LENGTH_MISMATCH;
    if (version != UMESHU_GUEST_ABI_VERSION) return STATUS_REVISION_MISMATCH;
    if (g_layout_status != STATUS_SUCCESS) return g_layout_status;
    *out = g_layout;
    return STATUS_SUCCESS;
}

static uint32_t host_page_sz( void )
{
    long ps = sysconf( _SC_PAGESIZE );
    return (ps >= 4096 && ps <= 65536 && (ps & (ps - 1)) == 0) ? (uint32_t)ps : 4096u;
}

static uint64_t WINDOW_BASE;
static const uint64_t SHARED_DATA_RELOC = UINT64_C(0x2800000000);

static void set_identity_layout( void )
{
    memset( &g_layout, 0, sizeof(g_layout) );
    g_layout.abi_version = UMESHU_GUEST_ABI_VERSION;
    g_layout.struct_size = sizeof(g_layout);
    g_layout.instance_id = 0x303;
    g_layout.generation = 1;
    g_layout.base = 0;
    g_layout.guest_end = UMESHU_GUEST_WINDOW_SIZE;
    g_layout.shared_data = UMESHU_GUEST_SHARED_ADDRESS;
    g_layout.guest_bits = 32;
    g_layout.guest32_mode = UMESHU_GUEST_IDENTITY;
    g_layout.shared_data_mode = UMESHU_GUEST_FIXED;
    g_layout.host_page_size = host_page_sz();
    g_layout.guest_page_size = 4096;
    g_layout.allocation_granularity = 65536;
    g_layout_status = STATUS_SUCCESS;
}

static void set_window_layout( uint64_t generation )
{
    memset( &g_layout, 0, sizeof(g_layout) );
    g_layout.abi_version = UMESHU_GUEST_ABI_VERSION;
    g_layout.struct_size = sizeof(g_layout);
    g_layout.instance_id = 0x404;
    g_layout.generation = generation;
    g_layout.base = WINDOW_BASE;
    g_layout.guest_end = UMESHU_GUEST_WINDOW_SIZE;
    g_layout.shared_data = SHARED_DATA_RELOC;
    g_layout.guest_bits = 32;
    g_layout.guest32_mode = UMESHU_GUEST_WINDOW;
    g_layout.shared_data_mode = UMESHU_GUEST_RELOCATED;
    g_layout.host_page_size = host_page_sz();
    g_layout.guest_page_size = 4096;
    g_layout.allocation_granularity = 65536;
    g_layout_status = STATUS_SUCCESS;
}

/* ==================== Wine runtime stubs ==================== */

int __wine_dbg_header( enum __wine_debug_class cls, struct __wine_debug_channel *channel, const char *function )
{
    (void)cls; (void)channel; (void)function;
    return 0;
}

int __wine_dbg_output( const char *str )
{
    (void)str;
    return 0;
}

const char *__wine_dbg_strdup( const char *str )
{
    static char bufs[8][256];
    static int idx = 0;
    char *dst = bufs[idx++ & 7];
    if (!str) return "(null)";
    snprintf( dst, 256, "%s", str );
    return dst;
}

NTSTATUS WINAPI KeUserModeCallback( ULONG id, const void *args, ULONG len, void **ret_ptr, ULONG *ret_len )
{
    (void)id; (void)args; (void)len;
    if (ret_ptr) *ret_ptr = NULL;
    if (ret_len) *ret_len = 0;
    return STATUS_SUCCESS;
}

/* ==================== Mock Vulkan Driver ==================== */

static struct vulkan_funcs g_vk_funcs;
static void mock_track_object( struct vulkan_instance *instance, struct vulkan_object *object )
{
    (void)instance;
    (void)object;
}

static struct vulkan_instance g_mock_inst;
static struct vulkan_physical_device g_mock_phys;
static struct vulkan_device g_mock_dev_storage;
static struct vulkan_queue g_mock_queue;
static struct vulkan_device_memory g_mock_mem;

static struct {
    int create_inst_calls;
    int create_dev_calls;
    int get_queue_calls;
    int create_win32_surface_calls;
    HINSTANCE surface_hinst;
    HWND surface_hwnd;
    int get_win32_handle_calls;
    int create_cmd_pool_calls;
    int destroy_cmd_pool_calls;
    int reset_cmd_pool_calls;
    int alloc_cmd_buf_calls;
    int free_cmd_buf_calls;
    int map_mem_calls;
    int unmap_mem_calls;
    int map_mem2_calls;
    int unmap_mem2_calls;
    int get_fault_calls;
    void *next_map_ptr;
    VkDevice client_dev_handle;
    VkInstance client_inst_handle;
    VkPhysicalDevice client_phys_handle;
    VkQueue client_queue_handle;
} g_vk_rec;

static void reset_vk_rec( void )
{
    void *saved_map = g_vk_rec.next_map_ptr;
    VkDevice dev = g_vk_rec.client_dev_handle;
    VkInstance inst = g_vk_rec.client_inst_handle;
    VkPhysicalDevice phys = g_vk_rec.client_phys_handle;
    VkQueue q = g_vk_rec.client_queue_handle;
    memset( &g_vk_rec, 0, sizeof(g_vk_rec) );
    g_vk_rec.next_map_ptr = saved_map;
    g_vk_rec.client_dev_handle = dev;
    g_vk_rec.client_inst_handle = inst;
    g_vk_rec.client_phys_handle = phys;
    g_vk_rec.client_queue_handle = q;
}

static VkResult VKAPI_CALL mock_vkCreateInstance( const VkInstanceCreateInfo *pCreateInfo,
                                                  const VkAllocationCallbacks *pAllocator, VkInstance *pInstance )
{
    (void)pCreateInfo; (void)pAllocator;
    g_vk_rec.create_inst_calls++;
    *pInstance = g_vk_rec.client_inst_handle;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL mock_vkCreateDevice( VkPhysicalDevice physicalDevice, const VkDeviceCreateInfo *pCreateInfo,
                                                const VkAllocationCallbacks *pAllocator, VkDevice *pDevice )
{
    (void)physicalDevice; (void)pCreateInfo; (void)pAllocator;
    g_vk_rec.create_dev_calls++;
    *pDevice = g_vk_rec.client_dev_handle;
    return VK_SUCCESS;
}

static void VKAPI_CALL mock_vkGetDeviceQueue( VkDevice device, uint32_t queueFamilyIndex,
                                              uint32_t queueIndex, VkQueue *pQueue )
{
    (void)device; (void)queueFamilyIndex; (void)queueIndex;
    g_vk_rec.get_queue_calls++;
    *pQueue = g_vk_rec.client_queue_handle;
}

static VkResult VKAPI_CALL mock_vkCreateWin32SurfaceKHR( VkInstance instance,
                                                         const VkWin32SurfaceCreateInfoKHR *pCreateInfo,
                                                         const VkAllocationCallbacks *pAllocator,
                                                         VkSurfaceKHR *pSurface )
{
    (void)instance; (void)pAllocator;
    g_vk_rec.create_win32_surface_calls++;
    g_vk_rec.surface_hinst = pCreateInfo->hinstance;
    g_vk_rec.surface_hwnd = pCreateInfo->hwnd;
    *pSurface = (VkSurfaceKHR)0x55556666ULL;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL mock_vkGetMemoryWin32HandleKHR( VkDevice device,
                                                           const VkMemoryGetWin32HandleInfoKHR *pInfo,
                                                           HANDLE *pHandle )
{
    (void)device; (void)pInfo;
    g_vk_rec.get_win32_handle_calls++;
    *pHandle = (HANDLE)(UINT_PTR)0x00001234u;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL mock_vkCreateCommandPool( VkDevice device, const VkCommandPoolCreateInfo *pCreateInfo,
                                                     const VkAllocationCallbacks *pAllocator,
                                                     VkCommandPool *pCommandPool )
{
    (void)device; (void)pCreateInfo; (void)pAllocator;
    g_vk_rec.create_cmd_pool_calls++;
    *pCommandPool = (VkCommandPool)0x77770001ULL;
    return VK_SUCCESS;
}

static void VKAPI_CALL mock_vkDestroyCommandPool( VkDevice device, VkCommandPool commandPool,
                                                  const VkAllocationCallbacks *pAllocator )
{
    (void)device; (void)commandPool; (void)pAllocator;
    g_vk_rec.destroy_cmd_pool_calls++;
}

static VkResult VKAPI_CALL mock_vkResetCommandPool( VkDevice device, VkCommandPool commandPool,
                                                    VkCommandPoolResetFlags flags )
{
    (void)device; (void)commandPool; (void)flags;
    g_vk_rec.reset_cmd_pool_calls++;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL mock_vkAllocateCommandBuffers( VkDevice device,
                                                          const VkCommandBufferAllocateInfo *pAllocateInfo,
                                                          VkCommandBuffer *pCommandBuffers )
{
    (void)device;
    g_vk_rec.alloc_cmd_buf_calls++;
    for (uint32_t i = 0; i < pAllocateInfo->commandBufferCount; i++)
        pCommandBuffers[i] = (VkCommandBuffer)(uintptr_t)(0x88880000ULL + i);
    return VK_SUCCESS;
}

static void VKAPI_CALL mock_vkFreeCommandBuffers( VkDevice device, VkCommandPool commandPool,
                                                  uint32_t commandBufferCount, const VkCommandBuffer *pCommandBuffers )
{
    (void)device; (void)commandPool; (void)commandBufferCount; (void)pCommandBuffers;
    g_vk_rec.free_cmd_buf_calls++;
}

static VkResult VKAPI_CALL mock_vkMapMemory( VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
                                             VkDeviceSize size, VkMemoryMapFlags flags, void **ppData )
{
    (void)device; (void)memory; (void)offset; (void)size; (void)flags;
    g_vk_rec.map_mem_calls++;
    *ppData = g_vk_rec.next_map_ptr;
    return VK_SUCCESS;
}

static void VKAPI_CALL mock_vkUnmapMemory( VkDevice device, VkDeviceMemory memory )
{
    (void)device; (void)memory;
    g_vk_rec.unmap_mem_calls++;
}

static VkResult VKAPI_CALL mock_vkMapMemory2KHR( VkDevice device, const VkMemoryMapInfoKHR *pMemoryMapInfo, void **ppData )
{
    (void)device; (void)pMemoryMapInfo;
    g_vk_rec.map_mem2_calls++;
    *ppData = g_vk_rec.next_map_ptr;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL mock_vkUnmapMemory2KHR( VkDevice device, const VkMemoryUnmapInfoKHR *pMemoryUnmapInfo )
{
    (void)device; (void)pMemoryUnmapInfo;
    g_vk_rec.unmap_mem2_calls++;
    return VK_SUCCESS;
}

static VkResult VKAPI_CALL mock_vkGetDeviceFaultInfoEXT( VkDevice device, VkDeviceFaultCountsEXT *pFaultCounts,
                                                         VkDeviceFaultInfoEXT *pFaultInfo )
{
    (void)device; (void)pFaultInfo;
    g_vk_rec.get_fault_calls++;
    pFaultCounts->addressInfoCount = 0;
    pFaultCounts->vendorInfoCount = 0;
    pFaultCounts->vendorBinarySize = 0;
    return VK_SUCCESS;
}

static PFN_vkVoidFunction VKAPI_CALL mock_vkGetInstanceProcAddr( VkInstance inst, const char *name )
{
    (void)inst; (void)name;
    return (PFN_vkVoidFunction)mock_vkCreateInstance;
}

static PFN_vkVoidFunction VKAPI_CALL mock_vkGetDeviceProcAddr( VkDevice dev, const char *name )
{
    (void)dev; (void)name;
    return (PFN_vkVoidFunction)mock_vkMapMemory;
}

const struct vulkan_funcs * CDECL __wine_get_vulkan_driver( UINT version )
{
    (void)version;
    return &g_vk_funcs;
}

static void init_mock_vk_driver( void *region, uint32_t guest_off,
                                 PTR32 *inst32_out, PTR32 *phys32_out, PTR32 *dev32_out, PTR32 *queue32_out )
{
    char *base = (char *)region;
    struct VkInstance_T *c_inst = (struct VkInstance_T *)(base + 0x1000);
    struct VkPhysicalDevice_T *c_phys = (struct VkPhysicalDevice_T *)(base + 0x2000);
    struct VkDevice_T *c_dev = (struct VkDevice_T *)(base + 0x3000);
    struct VkQueue_T *c_queue = (struct VkQueue_T *)(base + 0x4000);

    memset( &g_vk_funcs, 0, sizeof(g_vk_funcs) );
    memset( &g_mock_inst, 0, sizeof(g_mock_inst) );
    memset( &g_mock_phys, 0, sizeof(g_mock_phys) );
    memset( &g_mock_dev_storage, 0, sizeof(g_mock_dev_storage) );
    memset( &g_mock_queue, 0, sizeof(g_mock_queue) );
    memset( &g_mock_mem, 0, sizeof(g_mock_mem) );

    memset( c_inst, 0, sizeof(*c_inst) );
    memset( c_phys, 0, sizeof(*c_phys) );
    memset( c_dev, 0, sizeof(*c_dev) );
    memset( c_queue, 0, sizeof(*c_queue) );

    c_inst->obj.loader_magic = VULKAN_ICD_MAGIC_VALUE;
    c_inst->obj.unix_handle = (UINT_PTR)&g_mock_inst;
    c_phys->obj.loader_magic = VULKAN_ICD_MAGIC_VALUE;
    c_phys->obj.unix_handle = (UINT_PTR)&g_mock_phys;
    c_dev->obj.loader_magic = VULKAN_ICD_MAGIC_VALUE;
    c_dev->obj.unix_handle = (UINT_PTR)&g_mock_dev_storage;
    c_queue->obj.loader_magic = VULKAN_ICD_MAGIC_VALUE;
    c_queue->obj.unix_handle = (UINT_PTR)&g_mock_queue;

    g_mock_inst.p_insert_object = mock_track_object;
    g_mock_inst.p_remove_object = mock_track_object;
    g_mock_inst.host.instance = (VkInstance)0x11110001ULL;
    g_mock_inst.client.instance = (VkInstance)c_inst;
    g_mock_inst.physical_devices = &g_mock_phys;
    g_mock_inst.physical_device_count = 1;
    g_mock_inst.extensions.has_VK_KHR_win32_surface = 1;
    g_mock_inst.extensions.has_VK_EXT_debug_utils = 1;

    g_mock_phys.host.physical_device = (VkPhysicalDevice)0x22220001ULL;
    g_mock_phys.client.physical_device = (VkPhysicalDevice)c_phys;
    g_mock_phys.instance = &g_mock_inst;

    g_mock_dev_storage.host.device = (VkDevice)0x33330001ULL;
    g_mock_dev_storage.client.device = (VkDevice)c_dev;
    g_mock_dev_storage.physical_device = &g_mock_phys;
    g_mock_dev_storage.extensions.has_VK_KHR_external_memory_win32 = 1;
    g_mock_dev_storage.extensions.has_VK_KHR_map_memory2 = 1;
    g_mock_dev_storage.p_vkCreateCommandPool = mock_vkCreateCommandPool;
    g_mock_dev_storage.p_vkDestroyCommandPool = mock_vkDestroyCommandPool;
    g_mock_dev_storage.p_vkResetCommandPool = mock_vkResetCommandPool;
    g_mock_dev_storage.p_vkAllocateCommandBuffers = mock_vkAllocateCommandBuffers;
    g_mock_dev_storage.p_vkFreeCommandBuffers = mock_vkFreeCommandBuffers;
    g_mock_dev_storage.p_vkMapMemory2 = mock_vkMapMemory2KHR;
    g_mock_dev_storage.p_vkUnmapMemory2 = mock_vkUnmapMemory2KHR;
    g_mock_dev_storage.p_vkGetDeviceFaultInfoEXT = mock_vkGetDeviceFaultInfoEXT;

    g_mock_queue.host.queue = (VkQueue)0x44440001ULL;
    g_mock_queue.client.queue = (VkQueue)c_queue;
    g_mock_queue.device = &g_mock_dev_storage;

    g_mock_mem.host.device_memory = (VkDeviceMemory)0x99990001ULL;
    g_mock_mem.client.device_memory = (VkDeviceMemory)&g_mock_mem;

    g_vk_funcs.host_extensions.has_VK_KHR_win32_surface = 1;
    g_vk_funcs.client_extensions.has_VK_KHR_win32_surface = 1;
    g_vk_funcs.p_vkCreateInstance = mock_vkCreateInstance;
    g_vk_funcs.p_vkCreateDevice = mock_vkCreateDevice;
    g_vk_funcs.p_vkGetDeviceQueue = mock_vkGetDeviceQueue;
    g_vk_funcs.p_vkCreateWin32SurfaceKHR = mock_vkCreateWin32SurfaceKHR;
    g_vk_funcs.p_vkGetMemoryWin32HandleKHR = mock_vkGetMemoryWin32HandleKHR;
    g_vk_funcs.p_vkMapMemory = mock_vkMapMemory;
    g_vk_funcs.p_vkUnmapMemory = mock_vkUnmapMemory;
    g_vk_funcs.p_vkMapMemory2KHR = mock_vkMapMemory2KHR;
    g_vk_funcs.p_vkUnmapMemory2KHR = mock_vkUnmapMemory2KHR;
    g_vk_funcs.p_vkGetInstanceProcAddr = mock_vkGetInstanceProcAddr;
    g_vk_funcs.p_vkGetDeviceProcAddr = mock_vkGetDeviceProcAddr;

    g_vk_rec.client_inst_handle = (VkInstance)c_inst;
    g_vk_rec.client_phys_handle = (VkPhysicalDevice)c_phys;
    g_vk_rec.client_dev_handle = (VkDevice)c_dev;
    g_vk_rec.client_queue_handle = (VkQueue)c_queue;

    *inst32_out = guest_off + 0x1000u;
    *phys32_out = guest_off + 0x2000u;
    *dev32_out = guest_off + 0x3000u;
    *queue32_out = guest_off + 0x4000u;
}

typedef struct
{
    VkStructureType sType;
    PTR32 pNext;
    VkInstanceCreateFlags flags;
    PTR32 pApplicationInfo;
    uint32_t enabledLayerCount;
    PTR32 ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    PTR32 ppEnabledExtensionNames;
} VkInstanceCreateInfo32_t;

typedef struct
{
    VkStructureType sType;
    PTR32 pNext;
    VkWin32SurfaceCreateFlagsKHR flags;
    PTR32 hinstance;
    PTR32 hwnd;
} VkWin32SurfaceCreateInfoKHR32_t;

typedef struct
{
    VkStructureType sType;
    PTR32 pNext;
    VkDeviceMemory DECLSPEC_ALIGN(8) memory;
    VkExternalMemoryHandleTypeFlagBits handleType;
} VkMemoryGetWin32HandleInfoKHR32_t;

typedef struct
{
    VkStructureType sType;
    PTR32 pNext;
    VkCommandPoolCreateFlags flags;
    uint32_t queueFamilyIndex;
} VkCommandPoolCreateInfo32_t;

typedef struct
{
    VkStructureType sType;
    PTR32 pNext;
    VkCommandPool DECLSPEC_ALIGN(8) commandPool;
    VkCommandBufferLevel level;
    uint32_t commandBufferCount;
} VkCommandBufferAllocateInfo32_t;

typedef struct
{
    VkStructureType sType;
    PTR32 pNext;
    VkMemoryMapFlags flags;
    VkDeviceMemory DECLSPEC_ALIGN(8) memory;
    VkDeviceSize DECLSPEC_ALIGN(8) offset;
    VkDeviceSize DECLSPEC_ALIGN(8) size;
} VkMemoryMapInfo32_t;

typedef struct
{
    VkStructureType sType;
    PTR32 pNext;
    uint32_t addressInfoCount;
    uint32_t vendorInfoCount;
    VkDeviceSize DECLSPEC_ALIGN(8) vendorBinarySize;
} VkDeviceFaultCountsEXT32_t;

#define CHECK(cond) do { if (!(cond)) { fprintf( stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond ); exit(1); } } while (0)

int main( void )
{
    const uint32_t LOW_OFF = 0x10000000u;
    const uint32_t WIN_OFF = 0x00100000u;
    WINDOW_BASE = reserve_test_window();
    void *low_mem = map_test_region((void *)(uintptr_t)LOW_OFF, 0x200000);
    void *win_mem = map_test_region((void *)(uintptr_t)(WINDOW_BASE + WIN_OFF), 0x200000);
    void *win_tail = map_test_region((void *)(uintptr_t)(WINDOW_BASE + 0xFFFF0000u), 0x10000);
    void *outside_mem = map_test_region(NULL, 0x10000);
    CHECK( win_mem != MAP_FAILED && win_tail != MAP_FAILED && outside_mem != MAP_FAILED );

    /* ==================== 1. IDENTITY MODE ==================== */
    set_identity_layout();
    if (low_mem != MAP_FAILED)
    {
        PTR32 inst32, phys32, dev32, queue32;
        init_mock_vk_driver( low_mem, LOW_OFF, &inst32, &phys32, &dev32, &queue32 );

        struct { UINT64 cb1; UINT64 cb2; ULONG extensions; } init_p = { 0x11, 0x22, LOW_OFF + 0x6000u };
        CHECK( __wine_unix_call_wow64_funcs[unix_init]( &init_p ) == STATUS_SUCCESS );

        /* Identity vkMapMemory */
        reset_vk_rec();
        g_vk_rec.next_map_ptr = (char *)low_mem + 0x10000;
        PTR32 *ppdata = (PTR32 *)((char *)low_mem + 0x7000);
        struct { PTR32 device; VkDeviceMemory DECLSPEC_ALIGN(8) memory; VkDeviceSize DECLSPEC_ALIGN(8) offset;
                 VkDeviceSize DECLSPEC_ALIGN(8) size; VkMemoryMapFlags flags; PTR32 ppData; VkResult result; } mm = {
            dev32, (VkDeviceMemory)&g_mock_mem, 0, 128, 0, LOW_OFF + 0x7000u, VK_ERROR_UNKNOWN
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkMapMemory]( &mm ) == STATUS_SUCCESS );
        CHECK( mm.result == VK_SUCCESS && *ppdata == LOW_OFF + 0x10000u );

        /* Identity unadapted entry preserves original behavior */
        reset_vk_rec();
        VkDeviceFaultCountsEXT32_t *fc = (VkDeviceFaultCountsEXT32_t *)((char *)low_mem + 0x7100);
        memset( fc, 0, sizeof(*fc) );
        fc->sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT;
        struct { PTR32 device; PTR32 pFaultCounts; PTR32 pFaultInfo; VkResult result; } df = {
            dev32, LOW_OFF + 0x7100u, 0, VK_ERROR_UNKNOWN
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkGetDeviceFaultInfoEXT]( &df ) == STATUS_SUCCESS );
        CHECK( g_vk_rec.get_fault_calls == 1 && df.result == VK_SUCCESS );
    }
    puts(low_mem == MAP_FAILED ? "[winevulkan] SKIP low identity mapping (unavailable)" : "[winevulkan] identity mode tests PASSED");

    /* ==================== 2. WINDOW MODE ==================== */
    set_window_layout( 1 );
    {
        PTR32 inst32, phys32, dev32, queue32;
        init_mock_vk_driver( win_mem, WIN_OFF, &inst32, &phys32, &dev32, &queue32 );

        /* 2a. wow64_init_vulkan */
        struct { UINT64 cb1; UINT64 cb2; ULONG extensions; } init_p = { 0x11, 0x22, WIN_OFF + 0x6000u };
        CHECK( __wine_unix_call_wow64_funcs[unix_init]( &init_p ) == STATUS_SUCCESS );

        /* 2b. is_available_{instance,device}_function32 */
        strcpy( (char *)win_mem + 0x6200, "vkCreateWin32SurfaceKHR" );
        struct { PTR32 instance; PTR32 name; } avail_i = { inst32, WIN_OFF + 0x6200u };
        CHECK( __wine_unix_call_wow64_funcs[unix_is_available_instance_function]( &avail_i ) == TRUE );
        strcpy( (char *)win_mem + 0x6240, "vkGetMemoryWin32HandleKHR" );
        struct { PTR32 device; PTR32 name; } avail_d = { dev32, WIN_OFF + 0x6240u };
        CHECK( __wine_unix_call_wow64_funcs[unix_is_available_device_function]( &avail_d ) == TRUE );

        /* 2c. vkCreateInstance: decodes pCreateInfo, reverse-encodes pInstance */
        reset_vk_rec();
        VkInstanceCreateInfo32_t *ici = (VkInstanceCreateInfo32_t *)((char *)win_mem + 0x7000);
        memset( ici, 0, sizeof(*ici) );
        ici->sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        PTR32 *out_inst = (PTR32 *)((char *)win_mem + 0x7100);
        *out_inst = inst32;
        struct { PTR32 pCreateInfo; PTR32 pAllocator; PTR32 pInstance; VkResult result; } ci = {
            WIN_OFF + 0x7000u, 0, WIN_OFF + 0x7100u, VK_ERROR_UNKNOWN
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkCreateInstance]( &ci ) == STATUS_SUCCESS );
        CHECK( ci.result == VK_SUCCESS && g_vk_rec.create_inst_calls == 1 && *out_inst == inst32 );

        /* 2d. vkEnumeratePhysicalDevices: reverse-encodes dispatchable array */
        uint32_t *pd_count = (uint32_t *)((char *)win_mem + 0x7200);
        PTR32 *pd_arr = (PTR32 *)((char *)win_mem + 0x7210);
        *pd_count = 1; *pd_arr = 0;
        struct { PTR32 instance; PTR32 pCount; PTR32 pDevs; VkResult result; } epd = {
            inst32, WIN_OFF + 0x7200u, WIN_OFF + 0x7210u, VK_ERROR_UNKNOWN
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkEnumeratePhysicalDevices]( &epd ) == STATUS_SUCCESS );
        CHECK( epd.result == VK_SUCCESS && *pd_count == 1 && *pd_arr == phys32 );

        /* 2e. vkGetDeviceQueue: reverse-encodes queue handle */
        reset_vk_rec();
        PTR32 *out_q = (PTR32 *)((char *)win_mem + 0x7280);
        *out_q = 0;
        struct { PTR32 device; uint32_t family; uint32_t idx; PTR32 pQueue; } gdq = {
            dev32, 0, 0, WIN_OFF + 0x7280u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkGetDeviceQueue]( &gdq ) == STATUS_SUCCESS );
        CHECK( g_vk_rec.get_queue_calls == 1 && *out_q == queue32 );

        /* 2f. vkCreateWin32SurfaceKHR: raw HINSTANCE & HWND NOT shifted by B! */
        reset_vk_rec();
        VkWin32SurfaceCreateInfoKHR32_t *sci = (VkWin32SurfaceCreateInfoKHR32_t *)((char *)win_mem + 0x7300);
        memset( sci, 0, sizeof(*sci) );
        sci->sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
        sci->hinstance = 0x00400000u;
        sci->hwnd = 0x00020102u;
        VkSurfaceKHR *out_surf = (VkSurfaceKHR *)((char *)win_mem + 0x7340);
        *out_surf = 0;
        struct { PTR32 instance; PTR32 pCreateInfo; PTR32 pAllocator; PTR32 pSurface; VkResult result; } cws = {
            inst32, WIN_OFF + 0x7300u, 0, WIN_OFF + 0x7340u, VK_ERROR_UNKNOWN
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkCreateWin32SurfaceKHR]( &cws ) == STATUS_SUCCESS );
        CHECK( cws.result == VK_SUCCESS && g_vk_rec.create_win32_surface_calls == 1 );
        CHECK( g_vk_rec.surface_hinst == (HINSTANCE)(UINT_PTR)0x00400000u );
        CHECK( g_vk_rec.surface_hwnd == (HWND)(UINT_PTR)0x00020102u );
        CHECK( *out_surf == (VkSurfaceKHR)0x55556666ULL );

        /* 2g. vkGetMemoryWin32HandleKHR: decoded output slot, raw Win32 HANDLE value! */
        reset_vk_rec();
        VkMemoryGetWin32HandleInfoKHR32_t *ghi = (VkMemoryGetWin32HandleInfoKHR32_t *)((char *)win_mem + 0x7400);
        memset( ghi, 0, sizeof(*ghi) );
        ghi->sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
        ghi->memory = (VkDeviceMemory)&g_mock_mem;
        ghi->handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
        PTR32 *out_handle = (PTR32 *)((char *)win_mem + 0x7440);
        *out_handle = 0;
        struct { PTR32 device; PTR32 pInfo; PTR32 pHandle; VkResult result; } gmh = {
            dev32, WIN_OFF + 0x7400u, WIN_OFF + 0x7440u, VK_ERROR_UNKNOWN
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkGetMemoryWin32HandleKHR]( &gmh ) == STATUS_SUCCESS );
        CHECK( gmh.result == VK_SUCCESS && g_vk_rec.get_win32_handle_calls == 1 && *out_handle == 0x00001234u );

        /* 2h. VkCommandPool guest32 pointer translation (Create / Allocate / Reset / Free / Destroy) */
        reset_vk_rec();
        PTR32 pool_guest = WIN_OFF + 0x8000u;
        struct vk_command_pool *pool_host = (struct vk_command_pool *)((char *)win_mem + 0x8000);
        memset( pool_host, 0, sizeof(*pool_host) );
        VkCommandPoolCreateInfo32_t *cpci = (VkCommandPoolCreateInfo32_t *)((char *)win_mem + 0x8100);
        memset( cpci, 0, sizeof(*cpci) );
        cpci->sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        VkCommandPool *out_pool = (VkCommandPool *)((char *)win_mem + 0x8140);
        *out_pool = (VkCommandPool)pool_guest;
        struct { PTR32 device; PTR32 pCreateInfo; PTR32 pAllocator; PTR32 pCommandPool; VkResult result; } ccp = {
            dev32, WIN_OFF + 0x8100u, 0, WIN_OFF + 0x8140u, VK_ERROR_UNKNOWN
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkCreateCommandPool]( &ccp ) == STATUS_SUCCESS );
        CHECK( ccp.result == VK_SUCCESS && g_vk_rec.create_cmd_pool_calls == 1 );
        CHECK( ((struct vulkan_object *)(uintptr_t)pool_host->obj.unix_handle)->host_handle == 0x77770001ULL );

        /* ResetCommandPool with guest32 VkCommandPool handle */
        struct { PTR32 device; VkCommandPool DECLSPEC_ALIGN(8) commandPool; VkCommandPoolResetFlags flags; VkResult result; } rcp = {
            dev32, (VkCommandPool)pool_guest, 0, VK_ERROR_UNKNOWN
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkResetCommandPool]( &rcp ) == STATUS_SUCCESS );
        CHECK( rcp.result == VK_SUCCESS && g_vk_rec.reset_cmd_pool_calls == 1 );

        /* Out-of-range VkCommandPool handle -> STATUS_ACCESS_VIOLATION! */
        rcp.commandPool = (VkCommandPool)UINT64_C(0x100000000);
        CHECK( __wine_unix_call_wow64_funcs[unix_vkResetCommandPool]( &rcp ) == STATUS_ACCESS_VIOLATION );

        /* AllocateCommandBuffers & FreeCommandBuffers */
        VkCommandBufferAllocateInfo32_t *cbai = (VkCommandBufferAllocateInfo32_t *)((char *)win_mem + 0x8200);
        memset( cbai, 0, sizeof(*cbai) );
        cbai->sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai->commandPool = (VkCommandPool)pool_guest;
        cbai->level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai->commandBufferCount = 1;
        PTR32 cmdbuf_guest = WIN_OFF + 0x8300u;
        struct VkCommandBuffer_T *cmdbuf_host = (struct VkCommandBuffer_T *)((char *)win_mem + 0x8300);
        memset( cmdbuf_host, 0, sizeof(*cmdbuf_host) );
        PTR32 *cb_arr = (PTR32 *)((char *)win_mem + 0x8280);
        cb_arr[0] = cmdbuf_guest;
        struct { PTR32 device; PTR32 pAllocInfo; PTR32 pCmdBufs; VkResult result; } acb = {
            dev32, WIN_OFF + 0x8200u, WIN_OFF + 0x8280u, VK_ERROR_UNKNOWN
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkAllocateCommandBuffers]( &acb ) == STATUS_SUCCESS );
        CHECK( acb.result == VK_SUCCESS && g_vk_rec.alloc_cmd_buf_calls == 1 );
        CHECK( cb_arr[0] == cmdbuf_guest && ((struct vulkan_object *)(uintptr_t)cmdbuf_host->obj.unix_handle)->host_handle == 0x88880000ULL );

        struct { PTR32 device; VkCommandPool DECLSPEC_ALIGN(8) commandPool; uint32_t count; PTR32 pCmdBufs; } fcb = {
            dev32, (VkCommandPool)pool_guest, 1, WIN_OFF + 0x8280u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkFreeCommandBuffers]( &fcb ) == STATUS_SUCCESS );
        CHECK( g_vk_rec.free_cmd_buf_calls == 1 );

        struct { PTR32 device; VkCommandPool DECLSPEC_ALIGN(8) commandPool; PTR32 pAllocator; } dcp = {
            dev32, (VkCommandPool)pool_guest, 0
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_vkDestroyCommandPool]( &dcp ) == STATUS_SUCCESS );
        CHECK( g_vk_rec.destroy_cmd_pool_calls == 1 );

        /* 2i. vkMapMemory & vkMapMemory2 & vkMapMemory2KHR full-span reverse encoding! */
        PTR32 *ppdata = (PTR32 *)((char *)win_mem + 0x9000);
        struct { PTR32 device; VkDeviceMemory DECLSPEC_ALIGN(8) memory; VkDeviceSize DECLSPEC_ALIGN(8) offset;
                 VkDeviceSize DECLSPEC_ALIGN(8) size; VkMemoryMapFlags flags; PTR32 ppData; VkResult result; } mm = {
            dev32, (VkDeviceMemory)&g_mock_mem, 0, 256, 0, WIN_OFF + 0x9000u, VK_ERROR_UNKNOWN
        };

        /* In-window full span -> succeeds & returns guest32 offset */
        reset_vk_rec();
        g_vk_rec.next_map_ptr = (char *)win_mem + 0x30000;
        *ppdata = 0;
        CHECK( __wine_unix_call_wow64_funcs[unix_vkMapMemory]( &mm ) == STATUS_SUCCESS );
        CHECK( mm.result == VK_SUCCESS && *ppdata == WIN_OFF + 0x30000u && g_vk_rec.unmap_mem_calls == 0 );

        /* Starts inside window (guest_end - 16) but size=32 crosses guest_end -> unmaps & VK_ERROR_MEMORY_MAP_FAILED! */
        reset_vk_rec();
        g_vk_rec.next_map_ptr = (char *)win_tail + 0xFFF0;
        mm.size = 32;
        *ppdata = 0xDEADBEEFu;
        CHECK( __wine_unix_call_wow64_funcs[unix_vkMapMemory]( &mm ) == STATUS_SUCCESS );
        CHECK( mm.result == VK_ERROR_MEMORY_MAP_FAILED && *ppdata == 0u && g_vk_rec.unmap_mem_calls == 1 );

        /* Out-of-window host mapping -> unmaps & VK_ERROR_MEMORY_MAP_FAILED! */
        reset_vk_rec();
        g_vk_rec.next_map_ptr = outside_mem;
        mm.size = 64;
        *ppdata = 0xDEADBEEFu;
        CHECK( __wine_unix_call_wow64_funcs[unix_vkMapMemory]( &mm ) == STATUS_SUCCESS );
        CHECK( mm.result == VK_ERROR_MEMORY_MAP_FAILED && *ppdata == 0u && g_vk_rec.unmap_mem_calls == 1 );

        /* vkMapMemory2KHR: in-window OK, out-of-window fails + unmaps, non-NULL pNext -> STATUS_NOT_SUPPORTED */
        VkMemoryMapInfo32_t *mmi = (VkMemoryMapInfo32_t *)((char *)win_mem + 0x9100);
        memset( mmi, 0, sizeof(*mmi) );
        mmi->sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR;
        mmi->memory = (VkDeviceMemory)&g_mock_mem;
        mmi->offset = 0;
        mmi->size = 64;
        struct { PTR32 device; PTR32 pMemoryMapInfo; PTR32 ppData; VkResult result; } mm2 = {
            dev32, WIN_OFF + 0x9100u, WIN_OFF + 0x9000u, VK_ERROR_UNKNOWN
        };
        reset_vk_rec();
        g_vk_rec.next_map_ptr = (char *)win_mem + 0x31000;
        *ppdata = 0;
        CHECK( __wine_unix_call_wow64_funcs[unix_vkMapMemory2KHR]( &mm2 ) == STATUS_SUCCESS );
        CHECK( mm2.result == VK_SUCCESS && *ppdata == WIN_OFF + 0x31000u );

        reset_vk_rec();
        g_vk_rec.next_map_ptr = outside_mem;
        *ppdata = 0xCAFEBABEu;
        CHECK( __wine_unix_call_wow64_funcs[unix_vkMapMemory2]( &mm2 ) == STATUS_SUCCESS );
        CHECK( mm2.result == VK_ERROR_MEMORY_MAP_FAILED && *ppdata == 0u && g_vk_rec.unmap_mem2_calls == 1 );

        reset_vk_rec();
        mmi->pNext = WIN_OFF + 0x9200u;
        CHECK( __wine_unix_call_wow64_funcs[unix_vkMapMemory2KHR]( &mm2 ) == STATUS_NOT_SUPPORTED );
        CHECK( g_vk_rec.map_mem2_calls == 0 );

        /* 2j. Cyclic pNext chain -> STATUS_ACCESS_VIOLATION without calling driver! */
        reset_vk_rec();
        ici->pNext = WIN_OFF + 0x7000u; /* self-cycle! */
        CHECK( __wine_unix_call_wow64_funcs[unix_vkCreateInstance]( &ci ) == STATUS_ACCESS_VIOLATION );
        CHECK( g_vk_rec.create_inst_calls == 0 );
        ici->pNext = 0;

        /* 2k. Unadapted entries in window mode -> STATUS_NOT_SUPPORTED without calling driver! */
        reset_vk_rec();
        struct { PTR32 device; PTR32 pFaultCounts; PTR32 pFaultInfo; VkResult result; } df = {
            dev32, WIN_OFF + 0x9300u, 0, VK_ERROR_UNKNOWN
        };
        struct sockaddr_un address = {.sun_family = AF_UNIX};
        char dir[] = "/tmp/umeshu-vk-XXXXXX";
        int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
        CHECK(fd >= 0 && mkdtemp(dir));
        snprintf(address.sun_path, sizeof(address.sun_path), "%s/diag", dir);
        CHECK(!bind(fd, (struct sockaddr *)&address, sizeof(address)));
        CHECK(!setenv(UMESHU_DIAGNOSTIC_SOCKET_ENV, address.sun_path, 1));
        /* The corresponding PE entry terminates the process on failure.
         * Require the exact command and modes in a single datagram. */
#define CHECK_UNSUPPORTED(command) do { \
    struct umeshu_diagnostic event; \
    CHECK(__wine_unix_call_wow64_funcs[unix_##command](&df) == STATUS_NOT_SUPPORTED); \
    CHECK(recv(fd, &event, sizeof(event), MSG_DONTWAIT) == sizeof(event)); \
    CHECK(event.magic == UMESHU_DIAGNOSTIC_MAGIC && event.version == UMESHU_DIAGNOSTIC_VERSION); \
    CHECK(event.kind == UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE && event.status == STATUS_NOT_SUPPORTED); \
    CHECK(event.flags == (UMESHU_DIAG_GUEST_32 | UMESHU_DIAG_GUEST_WINDOW | UMESHU_DIAG_GUEST_RELOCATED)); \
    CHECK(!event.address && !strcmp(event.module, "thunk32_" #command)); \
    CHECK(!strcmp(event.detail, "guest_bridge_unsupported")); \
    CHECK(recv(fd, &event, sizeof(event), MSG_DONTWAIT) < 0 && errno == EAGAIN); \
} while (0)
        CHECK_UNSUPPORTED(vkGetDeviceFaultInfoEXT);
        CHECK(!g_vk_rec.get_fault_calls);
        CHECK_UNSUPPORTED(vkGetDescriptorSetHostMappingVALVE);
        CHECK_UNSUPPORTED(vkCreateDataGraphPipelinesARM);
        CHECK_UNSUPPORTED(vkCopyMemoryToImage);
        CHECK_UNSUPPORTED(vkBuildAccelerationStructuresKHR);
        CHECK_UNSUPPORTED(vkCreateDeferredOperationKHR);
        CHECK_UNSUPPORTED(vkCmdSetCheckpointNV);
#undef CHECK_UNSUPPORTED
        unsetenv(UMESHU_DIAGNOSTIC_SOCKET_ENV);
        close(fd);
        unlink(address.sun_path);
        rmdir(dir);
        puts("PASS Vulkan fatal Unix call diagnostics, no host pointers, one event per failure");

        /* 2l. ABI mismatch / invalid layout rejected */
        g_layout_status = STATUS_REVISION_MISMATCH;
        CHECK( __wine_unix_call_wow64_funcs[unix_vkMapMemory]( &mm ) == STATUS_REVISION_MISMATCH );
        g_layout_status = STATUS_SUCCESS;
        g_layout.guest_bits = 64;
        CHECK( __wine_unix_call_wow64_funcs[unix_vkMapMemory]( &mm ) == STATUS_INVALID_PARAMETER );
    }
    printf( "[winevulkan] window mode + cmdpool + map_memory + pNext + unadapted + ABI tests PASSED\n" );
    return 0;
}
