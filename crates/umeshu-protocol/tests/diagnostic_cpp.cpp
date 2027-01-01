#include "umeshu_protocol.h"
#include "umeshu_diagnostic_unix.h"

enum test_d3d_opcode : uint32_t {
    TEST_OP_PING_INFO = 1,
    TEST_OP_DXGI_CREATE_FACTORY,
    TEST_OP_DXGI_FACTORY_CREATE_SWAPCHAIN,
    TEST_OP_D3D11_CREATE_DEVICE,
    TEST_OP_D3D10_CREATE_DEVICE,
    TEST_OP_D3D9_CREATE_DEVICE,
    TEST_OP_D3D8_CREATE_DEVICE,
    TEST_OP_D3D8_DEV_CREATE_SWAPCHAIN,
    TEST_OP_DXGI_SWAPCHAIN_PRESENT,
    TEST_OP_D3D9_DEV_PRESENT,
    TEST_OP_D3D9_SC_PRESENT,
    TEST_OP_D3D8_DEV_PRESENT,
    TEST_OP_D3D8_SC_PRESENT
};
#define UMESHU_D3D_OPCODE(name) TEST_OP_##name
#include "umeshu_diagnostic_d3d.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>

static_assert(sizeof(umeshu_diagnostic) == 256, "diagnostic ABI size");
static_assert(alignof(umeshu_diagnostic) == 8, "diagnostic ABI align");
static_assert(offsetof(umeshu_diagnostic, magic) == 0, "magic offset");
static_assert(offsetof(umeshu_diagnostic, version) == 4, "version offset");
static_assert(offsetof(umeshu_diagnostic, kind) == 6, "kind offset");
static_assert(offsetof(umeshu_diagnostic, pid) == 8, "pid offset");
static_assert(offsetof(umeshu_diagnostic, guest_pid) == 12, "guest_pid offset");
static_assert(offsetof(umeshu_diagnostic, guest_tid) == 16, "guest_tid offset");
static_assert(offsetof(umeshu_diagnostic, parent_guest_pid) == 20, "parent_guest_pid offset");
static_assert(offsetof(umeshu_diagnostic, status) == 24, "status offset");
static_assert(offsetof(umeshu_diagnostic, flags) == 28, "flags offset");
static_assert(offsetof(umeshu_diagnostic, address) == 32, "address offset");
static_assert(offsetof(umeshu_diagnostic, module) == 40, "module offset");
static_assert(offsetof(umeshu_diagnostic, detail) == 136, "detail offset");

static_assert(UMESHU_DIAGNOSTIC_MAGIC == 0x47444d55u, "magic");
static_assert(UMESHU_DIAGNOSTIC_VERSION == 1u, "version");
static_assert(UMESHU_DIAGNOSTIC_SYSTEM_PROCESS == 1u, "system process flag");
static_assert(UMESHU_DIAGNOSTIC_TRUNCATED == 2u, "truncated flag");
static_assert(UMESHU_DIAGNOSTIC_VK_RESULT == 4u, "vk result flag");
static_assert(UMESHU_DIAGNOSTIC_AUDIO_UNDERRUNS == 8u, "audio underruns flag");
static_assert(UMESHU_DIAG_GUEST_WINDOW == 16u, "guest window flag");
static_assert(UMESHU_DIAG_GUEST_RELOCATED == 32u, "guest relocated flag");
static_assert(UMESHU_DIAG_GUEST_32 == 64u, "guest 32 flag");
static_assert(UMESHU_DIAG_GUEST_64 == 128u, "guest 64 flag");
static_assert(UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE == 16, "kind 16");
static_assert(UMESHU_DIAG_GUEST_LAYOUT == 19, "kind 19");

