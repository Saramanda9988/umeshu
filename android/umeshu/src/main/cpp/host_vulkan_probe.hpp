#ifndef UMESHU_HOST_VULKAN_PROBE_HPP
#define UMESHU_HOST_VULKAN_PROBE_HPP

#include <jni.h>
#include <vulkan/vulkan.h>
#include <dlfcn.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace umeshu_probe {

struct Report {
    bool available = false;
    bool turnip = false;
    bool android_surface = false;
    bool swapchain = false;
    bool external_memory_ahb = false;
    VkPhysicalDeviceProperties device{};
    VkPhysicalDeviceDriverProperties driver{};
    std::string error;
};

struct Library {
    void *handle = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    PFN_vkDestroyInstance destroy = nullptr;

    ~Library() {
        if (instance && destroy) destroy(instance, nullptr);
        if (handle) dlclose(handle);
    }
};

template <typename T, typename Enumerate>
static VkResult enumerate(std::vector<T> &items, Enumerate call) {
    for (int attempt = 0; attempt < 8; ++attempt) {
        uint32_t count = 0;
        VkResult rc = call(&count, nullptr);
        if (rc != VK_SUCCESS) return rc;
        items.resize(count);
        if (!count) return VK_SUCCESS;
        rc = call(&count, items.data());
        if (rc == VK_INCOMPLETE) continue;
        if (rc == VK_SUCCESS) items.resize(count);
        return rc;
    }
    return VK_INCOMPLETE;
}

static bool has_extension(const std::vector<VkExtensionProperties> &extensions, const char *name) {
    return std::any_of(extensions.begin(), extensions.end(), [name](const VkExtensionProperties &ext) {
        return std::strcmp(name, ext.extensionName) == 0;
    });
}

static bool checked(Report &report, const char *operation, VkResult rc) {
    if (rc == VK_SUCCESS) return true;
    report.error = std::string(operation) + " returned VkResult " + std::to_string(rc);
    return false;
}

static void inspect(const char *path, Report &report) {
    Library lib;
    const bool custom_driver = path && path[0];
    lib.handle = dlopen(custom_driver ? path : "libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib.handle) {
        const char *detail = dlerror();
        report.error = detail ? detail : "Vulkan dlopen failed";
        return;
    }
    report.turnip = custom_driver;
    auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib.handle, "vkGetInstanceProcAddr"));
    if (!proc) {
        report.error = "Missing vkGetInstanceProcAddr";
        return;
    }
    auto version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(proc(nullptr, "vkEnumerateInstanceVersion"));
    auto extensions = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        proc(nullptr, "vkEnumerateInstanceExtensionProperties"));
    auto create = reinterpret_cast<PFN_vkCreateInstance>(proc(nullptr, "vkCreateInstance"));
    if (!extensions || !create) {
        report.error = "Missing Vulkan instance creation or extension enumeration entry point";
        return;
    }
    uint32_t api = VK_API_VERSION_1_0;
    if (version && !checked(report, "vkEnumerateInstanceVersion", version(&api))) return;
    std::vector<VkExtensionProperties> names;
    VkResult rc = enumerate(names, [extensions](uint32_t *count, VkExtensionProperties *out) {
        return extensions(nullptr, count, out);
    });
    if (!checked(report, "vkEnumerateInstanceExtensionProperties", rc)) return;
    report.android_surface = has_extension(names, "VK_KHR_android_surface");

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "Umeshu Stage 0";
    app.apiVersion = std::min<uint32_t>(api, VK_API_VERSION_1_2);
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    if (!checked(report, "vkCreateInstance", create(&info, nullptr, &lib.instance))) return;
    lib.destroy = reinterpret_cast<PFN_vkDestroyInstance>(proc(lib.instance, "vkDestroyInstance"));
    if (!lib.destroy) lib.destroy = reinterpret_cast<PFN_vkDestroyInstance>(dlsym(lib.handle, "vkDestroyInstance"));
    auto devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(proc(lib.instance, "vkEnumeratePhysicalDevices"));
    auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        proc(lib.instance, "vkGetPhysicalDeviceProperties"));
    auto device_extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        proc(lib.instance, "vkEnumerateDeviceExtensionProperties"));
    if (!lib.destroy || !devices || !properties || !device_extensions) {
        report.error = "Missing required Vulkan instance entry point";
        return;
    }
    std::vector<VkPhysicalDevice> physical;
    rc = enumerate(physical, [&](uint32_t *count, VkPhysicalDevice *out) {
        return devices(lib.instance, count, out);
    });
    if (!checked(report, "vkEnumeratePhysicalDevices", rc)) return;
    if (physical.empty()) {
        report.error = "No Vulkan physical device";
        return;
    }
    VkPhysicalDevice gpu = physical.front();
    properties(gpu, &report.device);
    rc = enumerate(names, [&](uint32_t *count, VkExtensionProperties *out) {
        return device_extensions(gpu, nullptr, count, out);
    });
    if (!checked(report, "vkEnumerateDeviceExtensionProperties", rc)) return;
    report.swapchain = has_extension(names, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    report.external_memory_ahb = has_extension(names, "VK_ANDROID_external_memory_android_hardware_buffer");
    const uint32_t device_api = std::min(app.apiVersion, report.device.apiVersion);
    if (device_api >= VK_API_VERSION_1_1) {
        auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
            proc(lib.instance, "vkGetPhysicalDeviceProperties2"));
        if (!properties2) {
            report.error = "Missing vkGetPhysicalDeviceProperties2";
            return;
        }
        VkPhysicalDeviceProperties2 props{};
        props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        if (device_api >= VK_API_VERSION_1_2 || has_extension(names, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME)) {
            report.driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
            props.pNext = &report.driver;
        }
        properties2(gpu, &props);
    }
    report.available = true;
}

