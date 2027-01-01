// SPDX-License-Identifier: MIT
// Independent contract experiment. The deliberately serialized copy model
// below is an oracle, not a VM implementation or a FEX fast path.
#include <Windows/Common/UmeshuLayout.h>
#include <array>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <sys/mman.h>
#include <unistd.h>

namespace {
constexpr size_t page = 4096;
constexpr size_t span = 4 * page;
enum class Right { read_only, read_write, no_access, guard };
enum class Outcome { ok, denied, guard };

class CopyOracle {
    uint8_t* storage;
    std::mutex lock;
    std::array<Right, 4> rights {Right::read_only, Right::read_write, Right::no_access, Right::guard};

public:
    explicit CopyOracle(uint8_t* memory) : storage(memory) {}
    void protect(size_t index, Right right) {
        std::lock_guard guard(lock);
        rights.at(index) = right;
    }

    // Pin the permissions until the whole copy completes. A rights check
    // outside this lock would race with protect() even if versioned.
    Outcome copy(size_t offset, uint8_t* data, size_t count, bool write) {
        std::lock_guard guard(lock);
        if (!count || offset >= span || count > span - offset) return Outcome::denied;
        for (size_t i = offset / page; i <= (offset + count - 1) / page; ++i) {
            if (rights[i] == Right::guard) {
                rights[i] = Right::read_write;
                return Outcome::guard;
            }
            if (rights[i] == Right::no_access || (write && rights[i] == Right::read_only)) {
                return Outcome::denied;
            }
        }
        if (write) std::memcpy(storage + offset, data, count);
        else std::memcpy(data, storage + offset, count);
        return Outcome::ok;
    }
};

void exercise_concurrent_changes(CopyOracle& oracle) {
    // A monotonic publication counter establishes the order of completed
    // protect() calls. Requests may race a change, but cannot remain stale
    // after a completed change and before the next change starts.
    std::atomic<unsigned> epoch{0}, observed{0};
    constexpr unsigned rounds = 1024;
    std::thread reader([&] {
        std::array<uint8_t, 16> bytes{};
        while (observed.load() < rounds) {
            unsigned start = epoch.load();
            auto result = oracle.copy(page - 8, bytes.data(), bytes.size(), false);
            if (start != epoch.load() || (start & 1)) continue;
            unsigned version = start / 2;
            assert(result == ((version & 1) ? Outcome::denied : Outcome::ok));
            observed.store(version);
        }
    });
    for (unsigned version = 1; version <= rounds; ++version) {
        epoch.store(2 * version - 1);
        oracle.protect(1, version & 1 ? Right::no_access : Right::read_write);
        epoch.store(2 * version);
        while (observed.load() < version) std::this_thread::yield();
    }
    reader.join();
    std::printf("Serialized copy oracle: %u concurrent permission changes passed\n", rounds);
}
} // namespace

void check_mixed_pages() {
    using FEX::Windows::SupportsGuestLayout;
    umeshu_guest_layout_v1 p{UMESHU_GUEST_ABI_VERSION, sizeof(p), 1, 2, UINT64_C(0x1000000000),
                             UMESHU_GUEST_WINDOW_SIZE, UMESHU_GUEST_SHARED_ADDRESS,
                             32, UMESHU_GUEST_WINDOW, UMESHU_GUEST_FIXED, span, page, 65536};
    assert(umeshu_guest_validate(&p) == UMESHU_GUEST_OK);
    assert(!SupportsGuestLayout(p, 32));
    p.shared_data = UINT64_C(0x2000000000);
    p.shared_data_mode = UMESHU_GUEST_RELOCATED;
    assert(!SupportsGuestLayout(p, 32));
    p.host_page_size = page;
    assert(SupportsGuestLayout(p, 32));
    assert(!SupportsGuestLayout(p, 64));
    ++p.abi_version;
    assert(!SupportsGuestLayout(p, 32));
    --p.abi_version;
    p.guest32_mode = UMESHU_GUEST_IDENTITY;
    p.base = 0;
    p.host_page_size = span;
    p.shared_data_mode = UMESHU_GUEST_FIXED;
    p.shared_data = UMESHU_GUEST_SHARED_ADDRESS;
    assert(SupportsGuestLayout(p, 32));

    auto memory = static_cast<uint8_t*>(mmap(nullptr, span, PROT_READ | PROT_WRITE,
                                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(memory != MAP_FAILED);
    if (sysconf(_SC_PAGESIZE) == span) {
        // Test actual 4 KiB protection requests without executing a deliberate
        // fault in the caller. Restore the complete page before the oracle.
        int result = mprotect(memory + page, page, PROT_READ);
        const int error = result == 0 ? 0 : errno;
        std::printf("16 KiB host: 4 KiB subpage mprotect=%d errno=%d, unverified descriptor rejected\n", result, error);
        assert(mprotect(memory, span, PROT_READ | PROT_WRITE) == 0);
    }
    std::memset(memory, 0xa5, span);
    CopyOracle oracle(memory);
    std::array<uint8_t, 16> data{};
    auto copy = [&](size_t offset, bool write) { return oracle.copy(offset, data.data(), data.size(), write); };
    assert(copy(page - 8, false) == Outcome::ok);
    data.fill(0x5a);
    assert(copy(page - 8, true) == Outcome::denied);
    assert(memory[page] == 0xa5);
    assert(copy(page, true) == Outcome::ok);
    assert(memory[page] == 0x5a);
    assert(copy(2 * page - 8, true) == Outcome::denied);
    assert(memory[2 * page - 1] == 0xa5);
    assert(copy(2 * page - 8, false) == Outcome::denied);
    assert(copy(3 * page, false) == Outcome::guard);
    assert(copy(3 * page, false) == Outcome::ok);
    assert(copy(span - 8, false) == Outcome::denied);
    exercise_concurrent_changes(oracle);
    assert(munmap(memory, span) == 0);
}
