/* Advanced B2 / C1 guest probe checks:
 * - Hardware OOB, read-only, 16 KiB mixed 4 KiB subpage + PAGE_GUARD, and KUSER exceptions
 * - >= 17 concurrent threads (25 total) verifying FS/GS TEB, PEB, TLS, and nested APC callbacks
 */
#include "common.h"

/* ---------------- VEH hardware fault harness ---------------- */

typedef struct {
    volatile LONG active;
    DWORD expect_code;
    int guard_resume_mode;
    uintptr_t expect_pc;
    uintptr_t recover_pc;
    volatile LONG hit_count;
    volatile LONG guard_loop_error;
    DWORD actual_code;
    uintptr_t actual_pc;
    ULONG_PTR actual_op;
    uintptr_t actual_addr;
    DWORD actual_num_params;
} FaultExpectation;

static FaultExpectation g_fault;

static LONG CALLBACK probe_veh_handler(EXCEPTION_POINTERS *ep)
{
    if (!g_fault.active) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        er->ExceptionCode != STATUS_GUARD_PAGE_VIOLATION) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    LONG hits = InterlockedIncrement(&g_fault.hit_count);
    g_fault.actual_code = er->ExceptionCode;
    g_fault.actual_pc = (uintptr_t)er->ExceptionAddress;
    g_fault.actual_num_params = er->NumberParameters;
    g_fault.actual_op = (er->NumberParameters >= 1) ? er->ExceptionInformation[0] : (ULONG_PTR)-1;
    g_fault.actual_addr = (er->NumberParameters >= 2) ? (uintptr_t)er->ExceptionInformation[1] : 0;

    if (g_fault.guard_resume_mode && er->ExceptionCode == STATUS_GUARD_PAGE_VIOLATION) {
        if (hits == 1) {
            /* Windows clears PAGE_GUARD before dispatching; resume same instruction. */
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        /* Prevent infinite loop if a buggy runtime failed to clear PAGE_GUARD. */
        g_fault.guard_loop_error = 1;
    }

#if GUEST_ARCH_BITS == 64u
    ep->ContextRecord->Rip = (DWORD64)g_fault.recover_pc;
#else
    ep->ContextRecord->Eip = (DWORD)g_fault.recover_pc;
#endif
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void arm_fault(DWORD expect_code, const uint8_t *fault_pc, const uint8_t *recover_pc, int guard_mode)
{
    memset(&g_fault, 0, sizeof(g_fault));
    g_fault.expect_code = expect_code;
    g_fault.guard_resume_mode = guard_mode;
    g_fault.expect_pc = (uintptr_t)fault_pc;
    g_fault.recover_pc = (uintptr_t)recover_pc;
    MemoryBarrier();
    g_fault.active = 1;
}

static void disarm_fault(void)
{
    g_fault.active = 0;
    MemoryBarrier();
}

static int verify_av(const char *label, int exec_ret, ULONG_PTR expect_op,
                     uintptr_t min_addr, uintptr_t max_addr)
{
    if (exec_ret != 1 || g_fault.hit_count != 1 ||
        g_fault.actual_code != EXCEPTION_ACCESS_VIOLATION ||
        g_fault.actual_pc != g_fault.expect_pc ||
        g_fault.actual_num_params < 2 ||
        g_fault.actual_op != expect_op ||
        g_fault.actual_addr < min_addr ||
        g_fault.actual_addr > max_addr) {
        fprintf(stderr,
                "Fault check '%s' failed: ret=%d hits=%ld code=0x%08lX pc=0x%" PRIxPTR
                " (exp 0x%" PRIxPTR ") op=%lu (exp %lu) addr=0x%" PRIxPTR
                " (exp 0x%" PRIxPTR "..0x%" PRIxPTR ")\n",
                label, exec_ret, g_fault.hit_count, (unsigned long)g_fault.actual_code,
                g_fault.actual_pc, g_fault.expect_pc,
                (unsigned long)g_fault.actual_op, (unsigned long)expect_op,
                g_fault.actual_addr, min_addr, max_addr);
        return 0;
    }
    return 1;
}

int probe_run_adv_exceptions(void)
{
    void *veh = AddVectoredExceptionHandler(1, probe_veh_handler);
    if (!veh) {
        fprintf(stderr, "AddVectoredExceptionHandler failed (Win32 %lu)\n", GetLastError());
        return 0;
    }

    int ok = 0;
    uint8_t *block = NULL;
    uint8_t b = 0;
    uint32_t w = 0;
    uint8_t buf16[16] = {0};

    /* 1. NULL pointer read and write access violations. */
    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_read8_fault_pc, probe_read8_recover_pc, 0);
    int r = probe_read8_exec(0, &b);
    disarm_fault();
    if (!verify_av("null_read", r, 0u, 0u, 0u)) goto done;

    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_write8_fault_pc, probe_write8_recover_pc, 0);
    r = probe_write8_exec(0, 0x5Au);
    disarm_fault();
    if (!verify_av("null_write", r, 1u, 0u, 0u)) goto done;

    /* 2. 64 KiB reserve (naturally 16 KiB aligned) with 4 mixed 4 KiB subpages:
     *    p0: PAGE_READONLY
     *    p1: PAGE_READWRITE
     *    p2: PAGE_NOACCESS (committed)
     *    p3: PAGE_READWRITE | PAGE_GUARD
     *    p4: MEM_RESERVE (uncommitted OOB page)
     */
    block = (uint8_t *)VirtualAlloc(NULL, 65536u, MEM_RESERVE, PAGE_NOACCESS);
    if (!block) {
        fprintf(stderr, "VirtualAlloc(64K reserve) failed (Win32 %lu)\n", GetLastError());
        goto done;
    }
    if (!VirtualAlloc(block, 16384u, MEM_COMMIT, PAGE_READWRITE)) {
        fprintf(stderr, "VirtualAlloc(16K commit) failed (Win32 %lu)\n", GetLastError());
        goto done;
    }

    uint8_t *p0 = block + 0x0000u;
    uint8_t *p1 = block + 0x1000u;
    uint8_t *p2 = block + 0x2000u;
    uint8_t *p3 = block + 0x3000u;
    uint8_t *p4 = block + 0x4000u;

    *(uint32_t *)p0 = UINT32_C(0x11111111);
    *(uint32_t *)(p0 + 0xFFCu) = UINT32_C(0x11FFCC11);
    *(uint32_t *)p1 = UINT32_C(0x22222222);
    *(uint32_t *)(p1 + 0xFFCu) = UINT32_C(0x22FFCC22);
    *(uint32_t *)p2 = UINT32_C(0x33333333);
    *(uint32_t *)p3 = UINT32_C(0x44444444);

    DWORD old_prot = 0;
    if (!VirtualProtect(p0, 4096u, PAGE_READONLY, &old_prot) ||
        !VirtualProtect(p2, 4096u, PAGE_NOACCESS, &old_prot) ||
        !VirtualProtect(p3, 4096u, PAGE_READWRITE | PAGE_GUARD, &old_prot)) {
        fprintf(stderr, "VirtualProtect on mixed 16K subpages failed (Win32 %lu)\n", GetLastError());
        goto done;
    }

    /* Verify VirtualQuery observes all four distinct 4 KiB subpage protections. */
    const struct {
        uint8_t *ptr;
        DWORD state;
        DWORD prot;
    } subpages[5] = {
        { p0, MEM_COMMIT, PAGE_READONLY },
        { p1, MEM_COMMIT, PAGE_READWRITE },
        { p2, MEM_COMMIT, PAGE_NOACCESS },
        { p3, MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD },
        { p4, MEM_RESERVE, 0u },
    };
    for (size_t i = 0; i < 5u; ++i) {
        MEMORY_BASIC_INFORMATION mbi;
        memset(&mbi, 0, sizeof(mbi));
        if (VirtualQuery(subpages[i].ptr, &mbi, sizeof(mbi)) != sizeof(mbi) ||
            mbi.BaseAddress != subpages[i].ptr ||
            mbi.State != subpages[i].state ||
            (subpages[i].state == MEM_COMMIT && (mbi.Protect != subpages[i].prot || mbi.RegionSize != 4096u))) {
            fprintf(stderr, "Mixed subpage[%zu] VirtualQuery mismatch: state=0x%lx prot=0x%lx size=0x%zx\n",
                    i, mbi.State, mbi.Protect, (size_t)mbi.RegionSize);
            goto done;
        }
    }

    /* p0 (RO): read succeeds, write faults without modifying content. */
    if (probe_read32_exec((uintptr_t)p0, &w) != 0 || w != UINT32_C(0x11111111)) {
        fprintf(stderr, "Read from PAGE_READONLY subpage failed\n");
        goto done;
    }
    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_write32_fault_pc, probe_write32_recover_pc, 0);
    r = probe_write32_exec((uintptr_t)p0, UINT32_C(0xDEADBEEF));
    disarm_fault();
    if (!verify_av("ro_write", r, 1u, (uintptr_t)p0, (uintptr_t)p0)) goto done;
    if (*(const volatile uint32_t *)p0 != UINT32_C(0x11111111)) {
        fprintf(stderr, "PAGE_READONLY subpage modified despite fault\n");
        goto done;
    }

    /* p1 (RW): read and write succeed. */
    if (probe_write32_exec((uintptr_t)p1, UINT32_C(0x2222BBBB)) != 0 ||
        probe_read32_exec((uintptr_t)p1, &w) != 0 || w != UINT32_C(0x2222BBBB)) {
        fprintf(stderr, "R/W on PAGE_READWRITE subpage failed\n");
        goto done;
    }

    /* Cross-subpage p0(RO) -> p1(RW): straddling read succeeds, straddling write faults at p0+0xFFE. */
    if (probe_read32_exec((uintptr_t)(p0 + 0xFFEu), &w) != 0) {
        fprintf(stderr, "Cross-page read RO->RW unexpectedly faulted\n");
        goto done;
    }
    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_write32_fault_pc, probe_write32_recover_pc, 0);
    r = probe_write32_exec((uintptr_t)(p0 + 0xFFEu), UINT32_C(0xCAFED00D));
    disarm_fault();
    if (!verify_av("ro_to_rw_cross_write", r, 1u, (uintptr_t)(p0 + 0xFFEu), (uintptr_t)(p0 + 0xFFEu))) goto done;

    /* p2 (NOACCESS): direct read & write fault, and cross-page p1(RW) -> p2(NOACCESS) faults at p2. */
    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_read32_fault_pc, probe_read32_recover_pc, 0);
    r = probe_read32_exec((uintptr_t)p2, &w);
    disarm_fault();
    if (!verify_av("noaccess_read", r, 0u, (uintptr_t)p2, (uintptr_t)p2)) goto done;

    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_write32_fault_pc, probe_write32_recover_pc, 0);
    r = probe_write32_exec((uintptr_t)p2, UINT32_C(0x3333CCCC));
    disarm_fault();
    if (!verify_av("noaccess_write", r, 1u, (uintptr_t)p2, (uintptr_t)p2)) goto done;

    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_read32_fault_pc, probe_read32_recover_pc, 0);
    r = probe_read32_exec((uintptr_t)(p1 + 0xFFEu), &w);
    disarm_fault();
    if (!verify_av("rw_to_noaccess_cross_read", r, 0u, (uintptr_t)p2, (uintptr_t)p2)) goto done;

    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_write32_fault_pc, probe_write32_recover_pc, 0);
    r = probe_write32_exec((uintptr_t)(p1 + 0xFFEu), UINT32_C(0x11223344));
    disarm_fault();
    if (!verify_av("rw_to_noaccess_cross_write", r, 1u, (uintptr_t)p2, (uintptr_t)p2)) goto done;

    /* p4 (uncommitted MEM_RESERVE): OOB read faults. */
    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_read8_fault_pc, probe_read8_recover_pc, 0);
    r = probe_read8_exec((uintptr_t)p4, &b);
    disarm_fault();
    if (!verify_av("uncommitted_oob_read", r, 0u, (uintptr_t)p4, (uintptr_t)p4)) goto done;

    /* p3 (PAGE_READWRITE | PAGE_GUARD): first read raises STATUS_GUARD_PAGE_VIOLATION once,
     * auto-clears PAGE_GUARD, completes instruction, and subsequent R/W succeeds without faulting. */
    w = 0;
    arm_fault(STATUS_GUARD_PAGE_VIOLATION, probe_read32_fault_pc, probe_read32_recover_pc, 1);
    r = probe_read32_exec((uintptr_t)p3, &w);
    disarm_fault();
    if (r != 0 || g_fault.guard_loop_error || g_fault.hit_count != 1 ||
        g_fault.actual_code != STATUS_GUARD_PAGE_VIOLATION ||
        g_fault.actual_pc != g_fault.expect_pc ||
        g_fault.actual_addr != (uintptr_t)p3 ||
        w != UINT32_C(0x44444444)) {
        fprintf(stderr, "PAGE_GUARD single-shot check failed (r=%d hits=%ld code=0x%08lX w=0x%08lX)\n",
                r, g_fault.hit_count, (unsigned long)g_fault.actual_code, (unsigned long)w);
        goto done;
    }
    if (probe_write32_exec((uintptr_t)p3, UINT32_C(0x4444DDDD)) != 0 ||
        probe_read32_exec((uintptr_t)p3, &w) != 0 || w != UINT32_C(0x4444DDDD)) {
        fprintf(stderr, "Post-guard R/W on p3 failed\n");
        goto done;
    }

    /* 3. KUSER_SHARED_DATA (0x7FFE0000) write-protection, atomic, and crossing OOB checks. */
    /* 3a. Compile-time constant absolute write to 0x7FFE0000 -> AV write at 0x7FFE0000. */
    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_kuser_const_write_fault_pc,
              probe_kuser_const_write_recover_pc, 0);
    r = probe_kuser_const_write_exec();
    disarm_fault();
    if (!verify_av("kuser_const_write", r, 1u, GUEST_KUSER_ADDR, GUEST_KUSER_ADDR)) goto done;

    /* 3b. Dynamic write to 0x7FFE0000 and 0x7FFE0FFC -> AV write at exact guest addr. */
    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_write32_fault_pc, probe_write32_recover_pc, 0);
    r = probe_write32_exec(GUEST_KUSER_ADDR, UINT32_C(0xCAFEBABE));
    disarm_fault();
    if (!verify_av("kuser_dyn_write_head", r, 1u, GUEST_KUSER_ADDR, GUEST_KUSER_ADDR)) goto done;

    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_write32_fault_pc, probe_write32_recover_pc, 0);
    r = probe_write32_exec(GUEST_KUSER_END - 4u, UINT32_C(0xCAFEBABE));
    disarm_fault();
    if (!verify_av("kuser_dyn_write_tail", r, 1u, GUEST_KUSER_END - 4u, GUEST_KUSER_END - 4u)) goto done;

    /* 3c. Atomic lock cmpxchg at end of KUSER (0x7FFE0FFC) with matching expected value -> AV write. */
    uint32_t tail_orig = 0, tail_old = 0;
    if (probe_read32_exec(GUEST_KUSER_END - 4u, &tail_orig) != 0) {
        fprintf(stderr, "Failed to read KUSER tail word at 0x7FFE0FFC\n");
        goto done;
    }
    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_lock_cmpxchg32_fault_pc,
              probe_lock_cmpxchg32_recover_pc, 0);
    r = probe_lock_cmpxchg32_exec(GUEST_KUSER_END - 4u, tail_orig, tail_orig ^ 1u, &tail_old);
    disarm_fault();
    if (!verify_av("kuser_lock_cmpxchg_tail", r, 1u, GUEST_KUSER_END - 4u, GUEST_KUSER_END - 4u)) goto done;

    /* 3d. Direct read immediately after KUSER (0x7FFE1000) -> AV read at 0x7FFE1000. */
    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_read8_fault_pc, probe_read8_recover_pc, 0);
    r = probe_read8_exec(GUEST_KUSER_END, &b);
    disarm_fault();
    if (!verify_av("kuser_post_oob_read8", r, 0u, GUEST_KUSER_END, GUEST_KUSER_END)) goto done;

    /* 3e. 16-byte SSE2 read starting at 0x7FFE0FFF (1 byte inside KUSER, 15 bytes past end) ->
     *     MUST fault at 0x7FFE1000, NEVER leak host 16 KiB page padding! */
    arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_read128_fault_pc, probe_read128_recover_pc, 0);
    r = probe_read128_exec(GUEST_KUSER_END - 1u, buf16);
    disarm_fault();
    if (!verify_av("kuser_cross_tail_read128", r, 0u, GUEST_KUSER_END, GUEST_KUSER_END)) goto done;

    /* 3f. ReadProcessMemory crossing 0x7FFE0FFF (16 bytes) must NOT return 16 bytes;
     *     WriteProcessMemory to 0x7FFE0000 must fail. */
    SIZE_T nio = 0;
    if (ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(GUEST_KUSER_END - 1u), buf16, 16u, &nio) &&
        nio == 16u) {
        fprintf(stderr, "ReadProcessMemory(0x7FFE0FFF, 16) erroneously read past KUSER page\n");
        goto done;
    }
    uint32_t dummy_w = UINT32_C(0x11223344);
    if (WriteProcessMemory(GetCurrentProcess(), (LPVOID)GUEST_KUSER_ADDR, &dummy_w, sizeof(dummy_w), &nio)) {
        fprintf(stderr, "WriteProcessMemory(0x7FFE0000) erroneously succeeded\n");
        goto done;
    }

    /* 3g. Pre-KUSER boundary (0x7FFDFFFF and 16-byte straddling read 0x7FFDFFF8 -> 0x7FFE0007).
     *     Always inaccessible on x64; on x86 check VirtualQuery first in case top-down PEB/TEB occupies 0x7FFDF000. */
    MEMORY_BASIC_INFORMATION pre_mbi;
    memset(&pre_mbi, 0, sizeof(pre_mbi));
    int pre_inaccessible = 1;
    if (VirtualQuery((LPCVOID)(GUEST_KUSER_ADDR - 0x1000u), &pre_mbi, sizeof(pre_mbi)) == sizeof(pre_mbi)) {
        if (pre_mbi.State == MEM_COMMIT && (pre_mbi.Protect & 0xFFu) != PAGE_NOACCESS) {
            pre_inaccessible = 0;
        }
    }
