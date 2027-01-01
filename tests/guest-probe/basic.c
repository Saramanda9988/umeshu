/* Basic A2 / B2 guest probe checks: image/relocation, memory, KUSER, thread. */
#include "common.h"

/* Relocation self-check: static pointers initialized to static objects/functions
 * prove PE base relocations were applied when delta != 0 and left intact when delta == 0. */
static uint32_t g_reloc_sentinel_value = UINT32_C(0xA55A3C69);
static uint32_t *const g_reloc_data_ptr = &g_reloc_sentinel_value;

static uint32_t reloc_target_fn(uint32_t x)
{
    return (x ^ UINT32_C(0x13579BDF)) + UINT32_C(0x2468ACE0);
}

typedef uint32_t (*reloc_fn_t)(uint32_t);
static reloc_fn_t const g_reloc_fn_ptr = reloc_target_fn;

int probe_inspect_image(GuestImageInfo *info)
{
    memset(info, 0, sizeof(*info));

    HMODULE mod = GetModuleHandleA(NULL);
    if (!mod) {
        fprintf(stderr, "GetModuleHandleA(NULL) failed (Win32 %lu)\n", GetLastError());
        return 0;
    }
    const uint8_t *base = (const uint8_t *)mod;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        fprintf(stderr, "Invalid DOS signature 0x%04X\n", (unsigned)dos->e_magic);
        return 0;
    }
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        fprintf(stderr, "Invalid PE signature 0x%08lX\n", (unsigned long)nt->Signature);
        return 0;
    }
    if (nt->FileHeader.Machine != GUEST_EXPECTED_MACHINE) {
        fprintf(stderr, "Unexpected PE Machine 0x%04X (expected 0x%04X)\n",
                (unsigned)nt->FileHeader.Machine, (unsigned)GUEST_EXPECTED_MACHINE);
        return 0;
    }

    const IMAGE_DATA_DIRECTORY *reloc_dir =
        &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];

    info->loaded_base = (uintptr_t)base;
    info->preferred_base = (uint64_t)nt->OptionalHeader.ImageBase;
    info->reloc_delta = (int64_t)((uint64_t)info->loaded_base - info->preferred_base);
    info->relocs_stripped = (nt->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED) != 0;
    info->large_address_aware = (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
    info->dynamic_base = (nt->OptionalHeader.DllCharacteristics & IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE) != 0;
    info->has_reloc = (!info->relocs_stripped && reloc_dir->VirtualAddress != 0 && reloc_dir->Size != 0);

    if (info->relocs_stripped && info->reloc_delta != 0) {
        fprintf(stderr, "Non-relocatable image moved from preferred 0x%" PRIx64 " to 0x%" PRIxPTR "\n",
                info->preferred_base, info->loaded_base);
        return 0;
    }

    /* Verify static pointer & function pointer relocations resolve to live objects. */
    if (g_reloc_data_ptr != &g_reloc_sentinel_value || *g_reloc_data_ptr != UINT32_C(0xA55A3C69)) {
        fprintf(stderr, "Static data pointer relocation mismatch\n");
        return 0;
    }
    if (g_reloc_fn_ptr != reloc_target_fn ||
        g_reloc_fn_ptr(UINT32_C(0xCAFEBABE)) != reloc_target_fn(UINT32_C(0xCAFEBABE))) {
        fprintf(stderr, "Static function pointer relocation mismatch\n");
        return 0;
    }

    BOOL wow64 = FALSE;
    if (!IsWow64Process(GetCurrentProcess(), &wow64)) {
        fprintf(stderr, "IsWow64Process failed (Win32 %lu)\n", GetLastError());
        return 0;
    }
    info->is_wow64 = (wow64 != FALSE);

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    if (si.dwPageSize != 4096u || si.dwAllocationGranularity != 65536u) {
        fprintf(stderr, "Unexpected Windows page/granularity: page=%lu gran=%lu\n",
                si.dwPageSize, si.dwAllocationGranularity);
        return 0;
    }
    info->min_app_addr = (uintptr_t)si.lpMinimumApplicationAddress;
    info->max_app_addr = (uintptr_t)si.lpMaximumApplicationAddress;

    if (info->loaded_base < info->min_app_addr || info->loaded_base > info->max_app_addr) {
        fprintf(stderr, "Loaded image base 0x%" PRIxPTR " outside app range [0x%" PRIxPTR ", 0x%" PRIxPTR "]\n",
                info->loaded_base, info->min_app_addr, info->max_app_addr);
        return 0;
    }
#if GUEST_ARCH_BITS == 32u
    if (info->large_address_aware) {
        if (info->max_app_addr <= (uintptr_t)0x7FFFFFFFu) {
            fprintf(stderr, "LAA x86 image reported non-LAA max_app_addr=0x%" PRIxPTR "\n",
                    info->max_app_addr);
            return 0;
        }
    } else {
        if (info->max_app_addr < (uintptr_t)0x7FFE0000u || info->max_app_addr > (uintptr_t)0x7FFFFFFFu) {
            fprintf(stderr, "Non-LAA x86 image reported unexpected max_app_addr=0x%" PRIxPTR "\n",
                    info->max_app_addr);
            return 0;
        }
    }
#endif

    printf("GUEST_IMAGE base=0x%" PRIxPTR " preferred=0x%" PRIx64 " delta=0x%" PRIx64
           " reloc=%d stripped=%d dynbase=%d laa=%d wow64=%d max_app=0x%" PRIxPTR "\n",
           info->loaded_base,
           info->preferred_base,
           (uint64_t)info->reloc_delta,
           info->has_reloc,
           info->relocs_stripped,
           info->dynamic_base,
           info->large_address_aware,
           info->is_wow64,
           info->max_app_addr);
    return 1;
}

