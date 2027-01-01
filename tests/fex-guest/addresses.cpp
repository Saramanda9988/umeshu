// SPDX-License-Identifier: MIT
// Native ARM64 differential test for the exact emitter linked into the two
// translators. This test neither loads a PE nor installs a signal handler.
#include <Interface/Core/JIT/UmeshuAddress.h>
#include <Windows/Common/UmeshuLayout.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __APPLE__
#include <pthread.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

// The standalone CodeEmitter needs just these two hooks for forward labels.
namespace FEXCore::Allocator {
void* aligned_alloc(size_t alignment, size_t size) {
    void* ptr = nullptr;
    if (::posix_memalign(&ptr, alignment, size)) std::abort();
    return ptr;
}
void aligned_free(void* ptr) { ::free(ptr); }
}

constexpr uint64_t K = UMESHU_GUEST_SHARED_ADDRESS;
constexpr uint64_t B = UINT64_C(0x1000000000);
constexpr uint64_t S = UINT64_C(0x2000000000);

struct Result { uint64_t address, flags; };
using Translate = Result (*)(uint64_t, uint64_t);
static uint8_t* page;
static size_t page_size;
static unsigned checks, routines, vectors;

static Translate emit(const umeshu_guest_layout_v1& layout, unsigned bytes, bool overlap) {
    using namespace ARMEmitter;
    assert(umeshu_guest_validate(&layout) == UMESHU_GUEST_OK);
#ifdef __APPLE__
    pthread_jit_write_protect_np(0);
#else
    assert(mprotect(page, page_size, PROT_READ | PROT_WRITE) == 0);
#endif
    Emitter e(page, page_size);
    e.msr(SystemRegister::NZCV, Reg::r1);
    const auto input = overlap ? Reg::r0 : Reg::r2;
    if (!overlap) e.mov(Size::i64Bit, input, Reg::r0);
    const size_t before = e.GetCursorOffset();
    FEXCore::CPU::EmitUmeshuAddress(e, layout, Reg::r0, input, Reg::r3, bytes);
    const bool identity = !layout.base && layout.shared_data_mode == UMESHU_GUEST_FIXED;
    assert((before == e.GetCursorOffset()) == identity);
    e.mrs(Reg::r1, SystemRegister::NZCV);
    e.ret();
#ifdef __APPLE__
    pthread_jit_write_protect_np(1);
#else
    assert(mprotect(page, page_size, PROT_READ | PROT_EXEC) == 0);
#endif
    __builtin___clear_cache(reinterpret_cast<char*>(page), e.GetCursorAddress<char*>());
    ++routines;
    return reinterpret_cast<Translate>(page);
}

static void check(Translate fn, uint64_t input, uint64_t expected) {
    for (unsigned f = 0; f < 16; ++f) {
        const uint64_t flags = uint64_t(f) << 28;
        const auto got = fn(input, flags);
        if (got.address != expected || got.flags != flags) {
            std::fprintf(stderr, "address %#llx returned %#llx flags %#llx, expected %#llx flags %#llx\n",
                         (unsigned long long)input, (unsigned long long)got.address,
                         (unsigned long long)got.flags, (unsigned long long)expected, (unsigned long long)flags);
            std::abort();
        }
        ++checks;
    }
}

static uint64_t reference(const umeshu_guest_layout_v1& p, uint64_t g, unsigned n) {
    uint64_t h;
    if (p.base) {
        return umeshu_guest_decode_span32(&p, uint32_t(g), n, &h) == UMESHU_GUEST_OK ? h : p.base;
    }
    if (p.shared_data_mode == UMESHU_GUEST_FIXED) return g;
    umeshu_guest_access kind;
    if (umeshu_guest_classify_shared_access(&p, g, n, 0, &kind, &h) != UMESHU_GUEST_OK) return 0;
    // Crossings and reserved bytes in the rest of K's 64 KiB allocation
    // must fault on the private guard, not on an arbitrary low host mapping.
    if (kind == UMESHU_GUEST_CROSSING || (g >= K + 4096 && g < K + 65536)) {
        return p.shared_data + UMESHU_GUEST_FAULT_OFFSET + (g - K);
    }
    return h;
}