#if GUEST_ARCH_BITS == 64u
    if (!pre_inaccessible) {
        fprintf(stderr, "x64 page 0x7FFDF000 before KUSER unexpectedly committed/readable\n");
        goto done;
    }
#endif
    if (pre_inaccessible) {
        arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_read8_fault_pc, probe_read8_recover_pc, 0);
        r = probe_read8_exec(GUEST_KUSER_ADDR - 1u, &b);
        disarm_fault();
        if (!verify_av("kuser_pre_oob_read8", r, 0u, GUEST_KUSER_ADDR - 1u, GUEST_KUSER_ADDR - 1u)) goto done;

        arm_fault(EXCEPTION_ACCESS_VIOLATION, probe_read128_fault_pc, probe_read128_recover_pc, 0);
        r = probe_read128_exec(GUEST_KUSER_ADDR - 8u, buf16);
        disarm_fault();
        if (!verify_av("kuser_pre_cross_read128", r, 0u, GUEST_KUSER_ADDR - 8u, GUEST_KUSER_ADDR - 8u)) goto done;
    }

    if (!probe_run_adv_subpage_smc()) goto done;

    puts("GUEST_ADV_EXCEPTIONS_OK");
    ok = 1;

done:
    disarm_fault();
    if (block) VirtualFree(block, 0, MEM_RELEASE);
    RemoveVectoredExceptionHandler(veh);
    return ok;
}