int probe_run_basic_memory(const GuestImageInfo *info)
{
    uint8_t *region = (uint8_t *)VirtualAlloc(NULL, 65536u, MEM_RESERVE, PAGE_NOACCESS);
    if (!region) {
        fprintf(stderr, "VirtualAlloc(MEM_RESERVE) failed (Win32 %lu)\n", GetLastError());
        return 0;
    }

    uintptr_t addr = (uintptr_t)region;
    if ((addr & 0xFFFFu) != 0 || addr < info->min_app_addr || addr > info->max_app_addr) {
        fprintf(stderr, "Reserved address 0x%" PRIxPTR " invalid for guest range\n", addr);
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }

    if (!VirtualAlloc(region, 16384u, MEM_COMMIT, PAGE_READWRITE)) {
        fprintf(stderr, "VirtualAlloc(MEM_COMMIT) failed (Win32 %lu)\n", GetLastError());
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }

    /* Aligned, unaligned, and atomic read/write checks across 4 pages. */
    uint32_t *words = (uint32_t *)region;
    for (size_t i = 0; i < 4096u; ++i) {
        words[i] = (uint32_t)(i * UINT32_C(0x9E3779B1)) ^ UINT32_C(0x5A5A1234);
    }
    for (size_t i = 0; i < 4096u; ++i) {
        uint32_t expect = (uint32_t)(i * UINT32_C(0x9E3779B1)) ^ UINT32_C(0x5A5A1234);
        if (words[i] != expect) {
            fprintf(stderr, "Memory readback mismatch at word %zu\n", i);
            VirtualFree(region, 0, MEM_RELEASE);
            return 0;
        }
    }

    /* Unaligned 64-bit write/read crossing a 4 KiB page boundary inside committed RW pages. */
    uint64_t unaligned_val = UINT64_C(0x0123456789ABCDEF);
    memcpy(region + 4093u, &unaligned_val, sizeof(unaligned_val));
    uint64_t unaligned_back = 0;
    memcpy(&unaligned_back, region + 4093u, sizeof(unaligned_back));
    if (unaligned_back != unaligned_val) {
        fprintf(stderr, "Cross-page unaligned R/W mismatch\n");
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }

    /* Atomic interlocked operations on committed memory. */
    volatile LONG *atom = (volatile LONG *)(region + 8192u);
    *atom = 100;
    LONG prev_add = InterlockedExchangeAdd(atom, 23);
    LONG prev_cas = InterlockedCompareExchange(atom, 420, 123);
    if (prev_add != 100 || prev_cas != 123 || *atom != 420) {
        fprintf(stderr, "Interlocked mismatch: add=%ld cas=%ld cur=%ld\n", prev_add, prev_cas, *atom);
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }

    /* VirtualQuery + VirtualProtect(PAGE_READONLY) round-trip. */
    MEMORY_BASIC_INFORMATION mbi;
    memset(&mbi, 0, sizeof(mbi));
    if (VirtualQuery(region, &mbi, sizeof(mbi)) != sizeof(mbi)) {
        fprintf(stderr, "VirtualQuery(RW) failed (Win32 %lu)\n", GetLastError());
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }
    if (mbi.BaseAddress != region || mbi.AllocationBase != region ||
        mbi.RegionSize < 16384u || mbi.State != MEM_COMMIT || mbi.Protect != PAGE_READWRITE) {
        fprintf(stderr, "VirtualQuery(RW) unexpected state=0x%lx prot=0x%lx size=%zu\n",
                mbi.State, mbi.Protect, (size_t)mbi.RegionSize);
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }

    DWORD old_prot = 0;
    if (!VirtualProtect(region, 4096u, PAGE_READONLY, &old_prot) || old_prot != PAGE_READWRITE) {
        fprintf(stderr, "VirtualProtect(RO) failed (old=0x%lx Win32 %lu)\n", old_prot, GetLastError());
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }
    if (VirtualQuery(region, &mbi, sizeof(mbi)) != sizeof(mbi) ||
        mbi.Protect != PAGE_READONLY || mbi.RegionSize != 4096u) {
        fprintf(stderr, "VirtualQuery(RO) unexpected prot=0x%lx size=%zu\n",
                mbi.Protect, (size_t)mbi.RegionSize);
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }
    if (words[0] != UINT32_C(0x5A5A1234)) {
        fprintf(stderr, "Readonly page content corrupted\n");
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }

    /* Decommit and release. */
    if (!VirtualFree(region, 16384u, MEM_DECOMMIT)) {
        fprintf(stderr, "VirtualFree(MEM_DECOMMIT) failed (Win32 %lu)\n", GetLastError());
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }
    if (VirtualQuery(region, &mbi, sizeof(mbi)) != sizeof(mbi) || mbi.State != MEM_RESERVE) {
        fprintf(stderr, "VirtualQuery after MEM_DECOMMIT expected MEM_RESERVE got 0x%lx\n", mbi.State);
        VirtualFree(region, 0, MEM_RELEASE);
        return 0;
    }
    if (!VirtualFree(region, 0, MEM_RELEASE)) {
        fprintf(stderr, "VirtualFree(MEM_RELEASE) failed (Win32 %lu)\n", GetLastError());
        return 0;
    }

    puts("GUEST_BASIC_MEMORY_OK");
    return 1;
}