int main(int argc, char **argv)
{
    if (argc == 2 && std::strcmp(argv[1], "--diagnostic-guest") == 0)
    {
        errno = EINVAL;
        umeshu_diagnostic_send(UMESHU_DIAG_GUEST_LAYOUT, 16384u,
                               UMESHU_DIAG_GUEST_RELOCATED | UMESHU_DIAG_GUEST_64,
                               "ntdll", "active");
        if (errno != EINVAL) return 1;
        umeshu_diagnostic fail{};
        fail.kind = UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE;
        fail.status = 0xc0000017u;
        fail.address = UINT64_C(0x7ffe0000);
        std::memcpy(fail.module, "ntdll", 5);
        std::memcpy(fail.detail, "shared_reserve", 14);
        umeshu_diagnostic_emit(&fail);
        return errno != EINVAL;
    }

    umeshu_diagnostic requested{};
    requested.magic = UMESHU_DIAGNOSTIC_MAGIC;
    requested.version = UMESHU_DIAGNOSTIC_VERSION;
    requested.kind = UMESHU_DIAG_GUEST_LAYOUT;
    requested.pid = 11;
    requested.guest_pid = 22;
    requested.guest_tid = 33;
    requested.parent_guest_pid = 44;
    requested.status = 16384u;
    requested.flags = UMESHU_DIAG_GUEST_WINDOW | UMESHU_DIAG_GUEST_RELOCATED;
    requested.address = 0;
    std::memcpy(requested.module, "ntdll", 5);
    std::memcpy(requested.detail, "requested", 9);

    umeshu_diagnostic unavailable{};
    unavailable.magic = UMESHU_DIAGNOSTIC_MAGIC;
    unavailable.version = UMESHU_DIAGNOSTIC_VERSION;
    unavailable.kind = UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE;
    unavailable.pid = 11;
    unavailable.guest_pid = 22;
    unavailable.guest_tid = 33;
    unavailable.parent_guest_pid = 44;
    unavailable.status = 0xc0000017u;
    unavailable.flags = 0;
    unavailable.address = UINT64_C(0x7ffe0000);
    std::memcpy(unavailable.module, "ntdll", 5);
    std::memcpy(unavailable.detail, "shared_reserve", 14);

    const uint16_t kinds[] = {
        UMESHU_DIAG_PROCESS_STARTED, UMESHU_DIAG_PROCESS_EXITED, UMESHU_DIAG_DLL_LOAD_FAILED,
        UMESHU_DIAG_LOADER_INIT_FAILED, UMESHU_DIAG_MISSING_EXPORT_CALLED,
        UMESHU_DIAG_UNHANDLED_EXCEPTION, UMESHU_DIAG_FAIL_FAST, UMESHU_DIAG_FEX_ASSERT,
        UMESHU_DIAG_FEX_UNIMPLEMENTED, UMESHU_DIAG_ERROR_DIALOG, UMESHU_DIAG_AAUDIO_FAILED,
        UMESHU_DIAG_COREAUDIO_FAILED, UMESHU_DIAG_MEDIA_DECODER_FAILED,
        UMESHU_DIAG_GRAPHICS_FAILED, UMESHU_DIAG_PRESENT_FAILED,
        UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE, UMESHU_DIAG_WINDOW_SHOWN,
        UMESHU_DIAG_AUDIO_METRICS, UMESHU_DIAG_GUEST_LAYOUT
    };
    const uint32_t flags[] = {
        UMESHU_DIAGNOSTIC_SYSTEM_PROCESS, UMESHU_DIAGNOSTIC_TRUNCATED,
        UMESHU_DIAGNOSTIC_VK_RESULT, UMESHU_DIAGNOSTIC_AUDIO_UNDERRUNS,
        UMESHU_DIAG_GUEST_WINDOW, UMESHU_DIAG_GUEST_RELOCATED,
        UMESHU_DIAG_GUEST_32, UMESHU_DIAG_GUEST_64
    };
    return std::fwrite(&requested, sizeof requested, 1, stdout) != 1 ||
           std::fwrite(&unavailable, sizeof unavailable, 1, stdout) != 1 ||
           std::fwrite(kinds, sizeof kinds, 1, stdout) != 1 ||
           std::fwrite(flags, sizeof flags, 1, stdout) != 1;
}