/* ---------------- 16 KiB subpage inline & non-inline SMC checks ---------------- */

typedef void (*VoidStubFn)(void);
typedef uint32_t (*U32StubFn)(void);

int probe_run_adv_subpage_smc(void)
{
    int ok = 0;
    uint8_t *base = (uint8_t *)VirtualAlloc(NULL, 65536u, MEM_RESERVE, PAGE_NOACCESS);
    if (!base) {
        fprintf(stderr, "SMC VirtualAlloc(64K reserve) failed (Win32 %lu)\n", GetLastError());
        return 0;
    }
    if (!VirtualAlloc(base, 32768u, MEM_COMMIT, PAGE_EXECUTE_READWRITE)) {
        fprintf(stderr, "SMC VirtualAlloc(32K commit RWX) failed (Win32 %lu)\n", GetLastError());
        goto done;
    }

    /* Region A (0x0000..0x3FFF, 16 KiB aligned):
     *   p0 = PAGE_EXECUTE_READWRITE, sibling p1 = PAGE_READWRITE.
     *   When FEX SMC-protects p0 to PAGE_EXECUTE_READ, p1 keeps the 16 KiB host
     *   page writable so p0 relies on 4 KiB subpage trapping.
     *   Execute a generated stub:
     *     push sentinel; pop edi/rdi; mov [moffs], eax/rax; ret
     *   writing into p0 itself (inline SMC via MOV moffs, A3 / 48 A3). */
    uint8_t *p0 = base + 0x0000u;
    uint8_t *p1 = base + 0x1000u;
    DWORD old_prot = 0;
    if (!VirtualProtect(p1, 4096u, PAGE_READWRITE, &old_prot)) {
        fprintf(stderr, "SMC VirtualProtect(p1, RW) failed (Win32 %lu)\n", GetLastError());
        goto done;
    }

    p0[0] = 0xC3u; /* ret: warm up p0 so SMC write-trapping is armed before stub entry */

    uint8_t *stub = p0 + 0x10u;
    uint8_t *target = p0 + 0x800u;
    const uint32_t sentinel32 = UINT32_C(0x13579BDF);
    const uintptr_t sentinel = (uintptr_t)sentinel32;
#if GUEST_ARCH_BITS == 64u
    const uintptr_t store_val = UINT64_C(0xCAFE1234DEADBEEF);
#else
    const uintptr_t store_val = UINT32_C(0xCAFE1234);
#endif
    *(volatile uintptr_t *)target = 0u;

    size_t n = 0;
    stub[n++] = 0x68u; /* push imm32 (sign-extended positive sentinel on x64) */
    memcpy(stub + n, &sentinel32, sizeof(sentinel32));
    n += sizeof(sentinel32);
    stub[n++] = 0x5Fu; /* pop edi / pop rdi */
#if GUEST_ARCH_BITS == 64u
    stub[n++] = 0x48u; /* REX.W */
    stub[n++] = 0xA3u; /* mov [moffs64], rax */
    uint64_t moffs64 = (uint64_t)(uintptr_t)target;
    memcpy(stub + n, &moffs64, sizeof(moffs64));
    n += sizeof(moffs64);
#else
    stub[n++] = 0xA3u; /* mov [moffs32], eax */
    uint32_t moffs32 = (uint32_t)(uintptr_t)target;
    memcpy(stub + n, &moffs32, sizeof(moffs32));
    n += sizeof(moffs32);
#endif
    stub[n++] = 0xC3u; /* ret */

    FlushInstructionCache(GetCurrentProcess(), p0, 4096u);

    ((VoidStubFn)p0)();

    uintptr_t got_di = 0;
    intptr_t sp_delta = -1;
    probe_call_smc_stub(stub, store_val, &got_di, &sp_delta);
    uintptr_t stored = *(const volatile uintptr_t *)target;
    if (got_di != sentinel || sp_delta != 0 || stored != store_val) {
        fprintf(stderr,
                "Inline subpage SMC (MOV moffs) failed: di=0x%" PRIxPTR " (exp 0x%" PRIxPTR
                ") sp_delta=%" PRIdPTR " (exp 0) stored=0x%" PRIxPTR " (exp 0x%" PRIxPTR ")\n",
                got_di, sentinel, sp_delta, stored, store_val);
        goto done;
    }

    /* Region B (0x4000..0x7FFF, 16 KiB aligned):
     *   q0 = PAGE_EXECUTE_READWRITE, sibling q1 = PAGE_READWRITE.
     *   Execute a stub on q0 to arm subpage SMC trapping, then write to q0 from
     *   outside q0 (non-inline subpage SMC write, regression check for ARM64EC
     *   fault-gate retry advancement). */
    uint8_t *q0 = base + 0x4000u;
    uint8_t *q1 = base + 0x5000u;
    if (!VirtualProtect(q1, 4096u, PAGE_READWRITE, &old_prot)) {
        fprintf(stderr, "SMC VirtualProtect(q1, RW) failed (Win32 %lu)\n", GetLastError());
        goto done;
    }

    const uint32_t val1 = UINT32_C(0x12345678);
    const uint32_t val2 = UINT32_C(0x87654321);
    q0[0] = 0xB8u; /* mov eax, imm32 */
    memcpy(q0 + 1u, &val1, sizeof(val1));
    q0[5] = 0xC3u; /* ret */
    *(volatile uint32_t *)(q0 + 0x800u) = 0u;
    FlushInstructionCache(GetCurrentProcess(), q0, 4096u);

    uint32_t r1 = ((U32StubFn)q0)();
    if (r1 != val1) {
        fprintf(stderr, "Non-inline subpage SMC initial call returned 0x%08lX (exp 0x%08lX)\n",
                (unsigned long)r1, (unsigned long)val1);
        goto done;
    }

    /* Patch q0 from outside q0 while q0 is subpage SMC-trapped. */
    *(volatile uint32_t *)(q0 + 1u) = val2;
    FlushInstructionCache(GetCurrentProcess(), q0, 4096u);

    uint32_t r2 = ((U32StubFn)q0)();
    if (r2 != val2) {
        fprintf(stderr, "Non-inline subpage SMC post-patch call returned 0x%08lX (exp 0x%08lX)\n",
                (unsigned long)r2, (unsigned long)val2);
        goto done;
    }

    /* After re-execution re-arms q0, also verify an external data write into q0. */
    if (probe_write32_exec((uintptr_t)(q0 + 0x800u), UINT32_C(0xA5A55A5A)) != 0 ||
        *(const volatile uint32_t *)(q0 + 0x800u) != UINT32_C(0xA5A55A5A)) {
        fprintf(stderr, "Non-inline subpage SMC data write to q0 failed\n");
        goto done;
    }

    puts("GUEST_ADV_SUBPAGE_SMC_OK");
    ok = 1;

done:
    if (base) VirtualFree(base, 0, MEM_RELEASE);
    return ok;
}