static uint64_t filetime_to_u64(FILETIME ft)
{
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

int probe_run_basic_kuser(void)
{
    /* Volatile split base/delta ensures runtime-computed dynamic reads cannot constant-fold. */
    volatile uintptr_t split_base_v = (uintptr_t)0x7FFD0000u;
    volatile uintptr_t split_delta_v = (uintptr_t)0x00010000u;
    uintptr_t split_base = split_base_v;
    uintptr_t split_delta = split_delta_v;

    /* 1. VirtualQuery on KUSER_SHARED_DATA (0x7FFE0000) and immediately after (0x7FFE1000). */
    MEMORY_BASIC_INFORMATION mbi;
    memset(&mbi, 0, sizeof(mbi));
    if (VirtualQuery((LPCVOID)GUEST_KUSER_ADDR, &mbi, sizeof(mbi)) != sizeof(mbi)) {
        fprintf(stderr, "VirtualQuery(KUSER) failed (Win32 %lu)\n", GetLastError());
        return 0;
    }
    if ((uintptr_t)mbi.BaseAddress != GUEST_KUSER_ADDR ||
        mbi.RegionSize != GUEST_KUSER_PAGE_SIZE ||
        mbi.State != MEM_COMMIT ||
        (mbi.Protect & 0xFFu) != PAGE_READONLY) {
        fprintf(stderr, "VirtualQuery(KUSER) mismatch: base=0x%" PRIxPTR " size=0x%zx state=0x%lx prot=0x%lx\n",
                (uintptr_t)mbi.BaseAddress, (size_t)mbi.RegionSize, mbi.State, mbi.Protect);
        return 0;
    }

    MEMORY_BASIC_INFORMATION post_mbi;
    memset(&post_mbi, 0, sizeof(post_mbi));
    if (VirtualQuery((LPCVOID)GUEST_KUSER_END, &post_mbi, sizeof(post_mbi)) == sizeof(post_mbi)) {
        if (post_mbi.State == MEM_COMMIT && (post_mbi.Protect & 0xFFu) != PAGE_NOACCESS) {
            fprintf(stderr, "Page immediately after KUSER (0x7FFE1000) must not be readable (prot=0x%lx)\n",
                    post_mbi.Protect);
            return 0;
        }
    }

    /* 2. Constant-address vs dynamic register-indirect reads of immutable fields. */
    uint32_t c_mult = probe_kuser_const_read32_mult();
    uint32_t d_mult = probe_dyn_read32_indexed(split_base, split_delta + KUSER_OFF_TICK_MULTIPLIER);
    uint32_t c_major = probe_kuser_const_read32_major();
    uint32_t d_major = probe_dyn_read32_indexed(split_base, split_delta + KUSER_OFF_NT_MAJOR);
    uint32_t c_minor = probe_kuser_const_read32_minor();
    uint32_t d_minor = probe_dyn_read32_indexed(split_base, split_delta + KUSER_OFF_NT_MINOR);

    if (c_mult == 0 || c_mult != d_mult || c_major == 0 || c_major != d_major || c_minor != d_minor) {
        fprintf(stderr, "KUSER constant vs dynamic mismatch: mult=%lu/%lu ver=%lu.%lu/%lu.%lu\n",
                (unsigned long)c_mult, (unsigned long)d_mult,
                (unsigned long)c_major, (unsigned long)c_minor,
                (unsigned long)d_major, (unsigned long)d_minor);
        return 0;
    }

    /* 3. Unaligned 8-byte, SSE2 16-byte, and last-byte reads strictly inside [0x7FFE0000, 0x7FFE1000). */
    uint64_t u64_unaligned = 0;
    uint64_t u64_tail = 0;
    uint8_t vec_head[16] = {0};
    uint8_t vec_unaligned[16] = {0};
    uint8_t vec_tail[16] = {0};
    uint8_t last_byte = 0;

    if (probe_read64_exec(GUEST_KUSER_ADDR + 1u, &u64_unaligned) != 0 ||
        probe_read64_exec(GUEST_KUSER_END - 8u, &u64_tail) != 0 ||
        probe_read128_exec(GUEST_KUSER_ADDR, vec_head) != 0 ||
        probe_read128_exec(GUEST_KUSER_ADDR + 4u, vec_unaligned) != 0 ||
        probe_read128_exec(GUEST_KUSER_END - 16u, vec_tail) != 0 ||
        probe_read8_exec(GUEST_KUSER_END - 1u, &last_byte) != 0) {
        fprintf(stderr, "In-page KUSER unaligned/vector/tail read unexpectedly faulted\n");
        return 0;
    }

    /* Cross-check unaligned/vector bytes against direct ReadProcessMemory of the 4 KiB page. */
    uint8_t rpm_page[GUEST_KUSER_PAGE_SIZE];
    SIZE_T rpm_n = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), (LPCVOID)GUEST_KUSER_ADDR,
                           rpm_page, sizeof(rpm_page), &rpm_n) ||
        rpm_n != sizeof(rpm_page)) {
        fprintf(stderr, "ReadProcessMemory(self, KUSER, 4096) failed (n=%zu Win32 %lu)\n",
                (size_t)rpm_n, GetLastError());
        return 0;
    }
    uint32_t rpm_mult = 0;
    uint32_t vec_mult = 0;
    memcpy(&rpm_mult, rpm_page + KUSER_OFF_TICK_MULTIPLIER, sizeof(rpm_mult));
    memcpy(&vec_mult, vec_head + KUSER_OFF_TICK_MULTIPLIER, sizeof(vec_mult));
    if (rpm_mult != c_mult || vec_mult != c_mult ||
        memcmp(vec_unaligned, rpm_page + 4u, 4u) != 0 ||
        memcmp(vec_tail, rpm_page + GUEST_KUSER_PAGE_SIZE - 16u, 16u) != 0 ||
        last_byte != rpm_page[GUEST_KUSER_PAGE_SIZE - 1u]) {
        fprintf(stderr, "KUSER ReadProcessMemory/vector byte comparison mismatch\n");
        return 0;
    }

    /* 4. Time progression across constant read, dynamic read, and Win32 API (native PE accessor). */
    uint64_t it_c0 = probe_kuser_interrupt_time_const();
    uint64_t it_d0 = probe_kuser_ksystem_time_dyn(split_base, split_delta, KUSER_OFF_INTERRUPT_TIME);
    uint64_t st_c0 = probe_kuser_system_time_const();
    uint64_t st_d0 = probe_kuser_ksystem_time_dyn(split_base, split_delta, KUSER_OFF_SYSTEM_TIME);
    FILETIME ft0;
    GetSystemTimeAsFileTime(&ft0);
    uint64_t api_st0 = filetime_to_u64(ft0);
    ULONGLONG tick0 = GetTickCount64();
    LARGE_INTEGER qpc0 = {0}, qpc1 = {0}, qpf = {0};
    QueryPerformanceFrequency(&qpf);
    QueryPerformanceCounter(&qpc0);

    Sleep(35);

    uint64_t it_c1 = probe_kuser_interrupt_time_const();
    uint64_t it_d1 = probe_kuser_ksystem_time_dyn(split_base, split_delta, KUSER_OFF_INTERRUPT_TIME);
    uint64_t st_c1 = probe_kuser_system_time_const();
    uint64_t st_d1 = probe_kuser_ksystem_time_dyn(split_base, split_delta, KUSER_OFF_SYSTEM_TIME);
    FILETIME ft1;
    GetSystemTimeAsFileTime(&ft1);
    uint64_t api_st1 = filetime_to_u64(ft1);
    ULONGLONG tick1 = GetTickCount64();
    QueryPerformanceCounter(&qpc1);

    if (it_c1 <= it_c0 || it_d1 <= it_d0) {
        fprintf(stderr, "KUSER InterruptTime did not advance: const=%" PRIu64 "->%" PRIu64 " dyn=%" PRIu64 "->%" PRIu64 "\n",
                it_c0, it_c1, it_d0, it_d1);
        return 0;
    }
    if (st_c0 == 0 || st_c1 < st_c0 || st_d1 < st_d0 || api_st1 < api_st0) {
        fprintf(stderr, "KUSER SystemTime invalid or regressed\n");
        return 0;
    }
    /* Native PE GetSystemTimeAsFileTime and KUSER SystemTime share the same 100ns clock (within 5s). */
    uint64_t diff_api_c = (api_st1 >= st_c1) ? (api_st1 - st_c1) : (st_c1 - api_st1);
    uint64_t diff_api_d = (api_st1 >= st_d1) ? (api_st1 - st_d1) : (st_d1 - api_st1);
    if (diff_api_c > UINT64_C(50000000) || diff_api_d > UINT64_C(50000000)) {
        fprintf(stderr, "KUSER SystemTime diverged from GetSystemTimeAsFileTime (diff_c=%" PRIu64 " diff_d=%" PRIu64 ")\n",
                diff_api_c, diff_api_d);
        return 0;
    }
    if (tick1 < tick0 || qpf.QuadPart <= 0 || qpc1.QuadPart <= qpc0.QuadPart) {
        fprintf(stderr, "Win32 tick/QPC did not advance: tick=%llu->%llu qpc=%lld->%lld\n",
                (unsigned long long)tick0, (unsigned long long)tick1,
                (long long)qpc0.QuadPart, (long long)qpc1.QuadPart);
        return 0;
    }

    printf("GUEST_BASIC_KUSER_OK mult=%lu nt=%lu.%lu dt_100ns=%" PRIu64 "\n",
           (unsigned long)c_mult, (unsigned long)c_major, (unsigned long)c_minor,
           it_c1 - it_c0);
    return 1;
}

