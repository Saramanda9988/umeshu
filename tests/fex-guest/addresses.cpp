// SPDX-License-Identifier: MIT
// Native ARM64 differential test for the exact emitter linked into the two
// translators. This test neither loads a PE nor installs a signal handler.
#include <Interface/Core/JIT/UmeshuAddress.h>
#include <Windows/Common/UmeshuLayout.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __APPLE__
#include <pthread.h>
#include <sys/sysctl.h>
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

struct Emission {
    unsigned instructions{}, branches{};
};

struct Options {
    bool compact = true;
    bool observe_fault = false;
    Emission* stats = nullptr;
};

// Inspect the emitted words before the routine becomes executable. For the
// denial oracle only, return the effective gate address in x1 instead of
// issuing the final faulting LDR XZR,[X3,#offset] and retry. All branches,
// permission loads and offset calculations remain the translator's own.
// The unmodified instruction is also exercised by the Windows VEH probes.
static void inspect(size_t start, size_t end, Options options) {
    using namespace ARMEmitter;
    unsigned traps = 0;
    for (size_t off = start; off < end; off += sizeof(uint32_t)) {
        uint32_t word;
        std::memcpy(&word, page + off, sizeof(word));
        if (options.stats) {
            ++options.stats->instructions;
            if ((word & 0xfc000000) == 0x14000000 ||  // B
                (word & 0x7c000000) == 0x34000000)   // CBZ, CBNZ, TBZ, TBNZ
                ++options.stats->branches;
        }
        if (!options.observe_fault || (word & 0xffc003ff) != 0xf940007f) continue;
        assert(off + 8 <= end);
        uint32_t retry;
        std::memcpy(&retry, page + off + 4, sizeof(retry));
        assert((retry & 0xfe000000) == 0x16000000);  // backward B
        Emitter probe(page + off, 8);
        probe.add(Size::i64Bit, Reg::r1, Reg::r3, ((word >> 10) & 4095) * 8);
        probe.ret();
        ++traps;
    }
    if (options.observe_fault) assert(traps);
}

