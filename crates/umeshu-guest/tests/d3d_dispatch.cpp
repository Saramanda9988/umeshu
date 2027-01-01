// Exercise the actual Wine entry tables and COM implementations of both
// bridges. The local fixture observes calls, without requiring a GPU.
#include "d3d_test.hpp"
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <sys/mman.h>
#include <unistd.h>

static umeshu_guest_layout_v1 layout;
static wine_unixlib_entry_t dispatch;
static void* fixture;

extern "C" __attribute__((visibility("default")))
int32_t __wine_umeshu_guest_layout(umeshu_guest_layout_v1* out, uint32_t n, uint32_t abi) {
    assert(out && n == sizeof(layout) && abi == UMESHU_GUEST_ABI_VERSION);
    *out = layout;
    return 0;
}

template<typename T>
static T hook(const char* name) {
    auto fn = reinterpret_cast<T>(dlsym(fixture, name));
    assert(fn);
    return fn;
}

template<typename T>
static int32_t invoke(uint32_t op, T& p) {
    p.hdr.abi_version = test_version;
    p.hdr.opcode = op;
    p.hdr.struct_size = sizeof(p);
    assert(dispatch(&p) == WINE_STATUS_SUCCESS);
    return p.hdr.hresult;
}

static void release(uint64_t handle) {
    Ref r{};
    r.handle = handle;
    assert(invoke(OP(RELEASE), r) == 0);
}

