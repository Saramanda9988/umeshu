#ifndef UMESHU_STAGE0_BINDER_HPP
#define UMESHU_STAGE0_BINDER_HPP

#include <android/api-level.h>
#include <android/binder_ibinder.h>
#include <android/binder_ibinder_jni.h>
#include <android/binder_parcel.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>

constexpr char RECEIVER_DESCRIPTOR[] = "io.umeshu.runtime.INativeSurfaceReceiver";
constexpr transaction_code_t TX_DELIVER_NATIVE_WINDOW = FIRST_CALL_TRANSACTION + 1;
constexpr transaction_code_t TX_PING_RENDERER = FIRST_CALL_TRANSACTION + 2;

// Some linker namespaces only expose libnativewindow through an explicit handle.
inline void *window_parcel_symbol(const char *name) {
    if (android_get_device_api_level() < 34) return nullptr;
    if (void *entry = dlsym(RTLD_DEFAULT, name)) return entry;
    struct NativeWindowLibrary {
        void *handle = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
        ~NativeWindowLibrary() { if (handle) dlclose(handle); }
    };
    static NativeWindowLibrary library;
    return library.handle ? dlsym(library.handle, name) : nullptr;
}

inline binder_status_t read_window_parameters(const AParcel *in, int32_t (&values)[5]) {
    for (int32_t &value : values) {
        binder_status_t rc = AParcel_readInt32(in, &value);
        if (rc != STATUS_OK) return rc;
    }
    return STATUS_OK;
}
#endif