typedef struct {
    const GuestImageInfo *info;
    uintptr_t main_peb;
    uintptr_t main_teb;
    HANDLE done_ev;
    int ok;
    GuestTebSnapshot snap;
} BasicThreadCtx;

static DWORD WINAPI basic_thread_proc(LPVOID param)
{
    BasicThreadCtx *ctx = (BasicThreadCtx *)param;
    volatile uint32_t stack_marker = 0x12345678u;
    uintptr_t stack_addr = (uintptr_t)&stack_marker;

    probe_capture_teb(&ctx->snap);

    int ok = 1;
    if (ctx->snap.teb_self == 0 || ctx->snap.teb_self != (uintptr_t)NtCurrentTeb()) ok = 0;
    if (ctx->snap.teb_self == ctx->main_teb) ok = 0;
    if (ctx->snap.peb == 0 || ctx->snap.peb != ctx->main_peb) ok = 0;
    if (ctx->snap.unique_process != (uintptr_t)GetCurrentProcessId()) ok = 0;
    if (ctx->snap.unique_thread != (uintptr_t)GetCurrentThreadId()) ok = 0;
    if (stack_addr < ctx->snap.stack_limit || stack_addr >= ctx->snap.stack_base) ok = 0;
    if (ctx->snap.teb_self < ctx->info->min_app_addr || ctx->snap.teb_self > ctx->info->max_app_addr) ok = 0;

    ctx->ok = ok;
    SetEvent(ctx->done_ev);
    return ok ? 0u : 1u;
}