static std::string quote(const std::string &value) {
    static const char hex[] = "0123456789abcdef";
    std::string result = "\"";
    for (unsigned char c : value) {
        if (c == '"' || c == '\\') result += '\\';
        if (c < 0x20) {
            result += "\\u00";
            result += hex[c >> 4];
            result += hex[c & 15];
        } else {
            result += static_cast<char>(c);
        }
    }
    return result + '"';
}

static const char *boolean(bool value) { return value ? "true" : "false"; }

static std::string json(const Report &r) {
    return std::string("{\"available\":") + boolean(r.available) +
        ",\"deviceName\":" + quote(r.device.deviceName) +
        ",\"vendorId\":" + std::to_string(r.device.vendorID) +
        ",\"deviceId\":" + std::to_string(r.device.deviceID) +
        ",\"apiVersion\":" + std::to_string(r.device.apiVersion) +
        ",\"driverVersion\":" + std::to_string(r.device.driverVersion) +
        ",\"driverName\":" + quote(r.driver.driverName) +
        ",\"driverInfo\":" + quote(r.driver.driverInfo) +
        ",\"hasAndroidSurface\":" + boolean(r.android_surface) +
        ",\"hasSwapchain\":" + boolean(r.swapchain) +
        ",\"hasExternalMemoryAhb\":" + boolean(r.external_memory_ahb) +
        ",\"turnipLoaded\":" + boolean(r.turnip) +
        ",\"error\":" + (r.error.empty() ? "null" : quote(r.error)) + "}";
}

}  // namespace umeshu_probe

extern "C" JNIEXPORT jstring JNICALL
Java_io_umeshu_runtime_UmeshuHostBridge_nativeProbeVulkan(JNIEnv *env, jobject, jstring turnip_path) {
    // Vulkan reports UTF-8. JNI's modified UTF-8 has a different encoding for supplementary characters.
    jclass string_type = env->FindClass("java/lang/String");
    if (!string_type) return nullptr;
    jstring utf8 = env->NewStringUTF("UTF-8");
    if (!utf8) return nullptr;
    std::string path;
    if (turnip_path) {
        jmethodID encode = env->GetMethodID(string_type, "getBytes", "(Ljava/lang/String;)[B");
        if (!encode) return nullptr;
        auto bytes = static_cast<jbyteArray>(env->CallObjectMethod(turnip_path, encode, utf8));
        if (env->ExceptionCheck() || !bytes) return nullptr;
        const jsize n = env->GetArrayLength(bytes);
        path.resize(n);
        if (n) env->GetByteArrayRegion(bytes, 0, n, reinterpret_cast<jbyte *>(&path[0]));
        if (env->ExceptionCheck()) return nullptr;
    }
    umeshu_probe::Report report;
    if (path.find('\0') == std::string::npos) umeshu_probe::inspect(path.c_str(), report);
    else report.error = "NUL in Vulkan library path";
    const std::string text = umeshu_probe::json(report);
    const jsize length = static_cast<jsize>(text.size());
    jbyteArray bytes = env->NewByteArray(length);
    if (!bytes) return nullptr;
    env->SetByteArrayRegion(bytes, 0, length, reinterpret_cast<const jbyte *>(text.data()));
    if (env->ExceptionCheck()) return nullptr;
    jmethodID decode = env->GetMethodID(string_type, "<init>", "([BLjava/lang/String;)V");
    return decode ? static_cast<jstring>(env->NewObject(string_type, decode, bytes, utf8)) : nullptr;
}

#endif