static void check_d3d9(uint8_t* host, uint64_t guest) {
    umeshu_d3d9_create_params_t create{};
    create.sdk_version = 32;
    assert(invoke(OP(D3D9_CREATE), create) == 0 && create.out_d3d9);
    umeshu_d3d9_create_device_params_t dev{};
    dev.d3d9 = create.out_d3d9;
    dev.focus_window = 0x102030;
    dev.present_params.device_window = 0x223344;
    dev.present_params.windowed = 1;
    assert(invoke(OP(D3D9_CREATE_DEVICE), dev) == 0 && dev.out_device);
    uint64_t focus = 0, window = 0;
    hook<void (*)(uint64_t*, uint64_t*, uint64_t*)>("fixture_get_hwnds")(&focus, &window, nullptr);
    assert(focus == dev.focus_window && window == dev.present_params.device_window);

    // The bytecode pointer is a guest address. Only the bytecode's complete
    // span may be dereferenced. Handles and stream offsets retain their value.
    const std::array<uint32_t, 3> shader{0xfffe0200u, 0u, 0x0000ffffu};
    std::memcpy(host, shader.data(), sizeof(shader));
    umeshu_d3d9_create_shader_params_t vs{};
    vs.device = dev.out_device;
    vs.bytecode_ptr = guest;
    vs.bytecode_dwords = shader.size();
    assert(invoke(OP(D3D9_DEV_CREATE_VS), vs) == 0 && vs.out_shader);
    std::array<uint32_t, 3> seen{};
    auto tokens = hook<size_t (*)(uint32_t*, size_t)>("fixture_copy_last_vs_tokens");
    assert(tokens(seen.data(), seen.size()) == seen.size() && seen == shader);
    release(vs.out_shader);
    vs.bytecode_dwords = 2;
    assert(invoke(OP(D3D9_DEV_CREATE_VS), vs) < 0);
    vs.bytecode_dwords = 3;
    vs.bytecode_ptr = layout.base ? UINT32_MAX - 3 : UMESHU_GUEST_SHARED_ADDRESS + 4092;
    assert(invoke(OP(D3D9_DEV_CREATE_VS), vs) < 0);

    umeshu_d3d9_draw_up_params_t up{};
    up.device = dev.out_device;
    up.primitive_type = 4; // D3DPT_TRIANGLELIST
    up.primitive_count = 1;
    up.vertex_stride = 4;
    up.vertex_data_ptr = guest;
    assert(invoke(OP(D3D9_DEV_DRAW_PRIMITIVE_UP), up) == 0);
    std::array<uint8_t, 12> vertices{};
    auto drawn = hook<size_t (*)(uint8_t*, size_t, uint8_t*, size_t)>("fixture_copy_last_draw_up");
    assert(drawn(vertices.data(), vertices.size(), nullptr, 0) == vertices.size());
    assert(!std::memcmp(vertices.data(), host, vertices.size()));
    up.vertex_data_ptr = vs.bytecode_ptr;
    assert(invoke(OP(D3D9_DEV_DRAW_PRIMITIVE_UP), up) < 0);

    // A resource lock inside the window returns a guest address. Forced
    // staging must copy only the locked range and reject late writes.
    auto set_bits = hook<void (*)(void*, int32_t)>("fixture_set_next_d3d9_bits");
    set_bits(host + 256, 0);
    umeshu_d3d9_create_buffer_params_t vb{};
    vb.device = dev.out_device;
    vb.length = 96;
    assert(invoke(OP(D3D9_DEV_CREATE_VERTEX_BUFFER), vb) == 0 && vb.out_buffer);
    umeshu_d3d9_set_stream_source_params_t source{};
    source.device = dev.out_device;
    source.vb = vb.out_buffer;
    source.stream_number = 2;
    source.offset_in_bytes = 12;
    source.stride = 24;
    assert(invoke(OP(D3D9_DEV_SET_STREAM_SOURCE), source) == 0);
    source.vb = dev.out_device;
    assert(invoke(OP(D3D9_DEV_SET_STREAM_SOURCE), source) < 0);
    umeshu_d3d9_set_object_params_t indices{};
    indices.device = dev.out_device;
    assert(invoke(OP(D3D9_DEV_SET_INDICES), indices) == 0);
    indices.object = vb.out_buffer;
    assert(invoke(OP(D3D9_DEV_SET_INDICES), indices) < 0);
    umeshu_d3d9_buf_lock_params_t lock{};
    lock.buffer = vb.out_buffer;
    lock.offset_to_lock = 8;
    lock.size_to_lock = 16;
    assert(invoke(OP(D3D9_BUF_LOCK), lock) == 0);
    assert(!lock.used_bounce && lock.direct_ptr == guest + 264);
    umeshu_d3d9_unlock_rect_params_t unlock{};
    unlock.object = vb.out_buffer;
    assert(invoke(OP(D3D9_BUF_UNLOCK), unlock) == 0);
    lock.force_bounce = 1;
    lock.bounce_ptr = guest + 512;
    lock.bounce_capacity = 16;
    for (unsigned mode = 0; mode < 3; ++mode) {
        std::memset(host + 256, 0x31, 96);
        lock.flags = mode == 1 ? 0x10 : 0; // D3DLOCK_READONLY
        assert(invoke(OP(D3D9_BUF_LOCK), lock) == 0);
        assert(lock.used_bounce && !lock.direct_ptr && host[512] == 0x31);
        std::memset(host + 512, 0x53, 16);
        if (mode == 2) ++layout.generation;
        int32_t hr = invoke(OP(D3D9_BUF_UNLOCK), unlock);
        assert(mode == 2 ? hr < 0 : hr == 0);
        assert(host[263] == 0x31 && host[280] == 0x31);
        assert(host[264] == (mode == 0 ? 0x53 : 0x31));
    }
    assert(hook<uint32_t (*)()>("fixture_d3d9_unlock_count")() == 4);
    release(vb.out_buffer);
    assert(hook<uint32_t (*)()>("fixture_d3d9_live_objects")() == 0);
    release(dev.out_device);
    release(create.out_d3d9);
}