static void live_alias(umeshu_guest_layout_v1 p) {
    const auto length = UMESHU_GUEST_SHARED_RESERVATION_SIZE + UMESHU_GUEST_FAULT_OFFSET;
    auto bytes = static_cast<uint8_t*>(mmap(nullptr, length, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(bytes != MAP_FAILED);
    p.host_page_size = page_size;
    p.shared_data = (uintptr_t(bytes) + 65535) & ~uint64_t(65535);
    assert(FEX::Windows::SupportsGuestLayout(p, 64));
    auto view = reinterpret_cast<uint8_t*>(p.shared_data);
    assert(mprotect(view, page_size, PROT_READ | PROT_WRITE) == 0);
    for (unsigned i = 0; i < 4096; ++i) view[i] = uint8_t(i ^ 0x5a);
    assert(mprotect(view, page_size, PROT_READ) == 0);
    const auto fn = emit(p, 16, true);
    for (auto g : {K, K + 123, K + 4080}) {
        auto h = fn(g, 0).address;
        assert(h == p.shared_data + (g - K));
        assert(std::memcmp(reinterpret_cast<void*>(h), view + (g - K), 16) == 0);
        assert(FEX::Windows::RestoreGuestFaultAddress(p, h, true) == g);
    }
    for (auto g : {K - 1, K + 4095, K + 4096, K + 65535}) {
        uint64_t trap = fn(g, 0).address;
        assert(trap == p.shared_data + UMESHU_GUEST_FAULT_OFFSET + (g - K));
        auto read = FEX::Windows::RestoreGuestFaultAddress(p, trap, false);
        assert(read == (g == K + 4095 ? K + 4096 : g));
        assert(FEX::Windows::RestoreGuestFaultAddress(p, trap, true) == g);
#ifdef __APPLE__
        mach_vm_address_t start = trap;
        mach_vm_size_t size = 0;
        vm_region_basic_info_data_64_t info{};
        mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t object = MACH_PORT_NULL;
        assert(mach_vm_region(mach_task_self(), &start, &size, VM_REGION_BASIC_INFO_64,
                              reinterpret_cast<vm_region_info_t>(&info), &count, &object) == KERN_SUCCESS);
        assert(start <= trap && trap < start + size && info.protection == VM_PROT_NONE);
        if (object != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), object);
#endif
    }
    assert(munmap(bytes, length) == 0);
    std::puts("Live read-only alias: native bytes, guard mapping and guest fault addresses passed");
}

namespace FEXCore::IR { void check_lowering(bool mode64); }
void check_mixed_pages();

int main(int argc, char** argv) {
    assert(argc == 2);
    check_mixed_pages();
    FEXCore::IR::check_lowering(false);
    FEXCore::IR::check_lowering(true);
    page_size = sysconf(_SC_PAGESIZE);
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    int prot = PROT_READ | PROT_WRITE;
#ifdef __APPLE__
    flags |= MAP_JIT;
    prot |= PROT_EXEC;
#endif
    page = static_cast<uint8_t*>(mmap(nullptr, page_size, prot, flags, -1, 0));
    if (page == MAP_FAILED) {
        perror("guest emitter mmap");
        return 77;
    }
    umeshu_guest_layout_v1 window{1, sizeof(umeshu_guest_layout_v1), 1, 2, B, UMESHU_GUEST_WINDOW_SIZE,
                                  K, 32, UMESHU_GUEST_WINDOW, UMESHU_GUEST_FIXED, 4096, 4096, 65536};
    umeshu_guest_layout_v1 high{1, sizeof(umeshu_guest_layout_v1), 1, 2, 0, UINT64_C(0x7fff00000000),
                                S, 64, UMESHU_GUEST_IDENTITY, UMESHU_GUEST_RELOCATED, 16384, 4096, 65536};
    auto identity = window;
    identity.base = 0;
    identity.guest32_mode = UMESHU_GUEST_IDENTITY;
    auto fixed = high;
    fixed.shared_data = K;
    fixed.shared_data_mode = UMESHU_GUEST_FIXED;
    fixed.host_page_size = 4096;
    auto small = window;
    small.guest_end = 0x7fff0000;
    auto alias = window;
    alias.shared_data = B + K;
    alias.shared_data_mode = UMESHU_GUEST_RELOCATED;

    std::ifstream stream(argv[1]);
    assert(stream);
    for (std::string line; std::getline(stream, line);) {
        if (line.empty() || line.front() == '#') continue;
        std::istringstream row(line);
        std::string profile, op, status;
        uint64_t g, n, want;
        assert(row >> profile >> op >> std::hex >> g >> n >> status >> want);
        // The instruction receives an effective address and a nonzero bounded
        // operand size. Invalid layouts and API-only cases run in Rust and C.
        if (!n || n > 64 || (op != "decode" && op != "read" && op != "write")) continue;
        auto p = high;
        if (op == "decode" && g <= UINT32_MAX) {
            if (profile == "window") p = window;
            else if (profile == "identity") p = identity;
            else if (profile == "small") p = small;
            else if (profile == "alias") p = alias;
            else continue;
        } else if (op == "read" || op == "write") {
            if (profile == "fixed") p = fixed;
            else if (profile != "high") continue;
        } else continue;
        const auto expected = reference(p, g, n);
        if (status == "ok" || status == "shared") assert(expected == want);
        if (status == "ordinary") assert(FEX::Windows::RestoreGuestFaultAddress(p, expected, false) == want);
        if (status == "write_fault") assert(expected == S + g - K);
        check(emit(p, n, false), g, expected);
        ++vectors;
    }
    assert(vectors >= 15);
    auto irregular = high;
    irregular.host_page_size = 4096;
    irregular.shared_data = UINT64_C(0x2bac320000);
    live_alias(high);
    auto unsupported = high;
    unsupported.host_page_size = 65536;
    assert(!FEX::Windows::SupportsGuestLayout(unsupported, 64));
    auto second = window;
    second.base = UINT64_C(0x3a00000000);
    for (const auto& p : {identity, fixed, window, second, small, alias, high, irregular}) {
        for (unsigned n : {1, 2, 4, 8, 10, 16, 32, 64}) {
            for (bool overlap : {false, true}) {
                const auto fn = emit(p, n, overlap);
                for (uint64_t at : {uint64_t(0), K, K + 4096, K + 65536, p.guest_end, p.shared_data,
                                    p.shared_data + p.host_page_size, p.shared_data + UMESHU_GUEST_SHARED_RESERVATION_SIZE,
                                    UMESHU_GUEST_WINDOW_SIZE}) {
                    for (int i = -65; i <= 65; ++i) check(fn, at + i, reference(p, at + i, n));
                }
            }
        }
    }
    assert(munmap(page, page_size) == 0);
    std::printf("ARM64 emitter: %u routines, %u shared vectors, %u address and NZCV checks passed\n",
                routines, vectors, checks);
}