static Translate emit(const umeshu_guest_layout_v1& layout, unsigned bytes, bool overlap,
                      const uint8_t* pages = nullptr, bool write = false, bool rcpc = false, bool flat = false,
                      Options options = {}) {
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
    constexpr FEXCore::CPU::UmeshuAddressTemps temps{Reg::r4, Reg::r5, Reg::r6};
    FEXCore::CPU::EmitUmeshuAddress(e, layout, Reg::r0, input, Reg::r3, bytes, pages, write, rcpc, flat,
                                  options.compact ? &temps : nullptr);
    const bool identity = !layout.base && layout.shared_data_mode == UMESHU_GUEST_FIXED;
    assert((before == e.GetCursorOffset()) == identity);
    if (options.observe_fault || options.stats) inspect(before, e.GetCursorOffset(), options);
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

static void check_subpages(umeshu_guest_layout_v1 layout) {
    layout.host_page_size = 16384;
    layout.shared_data_mode = UMESHU_GUEST_RELOCATED;
    layout.shared_data = S;
    constexpr auto size = UMESHU_GUEST_WINDOW_SIZE >> 12;
    // Place an inaccessible page immediately after the table to detect
    // a wrapped G + n indexing beyond the final entry.
    auto* table = static_cast<uint8_t*>(mmap(nullptr, size + page_size, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(table != MAP_FAILED && !mprotect(table + size, page_size, PROT_NONE));
    umeshu_guest_subpages_v1 pages{UMESHU_GUEST_SUBPAGE_ABI, sizeof(pages), layout.instance_id,
                                    layout.generation, uintptr_t(table), B + UMESHU_GUEST_WINDOW_SIZE};
    assert(FEX::Windows::SupportsGuestLayout(layout, 32, &pages));
    ++pages.generation;
    assert(!FEX::Windows::SupportsGuestLayout(layout, 32, &pages));
    --pages.generation;
    ++pages.abi_version;
    assert(!FEX::Windows::SupportsGuestLayout(layout, 32, &pages));
    constexpr uint64_t g = 0x20000;
    constexpr uint8_t r = UMESHU_GUEST_V_COMMIT | UMESHU_GUEST_V_READ;
    constexpr uint8_t rw = r | UMESHU_GUEST_V_WRITE;
    auto* four = table + (g >> 12);
    table[size - 1] = rw;
    for (unsigned n : {1, 2, 4, 8, 10, 16, 32, 64}) {
        for (bool write : {false, true}) {
            for (bool overlap : {false, true}) {
                const uint64_t deny = B + (write ? 2 : 1) * UMESHU_GUEST_WINDOW_SIZE;
                auto translate = emit(layout, n, overlap, table, write);
                four[0] = rw;
                four[1] = r;
                four[2] = UMESHU_GUEST_V_COMMIT;
                four[3] = rw | UMESHU_GUEST_V_GUARD;
                check(translate, g, B + g);
                check(translate, g + 4096, (write ? deny : B) + g + 4096);
                check(translate, g + 8192, deny + g + 8192);
                check(translate, g + 12288, deny + g + 12288);
                four[3] &= ~UMESHU_GUEST_V_GUARD;
                check(translate, g + 12288, B + g + 12288);
                for (unsigned i = 1; i < n; ++i) {
                    check(translate, g + 4096 - i, write ? deny + g + 4096 : B + g + 4096 - i);
                    check(translate, g + 8192 - i, deny + g + 8192 - (write ? i : 0));
                    const auto tail = UMESHU_GUEST_WINDOW_SIZE - i;
                    check(translate, tail, deny + tail);
                }
                check(translate, UMESHU_GUEST_WINDOW_SIZE - n, B + UMESHU_GUEST_WINDOW_SIZE - n);
                four[1] = r | UMESHU_GUEST_V_WRITECOPY;
                check(translate, g + 4095, B + g + 4095);
                assert(FEX::Windows::RestoreGuestFaultAddress(layout, deny + g + 42, write) == g + 42);
            }
        }
    }
    assert(!munmap(table, size + page_size));
    puts("16 KiB host: FEX reads, writes, guard, crossing and wraparound checks passed");
}

static void check_subpages64(const umeshu_guest_layout_v1& layout, bool rcpc) {
    // Check address preservation on both sides of S and across a directory
    // boundary. The Windows PE probe verifies denied accesses and guard faults.
    std::vector<const uint8_t*> dirs((layout.guest_end >> 32) + 1);
    std::vector<uint8_t> lower(1u << 20), upper(1u << 20);
    auto table = reinterpret_cast<const uint8_t*>(dirs.data());
    umeshu_guest_subpages_v1 pages{UMESHU_GUEST_SUBPAGE64_ABI, sizeof(pages), layout.instance_id,
        layout.generation, uintptr_t(table), layout.shared_data + layout.host_page_size};
    assert(FEX::Windows::SupportsGuestLayout(layout, 64, &pages));
    ++pages.fault_base;
    assert(!FEX::Windows::SupportsGuestLayout(layout, 64, &pages));
    --pages.fault_base;
    ++pages.generation;
    assert(!FEX::Windows::SupportsGuestLayout(layout, 64, &pages));
    lower.back() = upper.front() = UMESHU_GUEST_V_COMMIT | UMESHU_GUEST_V_READ | UMESHU_GUEST_V_WRITE;
    for (uint64_t boundary : {B, S + UMESHU_GUEST_WINDOW_SIZE, layout.guest_end - UMESHU_GUEST_WINDOW_SIZE}) {
        dirs[(boundary >> 32) - 1] = lower.data();
        dirs[boundary >> 32] = upper.data();
        for (bool write : {false, true}) {
            for (bool overlap : {false, true}) {
                for (unsigned n : {1, 2, 4, 8, 10, 16, 32, 64}) {
                    auto fn = emit(layout, n, overlap, table, write, rcpc);
                    for (int offset = -64; offset <= 64; ++offset) check(fn, boundary + offset, boundary + offset);
                    check(fn, K + 1, layout.shared_data + 1);
                    check(fn, layout.shared_data - n + 1, 0);
                    check(fn, layout.shared_data + UMESHU_GUEST_SHARED_RESERVATION_SIZE - 1, 0);
                    check(fn, layout.guest_end - n + 1, 0);
                    check(fn, UINT64_MAX, 0);
                }
            }
        }
    }
    std::puts("ARM64EC sparse page directory and 4 GiB crossings passed");
}

static void check_flat64(umeshu_guest_layout_v1 layout, bool rcpc) {
    // Cover two 4 GiB directories with a small flat table. Make the private
    // view itself readable here to ensure its address checks are independent.
    constexpr uint64_t boundary = UMESHU_GUEST_WINDOW_SIZE;
    layout.shared_data = boundary + 0x20000;
    layout.guest_end = 2 * boundary;
    constexpr auto rw = UMESHU_GUEST_V_COMMIT | UMESHU_GUEST_V_READ | UMESHU_GUEST_V_WRITE;
    std::vector<uint8_t> table(layout.guest_end >> 12, rw);
    umeshu_guest_subpages_v1 pages{UMESHU_GUEST_SUBPAGE64_FLAT_ABI, sizeof(pages), layout.instance_id,
        layout.generation, uintptr_t(table.data()), layout.shared_data + layout.host_page_size};
    assert(FEX::Windows::SupportsGuestLayout(layout, 64, &pages));
    auto bad = pages;
    bad.protections = UINT64_MAX - 65535;
    assert(!FEX::Windows::SupportsGuestLayout(layout, 64, &bad));
    bad = pages;
    ++bad.generation;
    assert(!FEX::Windows::SupportsGuestLayout(layout, 64, &bad));
    bad = pages;
    ++bad.abi_version;
    assert(!FEX::Windows::SupportsGuestLayout(layout, 64, &bad));
    for (unsigned n : {1, 2, 4, 8, 10, 16, 32, 64}) {
        for (bool write : {false, true}) {
            for (bool overlap : {false, true}) {
                Emission stats[2]{};
                for (bool compact : {false, true}) {
                    auto fn = emit(layout, n, overlap, table.data(), write, rcpc, true, {compact, false, &stats[compact]});
                    for (uint64_t at : {K, K + 4096, K + 65536, boundary, layout.shared_data,
                                        layout.shared_data + UMESHU_GUEST_SHARED_RESERVATION_SIZE, layout.guest_end}) {
                        for (int i = -65; i <= 65; ++i) check(fn, at + i, reference(layout, at + i, n));
                    }
                    check(fn, UINT64_MAX, 0);
                    fn = emit(layout, n, overlap, table.data(), write, rcpc, true, {compact, true});
                    for (unsigned p = 0; p < 256; ++p) {
                        const bool allowed = (p & UMESHU_GUEST_V_COMMIT) && !(p & UMESHU_GUEST_V_GUARD) &&
                            (p & (write ? UMESHU_GUEST_V_WRITE | UMESHU_GUEST_V_WRITECOPY : 15));
                        for (bool tail : {false, true}) {
                            const auto addr = boundary - (n == 1 ? 1 : n - 1);
                            auto& slot = table[(boundary >> 12) - (tail ? 0 : 1)];
                            slot = uint8_t(p);
                            const uint64_t fault = pages.fault_base + (write ? UMESHU_GUEST_SUBPAGE64_WRITE : 0)
                                                                   + (tail ? UMESHU_GUEST_SUBPAGE64_TAIL : 0);
                            const uint64_t flags = uint64_t(p & 15) << 28;
                            const auto got = fn(addr, flags);
                            assert(got.address == addr);
                            assert(got.flags == (allowed || (n == 1 && tail) ? flags : fault));
                            ++checks;
                            slot = rw;
                        }
                    }
                }
                if (n > 1) assert(stats[1].instructions < stats[0].instructions);
                assert(stats[1].branches < stats[0].branches);
                if (n == 16 && !overlap)
                    std::printf("ARM64EC %s16 RCpc=%d: instructions %u -> %u, bytes %u -> %u, branches %u -> %u\n",
                                write ? "store" : "load", rcpc, stats[0].instructions, stats[1].instructions,
                                4 * stats[0].instructions, 4 * stats[1].instructions, stats[0].branches, stats[1].branches);
            }
        }
    }
    std::puts("ARM64EC flat page table, private view and 4 GiB crossings passed");
}

namespace FEXCore::IR { void check_lowering(bool mode64); }
void check_mixed_pages();
void check_page_query();
void check_side_effects();

int main(int argc, char** argv) {
    assert(argc == 2);
    check_page_query();
    check_mixed_pages();
    check_side_effects();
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
    check_subpages(window);
    auto lowest = high;
    lowest.shared_data = K - 65536;
    assert(!FEX::Windows::SupportsGuestLayout(lowest, 64));
    lowest.shared_data = UMESHU_GUEST_WINDOW_SIZE;
    check_subpages64(high, false);
    check_subpages64(lowest, false);
    check_flat64(high, false);
#ifdef __APPLE__
    int rcpc = 0;
    size_t len = sizeof(rcpc);
    if (!sysctlbyname("hw.optional.arm.FEAT_LRCPC", &rcpc, &len, nullptr, 0) && rcpc) {
        check_subpages64(high, true);
        check_subpages64(lowest, true);
        check_flat64(high, true);
    }
#endif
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
