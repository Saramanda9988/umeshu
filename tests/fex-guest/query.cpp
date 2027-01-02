// SPDX-License-Identifier: MIT
// Exercise the Windows translator's own ABI negotiation with a stub publisher.
#include <FEXCore/Core/umeshu_guest.h>
#include <cassert>
#include <cstring>

namespace {
using UINT = uint32_t;
using NTSTATUS = int32_t;
constexpr NTSTATUS STATUS_NOT_SUPPORTED = -1, STATUS_REVISION_MISMATCH = -2, OTHER_ERROR = -3;
constexpr UINT flat = UMESHU_GUEST_SUBPAGE64_FLAT_ABI, sparse = UMESHU_GUEST_SUBPAGE64_ABI;
constexpr umeshu_guest_layout_v1 layout{1, sizeof(umeshu_guest_layout_v1), 1, 2, 0, UINT64_C(0x7fffffff0000),
    UMESHU_GUEST_WINDOW_SIZE, 64, UMESHU_GUEST_IDENTITY, UMESHU_GUEST_RELOCATED, 16384, 4096, 65536};

struct Reply {
    NTSTATUS status;
    UINT version;
};
Reply flat_reply, sparse_reply;
unsigned calls;

NTSTATUS publish(umeshu_guest_layout_v1* out, UINT size, UINT version) {
    if (!calls++) {
        assert(version == UMESHU_GUEST_ABI_VERSION && size == sizeof(layout));
        *out = layout;
        return 0;
    }
    assert(size == sizeof(umeshu_guest_subpages_v1));
    assert((calls == 2 && version == flat) || (calls == 3 && version == sparse));
    auto reply = version == flat ? flat_reply : sparse_reply;
    const umeshu_guest_subpages_v1 pages{reply.version, size, layout.instance_id, layout.generation,
        UINT64_C(0x4000000000), layout.shared_data + layout.host_page_size};
    std::memcpy(out, &pages, size);
    return reply.status;
}

int GetModuleHandleW(const wchar_t*) { return 1; }
auto GetProcAddress(int, const char*) { return &publish; }
} // namespace

#define WINAPI
#include <Windows/Common/UmeshuGuest.h>
#undef WINAPI

void check_page_query() {
    auto check = [](Reply first, Reply second, unsigned expected_calls, bool ok, UINT version = 0) {
        flat_reply = first;
        sparse_reply = second;
        calls = 0;
        umeshu_guest_layout_v1 result{};
        umeshu_guest_subpages_v1 pages{};
        assert(FEX::Windows::QueryGuestLayout(result, 64, &pages) == ok);
        assert(calls == expected_calls);
        if (ok) assert(pages.abi_version == version);
    };
    check({0, flat}, {}, 2, true, flat);
    check({0, sparse}, {}, 2, false);
    check({0, 0}, {}, 2, false);
    check({OTHER_ERROR, flat}, {}, 2, false);
    check({STATUS_NOT_SUPPORTED, 0}, {0, sparse}, 3, true, sparse);
    check({STATUS_REVISION_MISMATCH, 0}, {0, sparse}, 3, true, sparse);
    check({STATUS_NOT_SUPPORTED, 0}, {0, flat}, 3, false);
    check({STATUS_NOT_SUPPORTED, 0}, {OTHER_ERROR, sparse}, 3, false);
    check({STATUS_REVISION_MISMATCH, 0}, {STATUS_REVISION_MISMATCH, 0}, 3, true);
}