static void check_d3d11(uint8_t* host, uint64_t guest) {
    umeshu_d3d11_create_device_params_t create{};
    create.driver_type = 1;
    create.sdk_version = 7;
    assert(invoke(OP(D3D11_CREATE_DEVICE), create) == 0 && create.out_device && create.out_context);
    umeshu_d3d11_create_buffer_params_t buffer{};
    buffer.device = create.out_device;
    buffer.desc.byte_width = 16;
    buffer.has_initial_data = 1;
    buffer.initial_data.sys_mem_ptr = guest;
    assert(invoke(OP(D3D11_DEVICE_CREATE_BUFFER), buffer) == 0);
    std::array<uint8_t, 16> data{};
    auto uploaded = hook<size_t (*)(uint8_t*, size_t)>("fixture_copy_last_d3d11_buf_init");
    assert(uploaded(data.data(), data.size()) == data.size());
    assert(!std::memcmp(data.data(), host, data.size()));
    release(buffer.out_buffer);
    buffer.initial_data.sys_mem_ptr = layout.base ? UINT32_MAX - 3 : layout.shared_data;
    assert(invoke(OP(D3D11_DEVICE_CREATE_BUFFER), buffer) < 0);
    release(create.out_context);
    release(create.out_device);
}

int main(int argc, char** argv) {
    assert(argc == 3);
    const bool window = !std::strcmp(argv[2], "window");
    setenv("UMESHU_GUEST32_MODE", window ? "window" : "identity", 1);
    setenv("UMESHU_SHARED_DATA_MODE", window ? "fixed" : "relocated", 1);
#ifdef TEST_DXMT
    setenv(TEST_BACKEND, "dxmt", 1);
    for (const auto* key : {"UMESHU_DXMT_NATIVE_WINEMETAL_DYLIB", "UMESHU_DXMT_NATIVE_DXGI_DYLIB",
                            "UMESHU_DXMT_NATIVE_D3D11_DYLIB", "UMESHU_DXMT_NATIVE_D3D10CORE_DYLIB",
                            "UMESHU_DXMT_NATIVE_D3D9_DYLIB", "UMESHU_DXMT_NATIVE_D3D8_DYLIB"}) {
        setenv(key, argv[1], 1);
    }
#else
    setenv(TEST_BACKEND, "dxvk", 1);
    for (const auto* key : {"UMESHU_DXVK_NATIVE_DXGI_SO", "UMESHU_DXVK_NATIVE_D3D11_SO",
                            "UMESHU_DXVK_NATIVE_D3D9_SO", "UMESHU_DXVK_NATIVE_D3D8_SO",
                            "UMESHU_DXVK_NATIVE_D3D10CORE_SO"}) {
        setenv(key, argv[1], 1);
    }
#endif
    fixture = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    assert(fixture);
    auto size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    auto* host = static_cast<uint8_t*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
    assert(host != MAP_FAILED);
    layout = umeshu::guest::makeLegacyIdentityLayout(window ? 32 : 64);
    layout.generation = 9;
    if (window) {
        layout.guest32_mode = UMESHU_GUEST_WINDOW;
        layout.base = uintptr_t(host) & ~(UMESHU_GUEST_WINDOW_SIZE - 1);
        assert(layout.base);
        dispatch = __wine_unix_call_wow64_funcs[0];
    } else {
        layout.shared_data_mode = UMESHU_GUEST_RELOCATED;
        layout.shared_data = UINT64_C(0x10000000000);
        dispatch = __wine_unix_call_funcs[0];
    }
    const uint64_t guest = uintptr_t(host) - layout.base;
    assert(guest && guest + size <= layout.guest_end);
    Ping ping{};
    assert(invoke(OP(PING_INFO), ping) == 0 && ping.backend_type == 1);
    umeshu_d3d8_create_params_t d8{};
    umeshu_d3d10_create_device_params_t d10{};
    assert(invoke(OP(D3D8_CREATE), d8) == E_NOTIMPL);
    assert(invoke(OP(D3D10_CREATE_DEVICE), d10) == E_NOTIMPL);
    assert(!hook<uint32_t (*)()>("fixture_d3d8_create_calls")());
    assert(!hook<uint32_t (*)()>("fixture_d3d10_create_calls")());
    assert(invoke(0xffffffffu, ping) == E_NOTIMPL);
    check_d3d9(host, guest);
    check_d3d11(host, guest);
    assert(munmap(host, size) == 0);
    dlclose(fixture);
    std::printf("%s guest dispatch %s: passed\n", TEST_BACKEND, argv[2]);
}