/* ---------------- >= 17 concurrent threads FS/GS TEB & PEB check ---------------- */

/* 24 concurrent workers + 1 main thread = 25 concurrent threads (> 16 TEB block size). */
#define GUEST_WORKER_THREADS 24u
#define GUEST_TOTAL_THREADS  (GUEST_WORKER_THREADS + 1u)

typedef struct {
    uint32_t index;
    const GuestImageInfo *info;
    DWORD tls_index;
    uintptr_t expected_peb;
    uintptr_t expected_image_base;
    uintptr_t expected_heap;
    DWORD expected_pid;
    HANDLE release_ev;
    volatile LONG *ready_counter;
    HANDLE all_ready_ev;
    GuestTebSnapshot snap_before;
    GuestTebSnapshot snap_apc;
    GuestTebSnapshot snap_after;
    int apc_ran;
    int ok;
    int err_code;
} WorkerTebState;

static VOID CALLBACK worker_apc_cb(ULONG_PTR param)
{
    WorkerTebState *st = (WorkerTebState *)param;
    probe_capture_teb(&st->snap_apc);
    st->apc_ran = 1;
}

static int validate_teb_snapshot(const GuestTebSnapshot *s, const GuestImageInfo *info,
                                 uintptr_t expected_peb, DWORD expected_pid, DWORD expected_tid,
                                 uintptr_t stack_var_addr)
{
    if (s->teb_self == 0 || s->teb_self != (uintptr_t)NtCurrentTeb()) return 1;
    if (s->peb == 0 || s->peb != expected_peb) return 2;
    if (s->unique_process != (uintptr_t)expected_pid) return 3;
    if (s->unique_thread != (uintptr_t)expected_tid) return 4;
    if (stack_var_addr < s->stack_limit || stack_var_addr >= s->stack_base) return 5;
    if (s->teb_self < info->min_app_addr || s->teb_self > info->max_app_addr) return 6;
    if (s->peb < info->min_app_addr || s->peb > info->max_app_addr) return 7;
#if GUEST_ARCH_BITS == 32u
    if (info->is_wow64 && s->wow32_reserved == 0) return 8;
#endif
    return 0;
}