int probe_run_basic_thread(const GuestImageInfo *info)
{
    GuestTebSnapshot main_snap;
    probe_capture_teb(&main_snap);
    if (main_snap.teb_self == 0 || main_snap.teb_self != (uintptr_t)NtCurrentTeb() ||
        main_snap.peb == 0 ||
        main_snap.unique_process != (uintptr_t)GetCurrentProcessId() ||
        main_snap.unique_thread != (uintptr_t)GetCurrentThreadId()) {
        fprintf(stderr, "Main thread TEB/PEB verification failed\n");
        return 0;
    }

    BasicThreadCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.info = info;
    ctx.main_peb = main_snap.peb;
    ctx.main_teb = main_snap.teb_self;
    ctx.done_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ctx.done_ev) {
        fprintf(stderr, "CreateEventA failed (Win32 %lu)\n", GetLastError());
        return 0;
    }

    DWORD tid = 0;
    HANDLE th = CreateThread(NULL, 0, basic_thread_proc, &ctx, 0, &tid);
    if (!th) {
        fprintf(stderr, "CreateThread failed (Win32 %lu)\n", GetLastError());
        CloseHandle(ctx.done_ev);
        return 0;
    }

    DWORD w_ev = WaitForSingleObject(ctx.done_ev, 15000u);
    DWORD w_th = WaitForSingleObject(th, 15000u);
    DWORD exit_code = 1;
    GetExitCodeThread(th, &exit_code);
    CloseHandle(th);
    CloseHandle(ctx.done_ev);

    if (w_ev != WAIT_OBJECT_0 || w_th != WAIT_OBJECT_0 || exit_code != 0 || !ctx.ok ||
        ctx.snap.unique_thread != (uintptr_t)tid) {
        fprintf(stderr, "Basic worker thread failed (w_ev=%lu w_th=%lu exit=%lu ok=%d)\n",
                w_ev, w_th, exit_code, ctx.ok);
        return 0;
    }

    puts("GUEST_BASIC_THREAD_OK");
    return 1;
}
