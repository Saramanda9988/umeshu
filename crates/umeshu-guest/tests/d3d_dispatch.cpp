// Exercise the actual Wine entry tables and COM implementations of both
// bridges. The local fixture observes calls, without requiring a GPU.
#include "d3d_test.hpp"
#include "backend_iface.hpp"
#ifdef TEST_DXMT
#include "umeshu_dxmt_d3d10_defs.h"
namespace native10 = umeshu::dxmt_native;
#else
#include "umeshu_dxvk_d3d10_defs.h"
namespace native10 = umeshu::dxvk_native;
#endif
#include "../include/umeshu_guest_d3d10.hpp"
#ifdef TEST_DXMT
#include "umeshu_dxmt_d3d8_defs.h"
#else
#include "umeshu_dxvk_d3d8_defs.h"
#endif
#include "../include/umeshu_guest_d3d8.hpp"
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

static void check_d3d8(uint8_t* host, uint64_t guest) {
    namespace d8 = umeshu::guest::d3d8;
    umeshu::guest::BridgeContext ctx{};
    ctx.layout = layout;
    ctx.window_mode = ctx.translate_guest32 = layout.base != 0;
    ctx.check_guest64_shared = !ctx.window_mode;
    ctx.has_live_owner = true;
    const uint64_t invalid = layout.base ? UINT32_MAX - 3 : UMESHU_GUEST_SHARED_ADDRESS + 4092;
    umeshu_d3d8_create_params_t d8_create{};
    assert(invoke(OP(D3D8_CREATE), d8_create) == UMESHU_D3DERR_NOTAVAILABLE);
    assert(hook<uint32_t (*)()>("fixture_d3d8_create_calls")() == 1);

    // Embedded terminators in declaration constants, DEF and COMMENT payloads
    // are data. The declared lengths must include the actual terminators.
    const DWORD declaration[] = {0x82000000, UINT32_MAX, 0, 0, 0, UINT32_MAX};
    const DWORD program[] = {0xfffe0101, 81, 0xa00f0000, 0xffff, 1, 2, 3, 0x1fffe, 0xffff, 0xffff};
    std::memcpy(host, declaration, sizeof(declaration));
    std::memcpy(host + 64, program, sizeof(program));
    umeshu_d3d8_sized_shader_params_t shader{};
    shader.base.decl_ptr = guest;
    shader.base.func_ptr = guest + 64;
    shader.decl_dwords = std::size(declaration);
    shader.func_dwords = std::size(program);
    const DWORD *decl, *func;
    shader.base.hdr.struct_size = sizeof(shader.base);
    assert(!d8::shader(ctx, shader.base, true, decl, func));
    shader.base.hdr.struct_size = sizeof(shader);
    assert(d8::shader(ctx, shader.base, true, decl, func));
    assert((const void*)decl == host && (const void*)func == host + 64);
    --shader.func_dwords;
    assert(!d8::shader(ctx, shader.base, true, decl, func));
    shader.base.func_ptr = invalid;
    assert(!d8::shader(ctx, shader.base, false, decl, func));
    shader.base.func_ptr = shader.func_dwords = 0;
    assert(d8::shader(ctx, shader.base, true, decl, func) && !func);
    shader.decl_dwords = 2;
    assert(!d8::shader(ctx, shader.base, true, decl, func));

    umeshu_d3d8_draw_params_t up{};
    up.primitive_type = 4;
    up.primitive_count = 1;
    up.vertex_stride = 16;
    up.min_vertex_index = 1;
    up.num_vertices = 3;
    up.vertex_data_ptr = guest;
    up.index_format = UMESHU_D3D8_FMT_INDEX16;
    up.index_data_ptr = guest + 128;
    d8::Draw draw;
    assert(draw.decode(ctx, up, false) && draw.vertices == host && draw.vertex_bytes == 48);
    assert(draw.decode(ctx, up, true) && draw.vertices == host && draw.vertex_bytes == 64);
    assert(draw.indices == host + 128 && draw.index_bytes == 6);
    up.min_vertex_index = UINT32_MAX;
    assert(!draw.decode(ctx, up, true));
    up.min_vertex_index = 0;
    up.index_data_ptr = invalid;
    assert(!draw.decode(ctx, up, true));
    up.primitive_count = UINT32_MAX;
    assert(!draw.decode(ctx, up, false));

    umeshu_d3d8_copy_rects_params_t copy{};
    copy.src_rects_ptr = guest;
    copy.dst_points_ptr = guest + 128;
    copy.rect_count = 2;
    const umeshu_d3d8_rect_t* rects;
    const umeshu_d3d8_point_t* pts;
    assert(d8::copyArrays(ctx, copy, rects, pts));
    assert((const void*)rects == host && (const void*)pts == host + 128);
    copy.dst_points_ptr = invalid;
    assert(!d8::copyArrays(ctx, copy, rects, pts));

    d8::Rows rows{};
    umeshu_d3d8_buf_lock_params_t buffer{};
    buffer.offset_to_lock = 24;
    assert(d8::bufferRows(buffer, 32, rows) && rows.span() == 8);
    buffer.size_to_lock = 9;
    assert(!d8::bufferRows(buffer, 32, rows));
    umeshu_d3d8_lock_rect_params_t lock{};
    uint32_t x, y;
    assert(d8::rectRows(lock, 3, 2, 0x31545844, rows, x, y));
    assert(rows.bytes == 8 && rows.count == 1);
    lock.has_rect = 1;
    lock.rect = {2, 1, 7, 3};
    assert(!d8::rectRows(lock, 6, 3, 21, rows, x, y));
    assert(d8::rectRows(lock, 7, 3, 21, rows, x, y));
    rows.pitch = 32;
    assert(x == 8 && y == 1 && rows.span() == 52);

    struct Counts { std::atomic<unsigned> map_direct{0}, map_bounce{0}; } counters;
    int unlocks = 0;
    auto unlock = [](void* n, uint32_t) -> int32_t { ++*static_cast<int*>(n); return S_OK; };
    auto acquire = [&](void*& bits, d8::Rows&) { bits = host + 256; return S_OK; };
    {
        d8::Locks locks(&unlocks);
        if (layout.base) {
            assert(locks.begin(ctx, 0, lock, rows, counters, acquire, unlock) == S_OK);
            assert(!lock.used_bounce && lock.direct_ptr == guest + 256);
            assert(locks.end(ctx, 0) == S_OK);
            unlocks = 0;
        }
        lock.force_bounce = 1;
        lock.bounce_ptr = guest + 512;
        lock.bounce_capacity = 51;
        assert(locks.begin(ctx, 0, lock, rows, counters, acquire, unlock) == E_OUTOFMEMORY);
        assert(lock.required_bytes == 52 && unlocks == 1);
        lock.bounce_capacity = 52;
        lock.bounce_ptr = UMESHU_GUEST_SHARED_ADDRESS;
        assert(locks.begin(ctx, 0, lock, rows, counters, acquire, unlock) < 0 && unlocks == 2);
        lock.bounce_ptr = guest + 512;
        for (unsigned mode = 0; mode < 3; ++mode) {
            std::memset(host + 256, 1, 64);
            std::memset(host + 512, 2, 64);
            lock.flags = mode == 1 ? UMESHU_D3D8_LOCK_READONLY : 0;
            assert(locks.begin(ctx, 1, lock, rows, counters, acquire, unlock) == S_OK);
            assert(locks.begin(ctx, 1, lock, rows, counters, acquire, unlock) < 0);
            assert(host[512] == 1 && host[532] == 2 && host[563] == 1 && host[564] == 2);
            std::memset(host + 512, 3, 64);
            if (mode == 2) ++ctx.layout.generation;
            const int32_t hr = locks.end(ctx, 1);
            assert(mode == 2 ? hr < 0 : hr == 0);
            assert(host[256] == (mode ? 1 : 3) && host[276] == 1 && host[308] == 1);
        }
        assert(unlocks == 5);
        assert(locks.begin(ctx, 1, lock, rows, counters, acquire, unlock) == S_OK);
    }
    assert(unlocks == 6);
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

// Exercise the same guest translation, map cache and CPU upload code with
// actual high addresses on both backends. No Metal or Vulkan device required.
static void check_d3d10(uint8_t* host, uint64_t guest) {
    using namespace umeshu::guest;
    BridgeContext ctx{};
    ctx.layout = layout;
    ctx.has_live_owner = true;
    ctx.translate_guest32 = ctx.window_mode = layout.guest_bits == 32;
    ctx.check_guest64_shared = layout.guest_bits == 64;
    ctx.origin = ctx.window_mode ? CallOrigin::WineWow64 : CallOrigin::WineNative;
    const auto invalid = ctx.window_mode ? UINT32_MAX - 2 : layout.shared_data;
    native10::HandleTable handles;
    native10::BackendCounters counters;
    auto run = [&](uint32_t opcode, auto& params) {
#ifdef TEST_DXMT
        return native10::dispatchD3D10State(opcode, &params, handles, counters, ctx);
#else
        return native10::dispatchD3D10Mock(opcode, &params, handles, counters, ctx);
#endif
    };

    umeshu_d3d10_create_device_params_t device{};
    assert(run(OP(D3D10_CREATE_DEVICE), device) == S_OK);
    umeshu_d3d10_create_texture2d_params_t texture{};
    texture.device = device.out_device;
    texture.desc = {4, 4, 2, 1, UMESHU_DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, 0, 0, 0, 0};
    texture.initial_data_count = 2;
    texture.initial_data_ptr = guest;
    auto* initial = reinterpret_cast<umeshu_d3d11_subresource_data_t*>(host);
    initial[0] = {guest + 128, 16, 64};
    initial[1] = {invalid, 8, 16};
    assert(run(OP(D3D10_DEVICE_CREATE_TEXTURE2D), texture) == E_INVALIDARG);
    initial[1].sys_mem_ptr = guest + 256;
    initial[1].sys_mem_pitch = 7;
    assert(run(OP(D3D10_DEVICE_CREATE_TEXTURE2D), texture) == E_INVALIDARG);
    initial[1].sys_mem_pitch = 8;
    texture.initial_data_count = 1;
    assert(run(OP(D3D10_DEVICE_CREATE_TEXTURE2D), texture) == E_INVALIDARG);
    texture.initial_data_count = 2;
    std::memset(host + 128, 0x36, 64);
    assert(run(OP(D3D10_DEVICE_CREATE_TEXTURE2D), texture) == S_OK);

    umeshu_d3d10_update_subresource_params_t update{};
    update.context = device.out_device;
    update.dst_resource = texture.out_texture;
    update.has_dst_box = 1;
    update.dst_box = {1, 1, 0, 3, 3, 1};
    update.src_row_pitch = 8;
    update.src_data_ptr = invalid;
    assert(run(OP(D3D10_UPDATE_SUBRESOURCE), update) == E_INVALIDARG);
    update.src_data_ptr = guest + 256;
    std::memset(host + 256, 0x91, 16);
    assert(run(OP(D3D10_UPDATE_SUBRESOURCE), update) == S_OK);
    umeshu_d3d10_map_params_t map{};
    map.resource = texture.out_texture;
    map.map_type = UMESHU_D3D10_MAP_READ_WRITE;
    map.force_bounce = 1;
    assert(run(OP(D3D10_TEX2D_MAP), map) == E_OUTOFMEMORY && map.required_bytes == 64);
    map.bounce_capacity = 64;
    map.bounce_ptr = UMESHU_GUEST_SHARED_ADDRESS;
    assert(run(OP(D3D10_TEX2D_MAP), map) == E_INVALIDARG);
    map.bounce_ptr = guest + 512;
    umeshu_d3d10_unmap_params_t unmap{};
    unmap.resource = texture.out_texture;
    for (unsigned i = 0; i < 3; ++i) {
        assert(run(OP(D3D10_TEX2D_MAP), map) == S_OK);
        assert(map.used_bounce && !map.direct_ptr && map.row_pitch == 16);
        assert(host[512] == (i == 2 ? 0x72 : 0x36));
        assert(host[532] == 0x91 && host[575] == 0x36);
        assert(run(OP(D3D10_TEX2D_MAP), map) == E_INVALIDARG);
        host[512] = 0x72;
        if (!i) ++ctx.layout.generation;
        assert(run(OP(D3D10_TEX2D_UNMAP), unmap) == (i ? S_OK : E_INVALIDARG));
        assert(run(OP(D3D10_TEX2D_UNMAP), unmap) == E_INVALIDARG);
    }

    // A boxed buffer update must preserve both neighbouring ranges. Guest
    // writes to a read-only bounce mapping must never reach the resource.
    umeshu_d3d10_create_buffer_params_t buffer{};
    buffer.device = device.out_device;
    buffer.desc.byte_width = 16;
    buffer.has_initial_data = 1;
    buffer.initial_data.sys_mem_ptr = invalid;
    assert(run(OP(D3D10_DEVICE_CREATE_BUFFER), buffer) == E_INVALIDARG);
    buffer.initial_data.sys_mem_ptr = guest + 128;
    assert(run(OP(D3D10_DEVICE_CREATE_BUFFER), buffer) == S_OK);
    update.dst_resource = buffer.out_buffer;
    update.dst_box = {4, 0, 0, 17, 1, 1};
    assert(run(OP(D3D10_UPDATE_SUBRESOURCE), update) == E_INVALIDARG);
    update.dst_box.right = 12;
    assert(run(OP(D3D10_UPDATE_SUBRESOURCE), update) == S_OK);
    map.resource = unmap.resource = buffer.out_buffer;
    map.map_type = UMESHU_D3D10_MAP_READ;
    for (unsigned i = 0; i < 2; ++i) {
        assert(run(OP(D3D10_BUFFER_MAP), map) == S_OK && map.required_bytes == 16);
        for (unsigned j = 0; j < 16; ++j)
            assert(host[512 + j] == (j >= 4 && j < 12 ? 0x91 : 0x36));
        std::memset(host + 512, 0, 16);
        assert(run(OP(D3D10_BUFFER_UNMAP), unmap) == S_OK);
    }

    umeshu_d3d10_create_input_layout_params_t input{};
    input.device = device.out_device;
    input.elements_ptr = guest + 640;
    input.num_elements = 1;
    input.bytecode_ptr = guest + 128;
    input.bytecode_length = 16;
    auto* elem = reinterpret_cast<umeshu_d3d11_input_element_desc_t*>(host + 640);
    std::memset(elem->semantic_name, 'x', sizeof(elem->semantic_name));
    assert(run(OP(D3D10_DEVICE_CREATE_INPUT_LAYOUT), input) == E_INVALIDARG);
    std::strcpy(elem->semantic_name, "POSITION");
    assert(run(OP(D3D10_DEVICE_CREATE_INPUT_LAYOUT), input) == S_OK);
    input.bytecode_ptr = invalid;
    assert(run(OP(D3D10_DEVICE_CREATE_INPUT_LAYOUT), input) == E_INVALIDARG);

    // A failed mapping and a final release must each unmap the driver
    // exactly once. Releasing a still-mapped object never writes guest data.
    unsigned releases = 0;
    {
        native10::BackendObject obj;
        obj.ptr = &releases;
        obj.deleter = [](void* count) { assert(*static_cast<unsigned*>(count) == 2); };
        auto acquire = [&](void*& data, uint32_t& pitch, uint64_t& bytes) {
            data = host + 128;
            bytes = pitch = 16;
            return S_OK;
        };
        auto close = [](void* count, uint32_t) { ++*static_cast<unsigned*>(count); };
        map.bounce_ptr = invalid;
        assert(d3d10::Maps::map(obj, ctx, map, counters, acquire, close) == E_INVALIDARG);
        assert(releases == 1);
        map.force_bounce = 0;
        assert(d3d10::Maps::map(obj, ctx, map, counters, acquire, close) == S_OK);
        assert(map.direct_ptr == guest + 128 && !map.used_bounce);
    }
    assert(releases == 2);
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
    umeshu_d3d10_create_device_params_t d10{};
    assert(invoke(OP(D3D10_CREATE_DEVICE), d10) == E_INVALIDARG);
    assert(!hook<uint32_t (*)()>("fixture_d3d10_create_calls")());
    assert(invoke(0xffffffffu, ping) == E_NOTIMPL);
    check_d3d8(host, guest);
    check_d3d9(host, guest);
    check_d3d10(host, guest);
    check_d3d11(host, guest);
    assert(munmap(host, size) == 0);
    dlclose(fixture);
    std::printf("%s guest dispatch %s: passed\n", TEST_BACKEND, argv[2]);
}