static DWORD WINAPI worker_teb_proc(LPVOID param)
{
    WorkerTebState *st = (WorkerTebState *)param;
    volatile uint32_t stack_probe = 0xCAFE0000u ^ st->index;
    uintptr_t stack_addr = (uintptr_t)&stack_probe;
    DWORD tid = GetCurrentThreadId();

    uintptr_t tls_token = (uintptr_t)(0x544C5300u + st->index);
    if (!TlsSetValue(st->tls_index, (LPVOID)tls_token)) {
        st->err_code = 10;
        goto signal_and_wait;
    }

    probe_capture_teb(&st->snap_before);
    int v = validate_teb_snapshot(&st->snap_before, st->info, st->expected_peb,
                                  st->expected_pid, tid, stack_addr);
    if (v != 0) {
        st->err_code = 20 + v;
        goto signal_and_wait;
    }

    /* Validate PEB fields read directly through FS:[0x30] / GS:[0x60]. */
    const uint8_t *peb_bytes = (const uint8_t *)st->snap_before.peb;
    uintptr_t peb_img = 0, peb_ldr = 0, peb_params = 0, peb_heap = 0;
    memcpy(&peb_img, peb_bytes + PEB_OFF_IMAGE_BASE, sizeof(peb_img));
    memcpy(&peb_ldr, peb_bytes + PEB_OFF_LDR, sizeof(peb_ldr));
    memcpy(&peb_params, peb_bytes + PEB_OFF_PROCESS_PARAMS, sizeof(peb_params));
    memcpy(&peb_heap, peb_bytes + PEB_OFF_PROCESS_HEAP, sizeof(peb_heap));
    if (peb_img != st->expected_image_base || peb_ldr == 0 ||
        peb_params == 0 || peb_heap != st->expected_heap) {
        st->err_code = 40;
        goto signal_and_wait;
    }

    /* Trigger a kernel -> user nested APC callback and verify FS/GS TEB & PEB inside & after. */
    if (!QueueUserAPC(worker_apc_cb, GetCurrentThread(), (ULONG_PTR)st)) {
        st->err_code = 50;
        goto signal_and_wait;
    }
    SleepEx(0, TRUE);
    probe_capture_teb(&st->snap_after);

    if (!st->apc_ran ||
        st->snap_apc.teb_self != st->snap_before.teb_self ||
        st->snap_apc.peb != st->snap_before.peb ||
        st->snap_apc.unique_thread != (uintptr_t)tid ||
        st->snap_after.teb_self != st->snap_before.teb_self ||
        st->snap_after.peb != st->snap_before.peb) {
        st->err_code = 60;
        goto signal_and_wait;
    }

    if ((uintptr_t)TlsGetValue(st->tls_index) != tls_token) {
        st->err_code = 70;
        goto signal_and_wait;
    }

    st->ok = 1;

signal_and_wait:
    /* Hold all 24 workers alive concurrently until the barrier releases them so TEB
     * blocks cannot be recycled sequentially. */
    if (InterlockedIncrement(st->ready_counter) == (LONG)GUEST_WORKER_THREADS) {
        SetEvent(st->all_ready_ev);
    }
    WaitForSingleObject(st->release_ev, 30000u);

    /* Re-verify TLS & TEB once more after waking from concurrent wait. */
    if (st->ok) {
        GuestTebSnapshot post_wait;
        probe_capture_teb(&post_wait);
        if (post_wait.teb_self != st->snap_before.teb_self ||
            post_wait.peb != st->expected_peb ||
            (uintptr_t)TlsGetValue(st->tls_index) != tls_token) {
            st->ok = 0;
            st->err_code = 80;
        }
    }
    return st->ok ? 0u : (DWORD)st->err_code;
}

