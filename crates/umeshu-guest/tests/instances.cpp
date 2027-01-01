// Native address contract test. This program does not run Windows or a GPU.
#include "umeshu_guest.h"
#ifdef TEST_DXVK
#include "umeshu_dxvk_d3d9_abi.h"
constexpr auto abi = UMESHU_DXVK_ABI_VERSION;
constexpr auto opcode = UMESHU_DXVK_OP_D3D9_DEV_CREATE_PS;
#else
#include "umeshu_dxmt_d3d9_abi.h"
constexpr auto abi = UMESHU_DXMT_ABI_VERSION;
constexpr auto opcode = UMESHU_DXMT_OP_D3D9_DEV_CREATE_PS;
#endif
#include <cassert>
#include <cstdio>
#include <cstring>
#include <future>
#include <sys/mman.h>
#include <unistd.h>

namespace {
constexpr uint64_t size = UMESHU_GUEST_WINDOW_SIZE;
constexpr uint64_t shared = UMESHU_GUEST_SHARED_ADDRESS;
constexpr uint32_t pc = 0x400000;
constexpr uint32_t stack = 0x7f000000;
constexpr uint32_t params = 0x1000000;
constexpr uint32_t code = 0x1010000;
constexpr uint64_t device = 0x1234567800000001ULL;
constexpr uint32_t shader[] = {0xffff0200, 0x02000001, 0x800f0800, 0xa0e40000, 0xffff};
using ShaderParams = umeshu_d3d9_create_shader_params_t;
struct Payload {
    uint32_t pixel;
    int16_t audio;
};

struct Request {
    uint64_t id;
    uint64_t generation;
    uint32_t esp;
};

class Instance {
    umeshu_guest_layout_v1 layout{};

    // Reserve before selecting an aligned subinterval, retain ownership through reuse.
    static uintptr_t reserve() {
        auto raw = mmap(nullptr, 2 * size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        assert(raw != MAP_FAILED);
        const auto first = reinterpret_cast<uintptr_t>(raw);
        const auto base = (first + size - 1) & ~(size - 1);
        if (first < base) assert(munmap(raw, base - first) == 0);
        assert(munmap(reinterpret_cast<void *>(base + size), first + size - base) == 0);
        return base;
    }

    void *address(uint64_t guest, size_t len) const {
        uint64_t host;
        uint32_t restored;
        assert(umeshu_guest_decode_span32(&layout, guest, len, &host) == UMESHU_GUEST_OK);
        assert(umeshu_guest_encode_span32(&layout, host, len, &restored) == UMESHU_GUEST_OK);
        assert(restored == guest);
        return reinterpret_cast<void *>(host);
    }

    void setup(Payload initial, int section) {
        assert(umeshu_guest_validate(&layout) == UMESHU_GUEST_OK);
        for (auto first : {pc, stack, params, code})
            assert(mprotect(address(first, 4096), layout.host_page_size, PROT_READ | PROT_WRITE) == 0);
        // MAP_FIXED is confined to this instance's own PROT_NONE reservation.
        auto alias = address(shared, 4096);
        assert(mmap(alias, layout.host_page_size, PROT_READ, MAP_SHARED | MAP_FIXED, section, 0) == alias);
        std::memcpy(address(pc, sizeof(initial)), &initial, sizeof(initial));
        const uint32_t frame[] = {pc, params};
        std::memcpy(address(stack, sizeof(frame)), frame, sizeof(frame));
        const ShaderParams args = {{abi, opcode, sizeof(ShaderParams), 0},
                                   device, code, sizeof(shader) / sizeof(*shader), 0, 0};
        std::memcpy(address(params, sizeof(args)), &args, sizeof(args));
        std::memcpy(address(code, sizeof(shader)), shader, sizeof(shader));
    }

  public:
    Instance(uint64_t id, Payload initial, int section, void *native, uint32_t page)
        : layout{UMESHU_GUEST_ABI_VERSION, sizeof(layout), id, 1, reserve(), size,
                 reinterpret_cast<uintptr_t>(native), 32, UMESHU_GUEST_WINDOW,
                 UMESHU_GUEST_RELOCATED, page, 4096, 65536} {
        setup(initial, section);
    }

    Instance(const Instance &) = delete;
    Instance &operator=(const Instance &) = delete;
    ~Instance() { assert(munmap(reinterpret_cast<void *>(layout.base), size) == 0); }

    Request request() const { return {layout.instance_id, layout.generation, stack}; }

    // The caller quiesces all in-flight users before replacing a slot.
    void replace(Payload initial, int section) {
        auto window = reinterpret_cast<void *>(layout.base);
        assert(mmap(window, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == window);
        ++layout.generation;
        setup(initial, section);
    }

    bool dispatch(Request request, Payload expected) const {
        if (umeshu_guest_check_instance(&layout, request.id, request.generation) != UMESHU_GUEST_OK)
            return false;
        uint32_t frame[2];
        ShaderParams args;
        Payload actual;
        std::memcpy(frame, address(request.esp, sizeof(frame)), sizeof(frame));
        std::memcpy(&args, address(frame[1], sizeof(args)), sizeof(args));
        assert(args.hdr.struct_size == sizeof(args) && args.hdr.abi_version == abi && args.hdr.opcode == opcode);
        assert(args.device == device && args.bytecode_dwords * sizeof(uint32_t) == sizeof(shader));
        assert(std::memcmp(address(args.bytecode_ptr, sizeof(shader)), shader, sizeof(shader)) == 0);
        std::memcpy(&actual, address(frame[0], sizeof(actual)), sizeof(actual));
        return actual.pixel == expected.pixel && actual.audio == expected.audio;
    }

    uint64_t clock_value() const {
        uint64_t value;
        std::memcpy(&value, address(shared, sizeof(value)), sizeof(value));
        return value;
    }
};
}

int main() {
    auto page = static_cast<uint32_t>(sysconf(_SC_PAGESIZE));
    auto file = std::tmpfile();
    assert(file && ftruncate(fileno(file), page) == 0);
    auto native = mmap(nullptr, page, PROT_READ, MAP_SHARED, fileno(file), 0);
    auto writer = mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_SHARED, fileno(file), 0);
    assert(native != MAP_FAILED && writer != MAP_FAILED);
    {
        constexpr Payload red{0xff0000, -123}, blue{0x0000ff, 420}, green{0x00ff00, 901};
        Instance a(1, red, fileno(file), native, page);
        Instance b(2, blue, fileno(file), native, page);
        for (uint64_t tick : {1, 12, 34}) {
            std::memcpy(writer, &tick, sizeof(tick));
            assert(a.clock_value() == tick && b.clock_value() == tick);
            assert(std::memcmp(native, &tick, sizeof(tick)) == 0);
            assert(a.dispatch(a.request(), red) && b.dispatch(b.request(), blue));
            assert(!a.dispatch(b.request(), red) && !b.dispatch(a.request(), blue));
        }
        std::promise<void> release;
        auto delayed = std::async(std::launch::async, [&, old = a.request(), gate = release.get_future()] {
            gate.wait();
            return a.dispatch(old, green);
        });
        a.replace(green, fileno(file));
        release.set_value();
        assert(!delayed.get());
        assert(a.dispatch(a.request(), green) && b.dispatch(b.request(), blue));
    }
    assert(munmap(native, page) == 0 && munmap(writer, page) == 0);
    assert(std::fclose(file) == 0);
    std::printf("host_page=%u windows=2 alias_updates=3 reuse=1 stale_rejected=1\n", page);
}