int probe_run_adv_threads17(const GuestImageInfo *info)
{
    volatile uint32_t main_stack_var = 0x11112222u;
    GuestTebSnapshot main_snap;
    probe_capture_teb(&main_snap);
    DWORD pid = GetCurrentProcessId();
    DWORD main_tid = GetCurrentThreadId();
    uintptr_t image_base = (uintptr_t)GetModuleHandleA(NULL);
    uintptr_t proc_heap = (uintptr_t)GetProcessHeap();

    int mv = validate_teb_snapshot(&main_snap, info, main_snap.peb, pid, main_tid, (uintptr_t)&main_stack_var);
    if (mv != 0) {
        fprintf(stderr, "Main thread TEB validation failed (code %d)\n", mv);
        return 0;
    }

    DWORD tls_idx = TlsAlloc();
    if (tls_idx == TLS_OUT_OF_INDEXES) {
        fprintf(stderr, "TlsAlloc failed (Win32 %lu)\n", GetLastError());
        return 0;
    }
    HANDLE all_ready_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE release_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!all_ready_ev || !release_ev) {
        fprintf(stderr, "CreateEventA for thread barrier failed (Win32 %lu)\n", GetLastError());
        if (all_ready_ev) CloseHandle(all_ready_ev);
        if (release_ev) CloseHandle(release_ev);
        TlsFree(tls_idx);
        return 0;
    }

    WorkerTebState states[GUEST_WORKER_THREADS];
    HANDLE handles[GUEST_WORKER_THREADS];
    memset(states, 0, sizeof(states));
    memset(handles, 0, sizeof(handles));
    volatile LONG ready_counter = 0;

    uint32_t created = 0;
    for (uint32_t i = 0; i < GUEST_WORKER_THREADS; ++i) {
        states[i].index = i + 1u;
        states[i].info = info;
        states[i].tls_index = tls_idx;
        states[i].expected_peb = main_snap.peb;
        states[i].expected_image_base = image_base;
        states[i].expected_heap = proc_heap;
        states[i].expected_pid = pid;
        states[i].release_ev = release_ev;
        states[i].ready_counter = &ready_counter;
        states[i].all_ready_ev = all_ready_ev;
        handles[i] = CreateThread(NULL, 0, worker_teb_proc, &states[i], 0, NULL);
        if (!handles[i]) {
            fprintf(stderr, "CreateThread[%u] failed (Win32 %lu)\n", i, GetLastError());
            break;
        }
        ++created;
    }

    int ok = 0;
    if (created == GUEST_WORKER_THREADS) {
        DWORD w = WaitForSingleObject(all_ready_ev, 25000u);
        if (w != WAIT_OBJECT_0) {
            fprintf(stderr, "Timed out waiting for %u concurrent threads (ready=%ld)\n",
                    GUEST_WORKER_THREADS, ready_counter);
        }
    }

    SetEvent(release_ev);
    for (uint32_t i = 0; i < created; ++i) {
        WaitForSingleObject(handles[i], 25000u);
        CloseHandle(handles[i]);
    }

    if (created != GUEST_WORKER_THREADS) {
        goto cleanup;
    }

    uintptr_t all_tebs[GUEST_TOTAL_THREADS];
    all_tebs[0] = main_snap.teb_self;
    uintptr_t min_teb = main_snap.teb_self;
    uintptr_t max_teb = main_snap.teb_self;

    for (uint32_t i = 0; i < GUEST_WORKER_THREADS; ++i) {
        if (!states[i].ok) {
            fprintf(stderr, "Concurrent thread[%u] failed (err=%d)\n", i + 1u, states[i].err_code);
            goto cleanup;
        }
        uintptr_t t = states[i].snap_before.teb_self;
        all_tebs[i + 1u] = t;
        if (t < min_teb) min_teb = t;
        if (t > max_teb) max_teb = t;
    }

    /* Confirm all 25 concurrent TEBs are pairwise distinct. */
    uint32_t distinct = 0;
    for (uint32_t i = 0; i < GUEST_TOTAL_THREADS; ++i) {
        int dup = 0;
        for (uint32_t j = 0; j < i; ++j) {
            if (all_tebs[i] == all_tebs[j]) {
                dup = 1;
                break;
            }
        }
        if (dup) {
            fprintf(stderr, "Duplicate TEB address 0x%" PRIxPTR " among concurrent threads\n", all_tebs[i]);
            goto cleanup;
        }
        ++distinct;
    }

    printf("GUEST_ADV_THREADS_OK count=%u distinct_tebs=%u peb=0x%" PRIxPTR " teb_span=0x%" PRIxPTR "\n",
           GUEST_TOTAL_THREADS, distinct, main_snap.peb, max_teb - min_teb);
    ok = 1;

cleanup:
    CloseHandle(all_ready_ev);
    CloseHandle(release_ev);
    TlsFree(tls_idx);
    return ok;
}
