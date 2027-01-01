/* Shared-section and cross-process remote memory access checks (same-arch and x64 -> x86). */
#include "common.h"

static int spawn_child(const char *exe_path, char *cmd_line, PROCESS_INFORMATION *pi)
{
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(pi, 0, sizeof(*pi));
    fflush(stdout);
    fflush(stderr);
    if (!CreateProcessA(exe_path, cmd_line, NULL, NULL, TRUE, 0, NULL, NULL, &si, pi)) {
        fprintf(stderr, "CreateProcessA(%s) failed (Win32 %lu)\n", exe_path, GetLastError());
        return 0;
    }
    return 1;
}

int probe_run_ipc_worker(const char *map_name, const char *ready_ev_name,
                         const char *go_ev_name, const char *done_ev_name)
{
    HANDLE hmap = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, map_name);
    HANDLE hready = OpenEventA(EVENT_MODIFY_STATE, FALSE, ready_ev_name);
    HANDLE hgo = OpenEventA(SYNCHRONIZE, FALSE, go_ev_name);
    HANDLE hdone = OpenEventA(EVENT_MODIFY_STATE, FALSE, done_ev_name);
    uint8_t *shm_raw = NULL;
    uint8_t *remote_buf = NULL;
    uint8_t *private_buf = NULL;
    int exit_code = 1;

    if (!hmap || !hready || !hgo || !hdone) {
        fprintf(stderr, "IPC worker failed to open kernel objects (Win32 %lu)\n", GetLastError());
        goto cleanup;
    }
    shm_raw = (uint8_t *)MapViewOfFile(hmap, FILE_MAP_ALL_ACCESS, 0, 0, GUEST_IPC_SHM_SIZE);
    if (!shm_raw) {
        fprintf(stderr, "IPC worker MapViewOfFile failed (Win32 %lu)\n", GetLastError());
        goto cleanup;
    }
    GuestIpcShared *shm = (GuestIpcShared *)shm_raw;
    if (shm->magic != GUEST_IPC_MAGIC || shm->version != GUEST_IPC_VERSION ||
        shm->parent_shared_cookie != GUEST_IPC_PARENT_COOKIE) {
        fprintf(stderr, "IPC worker invalid shared header\n");
        goto cleanup;
    }

    remote_buf = (uint8_t *)VirtualAlloc(NULL, GUEST_IPC_REMOTE_SIZE,
                                         MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    private_buf = (uint8_t *)VirtualAlloc(NULL, 4096u,
                                          MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote_buf || !private_buf) {
        fprintf(stderr, "IPC worker VirtualAlloc failed (Win32 %lu)\n", GetLastError());
        goto cleanup;
    }
    *(volatile uint64_t *)remote_buf = GUEST_IPC_CHILD_REMOTE_M;
    *(volatile uint64_t *)(remote_buf + 4096u) = 0;
    *(volatile uint64_t *)private_buf = GUEST_IPC_CHILD_PRIV_M;

    BOOL wow64 = FALSE;
    IsWow64Process(GetCurrentProcess(), &wow64);

    shm->child_pid = GetCurrentProcessId();
    shm->child_arch_bits = GUEST_ARCH_BITS;
    shm->child_wow64 = (wow64 != FALSE) ? 1u : 0u;
    shm->child_remote_buf = (uint64_t)(uintptr_t)remote_buf;
    shm->child_private_buf = (uint64_t)(uintptr_t)private_buf;
    shm->child_remote_magic = GUEST_IPC_CHILD_REMOTE_M;
    shm->child_shared_cookie = GUEST_IPC_CHILD_COOKIE;
    shm->child_kuser_mult = probe_kuser_const_read32_mult();
    shm->child_kuser_major = probe_kuser_const_read32_major();
    shm->child_kuser_systime = probe_kuser_system_time_const();
    MemoryBarrier();
    shm->child_ready = 1u;

    SetEvent(hready);

    if (WaitForSingleObject(hgo, 25000u) != WAIT_OBJECT_0) {
        shm->child_verify_err = 1u;
        goto signal_done;
    }

    uint64_t observed_remote = *(const volatile uint64_t *)(remote_buf + 4096u);
    uint64_t observed_page2 = *(const volatile uint64_t *)(shm_raw + 4096u);
    uint64_t observed_priv = *(const volatile uint64_t *)private_buf;

    if (observed_remote != shm->parent_write_magic || observed_remote != GUEST_IPC_PARENT_WRITE_M) {
        shm->child_verify_err = 2u;
    } else if (observed_page2 != GUEST_IPC_SHM_PAGE2_M) {
        shm->child_verify_err = 3u;
    } else if (observed_priv != GUEST_IPC_CHILD_PRIV_M) {
        shm->child_verify_err = 4u;
    } else {
        shm->child_verify_ok = 1u;
        exit_code = GUEST_EXIT_PASS;
    }

signal_done:
    MemoryBarrier();
    SetEvent(hdone);

cleanup:
    if (private_buf) VirtualFree(private_buf, 0, MEM_RELEASE);
    if (remote_buf) VirtualFree(remote_buf, 0, MEM_RELEASE);
    if (shm_raw) UnmapViewOfFile(shm_raw);
    if (hdone) CloseHandle(hdone);
    if (hgo) CloseHandle(hgo);
    if (hready) CloseHandle(hready);
    if (hmap) CloseHandle(hmap);
    return exit_code;
}

int probe_run_ipc_reuse_worker(const char *map_name, const char *ready_ev_name, const char *go_ev_name)
{
    HANDLE hmap = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, map_name);
    HANDLE hready = OpenEventA(EVENT_MODIFY_STATE, FALSE, ready_ev_name);
    HANDLE hgo = OpenEventA(SYNCHRONIZE, FALSE, go_ev_name);
    uint8_t *shm_raw = NULL;
    uint8_t *buf = NULL;
    int exit_code = 1;

    if (!hmap || !hready || !hgo) goto cleanup;
    shm_raw = (uint8_t *)MapViewOfFile(hmap, FILE_MAP_ALL_ACCESS, 0, 0, GUEST_IPC_SHM_SIZE);
    if (!shm_raw) goto cleanup;
    GuestIpcShared *shm = (GuestIpcShared *)shm_raw;

    buf = (uint8_t *)VirtualAlloc(NULL, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) goto cleanup;
    *(volatile uint64_t *)buf = GUEST_IPC_REUSE_CHILD_M;

    shm->reuse_child_pid = GetCurrentProcessId();
    shm->reuse_child_buf = (uint64_t)(uintptr_t)buf;
    MemoryBarrier();
    shm->reuse_child_ready = 1u;

    SetEvent(hready);
    if (WaitForSingleObject(hgo, 25000u) == WAIT_OBJECT_0) {
        exit_code = GUEST_EXIT_PASS;
    }

cleanup:
    if (buf) VirtualFree(buf, 0, MEM_RELEASE);
    if (shm_raw) UnmapViewOfFile(shm_raw);
    if (hgo) CloseHandle(hgo);
    if (hready) CloseHandle(hready);
    if (hmap) CloseHandle(hmap);
    return exit_code;
}

int probe_run_ipc_parent(const char *child_exe_path, uint32_t expected_child_bits)
{
    DWORD pid = GetCurrentProcessId();
    DWORD nonce = GetTickCount();

    char map_name[96], ev_ready_name[96], ev_go_name[96], ev_done_name[96];
    char ev_c_ready_name[96], ev_c_go_name[96];
    snprintf(map_name, sizeof(map_name), "Local\\UmeshuGuestMap_%lu_%lu", pid, nonce);
    snprintf(ev_ready_name, sizeof(ev_ready_name), "Local\\UmeshuGuestReady_%lu_%lu", pid, nonce);
    snprintf(ev_go_name, sizeof(ev_go_name), "Local\\UmeshuGuestGo_%lu_%lu", pid, nonce);
    snprintf(ev_done_name, sizeof(ev_done_name), "Local\\UmeshuGuestDone_%lu_%lu", pid, nonce);
    snprintf(ev_c_ready_name, sizeof(ev_c_ready_name), "Local\\UmeshuGuestCReady_%lu_%lu", pid, nonce);
    snprintf(ev_c_go_name, sizeof(ev_c_go_name), "Local\\UmeshuGuestCGo_%lu_%lu", pid, nonce);

    HANDLE hmap = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                     0, (DWORD)GUEST_IPC_SHM_SIZE, map_name);
    HANDLE hready = CreateEventA(NULL, TRUE, FALSE, ev_ready_name);
    HANDLE hgo = CreateEventA(NULL, TRUE, FALSE, ev_go_name);
    HANDLE hdone = CreateEventA(NULL, TRUE, FALSE, ev_done_name);
    HANDLE hc_ready = CreateEventA(NULL, TRUE, FALSE, ev_c_ready_name);
    HANDLE hc_go = CreateEventA(NULL, TRUE, FALSE, ev_c_go_name);
    uint8_t *shm_raw = NULL;
    uint8_t *parent_priv = NULL;
    PROCESS_INFORMATION pi_b;
    PROCESS_INFORMATION pi_c;
    memset(&pi_b, 0, sizeof(pi_b));
    memset(&pi_c, 0, sizeof(pi_c));
    int ok = 0;

    if (!hmap || !hready || !hgo || !hdone || !hc_ready || !hc_go) {
        fprintf(stderr, "IPC parent failed to create kernel objects (Win32 %lu)\n", GetLastError());
        goto cleanup;
    }
    shm_raw = (uint8_t *)MapViewOfFile(hmap, FILE_MAP_ALL_ACCESS, 0, 0, GUEST_IPC_SHM_SIZE);
    parent_priv = (uint8_t *)VirtualAlloc(NULL, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!shm_raw || !parent_priv) {
        fprintf(stderr, "IPC parent MapViewOfFile/VirtualAlloc failed (Win32 %lu)\n", GetLastError());
        goto cleanup;
    }

    const uint64_t parent_priv_magic = UINT64_C(0x13572468AABBCCDD);
    *(volatile uint64_t *)parent_priv = parent_priv_magic;

    memset(shm_raw, 0, GUEST_IPC_SHM_SIZE);
    GuestIpcShared *shm = (GuestIpcShared *)shm_raw;
    shm->magic = GUEST_IPC_MAGIC;
    shm->version = GUEST_IPC_VERSION;
    shm->parent_pid = pid;
    shm->parent_arch_bits = GUEST_ARCH_BITS;
    shm->parent_shared_cookie = GUEST_IPC_PARENT_COOKIE;

    char cmd_b[1024];
    snprintf(cmd_b, sizeof(cmd_b), "\"%s\" --ipc-worker %s %s %s %s",
             child_exe_path, map_name, ev_ready_name, ev_go_name, ev_done_name);
    if (!spawn_child(child_exe_path, cmd_b, &pi_b)) goto cleanup;

    if (WaitForSingleObject(hready, 25000u) != WAIT_OBJECT_0) {
        fprintf(stderr, "Timed out waiting for IPC child B ready\n");
        TerminateProcess(pi_b.hProcess, 1);
        goto cleanup;
    }
    MemoryBarrier();

    if (!shm->child_ready || shm->child_pid != pi_b.dwProcessId ||
        shm->child_arch_bits != expected_child_bits ||
        shm->child_shared_cookie != GUEST_IPC_CHILD_COOKIE ||
        shm->child_remote_magic != GUEST_IPC_CHILD_REMOTE_M ||
        shm->child_remote_buf == 0) {
        fprintf(stderr, "IPC child B handshake invalid (ready=%u pid=%u/%lu bits=%u/%u)\n",
                shm->child_ready, shm->child_pid, pi_b.dwProcessId,
                shm->child_arch_bits, expected_child_bits);
        SetEvent(hgo);
        goto cleanup;
    }
    if (expected_child_bits == 32u && shm->child_remote_buf >= UINT64_C(0x100000000)) {
        fprintf(stderr, "32-bit child reported non-32-bit remote_buf=0x%" PRIx64 "\n",
                shm->child_remote_buf);
        SetEvent(hgo);
        goto cleanup;
    }

    uint32_t parent_mult = probe_kuser_const_read32_mult();
    uint32_t parent_major = probe_kuser_const_read32_major();
    if (shm->child_kuser_mult != parent_mult || shm->child_kuser_major != parent_major) {
        fprintf(stderr, "Child KUSER mismatch vs parent: mult=%u/%u major=%u/%u\n",
                shm->child_kuser_mult, parent_mult, shm->child_kuser_major, parent_major);
        SetEvent(hgo);
        goto cleanup;
    }

    /* Remote memory operations against Child B. */
    LPCVOID remote_ptr = (LPCVOID)(uintptr_t)shm->child_remote_buf;
    MEMORY_BASIC_INFORMATION mbi;
    memset(&mbi, 0, sizeof(mbi));
    if (VirtualQueryEx(pi_b.hProcess, remote_ptr, &mbi, sizeof(mbi)) != sizeof(mbi) ||
        mbi.BaseAddress != remote_ptr ||
        mbi.RegionSize < GUEST_IPC_REMOTE_SIZE ||
        mbi.State != MEM_COMMIT ||
        mbi.Protect != PAGE_READWRITE) {
        fprintf(stderr, "VirtualQueryEx(child B remote_buf) failed/mismatch (Win32 %lu state=0x%lx prot=0x%lx)\n",
                GetLastError(), mbi.State, mbi.Protect);
        SetEvent(hgo);
        goto cleanup;
    }

    uint64_t read_back = 0;
    SIZE_T nio = 0;
    if (!ReadProcessMemory(pi_b.hProcess, remote_ptr, &read_back, sizeof(read_back), &nio) ||
        nio != sizeof(read_back) || read_back != GUEST_IPC_CHILD_REMOTE_M) {
        fprintf(stderr, "ReadProcessMemory(child B remote_buf) failed (val=0x%" PRIx64 " Win32 %lu)\n",
                read_back, GetLastError());
        SetEvent(hgo);
        goto cleanup;
    }

    /* Remote read of Child B's KUSER_SHARED_DATA (0x7FFE0000) and write rejection. */
    uint8_t remote_kuser[64];
    if (!ReadProcessMemory(pi_b.hProcess, (LPCVOID)GUEST_KUSER_ADDR, remote_kuser, sizeof(remote_kuser), &nio) ||
        nio != sizeof(remote_kuser)) {
        fprintf(stderr, "ReadProcessMemory(child B KUSER) failed (Win32 %lu)\n", GetLastError());
        SetEvent(hgo);
        goto cleanup;
    }
    uint32_t remote_mult = 0;
    memcpy(&remote_mult, remote_kuser + KUSER_OFF_TICK_MULTIPLIER, sizeof(remote_mult));
    if (remote_mult != parent_mult) {
        fprintf(stderr, "Remote KUSER TickCountMultiplier mismatch (%u != %u)\n", remote_mult, parent_mult);
        SetEvent(hgo);
        goto cleanup;
    }
    uint32_t bad_write = UINT32_C(0xDEADC0DE);
    if (WriteProcessMemory(pi_b.hProcess, (LPVOID)GUEST_KUSER_ADDR, &bad_write, sizeof(bad_write), &nio)) {
        fprintf(stderr, "WriteProcessMemory(child B KUSER) erroneously succeeded\n");
        SetEvent(hgo);
        goto cleanup;
    }

    /* Write into Child B's second page of remote_buf + second page of shared section. */
    uint64_t write_val = GUEST_IPC_PARENT_WRITE_M;
    LPVOID remote_page2 = (LPVOID)((uintptr_t)shm->child_remote_buf + 4096u);
    if (!WriteProcessMemory(pi_b.hProcess, remote_page2, &write_val, sizeof(write_val), &nio) ||
        nio != sizeof(write_val)) {
        fprintf(stderr, "WriteProcessMemory(child B remote_buf+4K) failed (Win32 %lu)\n", GetLastError());
        SetEvent(hgo);
        goto cleanup;
    }
    shm->parent_write_magic = write_val;
    *(volatile uint64_t *)(shm_raw + 4096u) = GUEST_IPC_SHM_PAGE2_M;
    MemoryBarrier();

    /* VirtualAllocEx / WriteProcessMemory / ReadProcessMemory / VirtualProtectEx / VirtualFreeEx. */
    LPVOID remote_alloc = VirtualAllocEx(pi_b.hProcess, NULL, 4096u,
                                         MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote_alloc) {
        fprintf(stderr, "VirtualAllocEx(child B) failed (Win32 %lu)\n", GetLastError());
        SetEvent(hgo);
        goto cleanup;
    }
    if (expected_child_bits == 32u && (uint64_t)(uintptr_t)remote_alloc >= UINT64_C(0x100000000)) {
        fprintf(stderr, "VirtualAllocEx on 32-bit child returned >4GiB address 0x%" PRIxPTR "\n",
                (uintptr_t)remote_alloc);
        VirtualFreeEx(pi_b.hProcess, remote_alloc, 0, MEM_RELEASE);
        SetEvent(hgo);
        goto cleanup;
    }
    uint64_t alloc_val = GUEST_IPC_ALLOC_EX_M, alloc_read = 0;
    DWORD old_prot = 0;
    if (!WriteProcessMemory(pi_b.hProcess, remote_alloc, &alloc_val, sizeof(alloc_val), &nio) ||
        nio != sizeof(alloc_val) ||
        !ReadProcessMemory(pi_b.hProcess, remote_alloc, &alloc_read, sizeof(alloc_read), &nio) ||
        nio != sizeof(alloc_read) || alloc_read != alloc_val ||
        !VirtualProtectEx(pi_b.hProcess, remote_alloc, 4096u, PAGE_READONLY, &old_prot) ||
        old_prot != PAGE_READWRITE ||
        VirtualQueryEx(pi_b.hProcess, remote_alloc, &mbi, sizeof(mbi)) != sizeof(mbi) ||
        mbi.Protect != PAGE_READONLY) {
        fprintf(stderr, "VirtualAllocEx/ProtectEx round-trip failed (Win32 %lu)\n", GetLastError());
        VirtualFreeEx(pi_b.hProcess, remote_alloc, 0, MEM_RELEASE);
        SetEvent(hgo);
        goto cleanup;
    }
    uint64_t ro_reject = UINT64_C(0xBAD0BAD0BAD0BAD0);
    if (WriteProcessMemory(pi_b.hProcess, remote_alloc, &ro_reject, sizeof(ro_reject), &nio)) {
        fprintf(stderr, "WriteProcessMemory on remote PAGE_READONLY page erroneously succeeded\n");
        VirtualFreeEx(pi_b.hProcess, remote_alloc, 0, MEM_RELEASE);
        SetEvent(hgo);
        goto cleanup;
    }
    if (!VirtualFreeEx(pi_b.hProcess, remote_alloc, 0, MEM_RELEASE)) {
        fprintf(stderr, "VirtualFreeEx(child B) failed (Win32 %lu)\n", GetLastError());
        SetEvent(hgo);
        goto cleanup;
    }

    /* Let Child B verify our remote & shared writes and exit cleanly with 42. */
    SetEvent(hgo);
    if (WaitForSingleObject(hdone, 25000u) != WAIT_OBJECT_0 ||
        WaitForSingleObject(pi_b.hProcess, 25000u) != WAIT_OBJECT_0) {
        fprintf(stderr, "Timed out waiting for IPC child B completion\n");
        TerminateProcess(pi_b.hProcess, 1);
        goto cleanup;
    }
    DWORD exit_b = 0;
    GetExitCodeProcess(pi_b.hProcess, &exit_b);
    if (!shm->child_verify_ok || exit_b != GUEST_EXIT_PASS) {
        fprintf(stderr, "IPC child B verification failed (ok=%u err=%u exit=%lu)\n",
                shm->child_verify_ok, shm->child_verify_err, exit_b);
        goto cleanup;
    }
    if (*(const volatile uint64_t *)parent_priv != parent_priv_magic) {
        fprintf(stderr, "Parent private page modified unexpectedly\n");
        goto cleanup;
    }

    /* Exit-race / stale-handle isolation: keep exited Child B handle open while Child C runs.
     * Reading Child B's exited handle MUST fail even while Child C is alive! */
    char cmd_c[1024];
    snprintf(cmd_c, sizeof(cmd_c), "\"%s\" --ipc-reuse %s %s %s",
             child_exe_path, map_name, ev_c_ready_name, ev_c_go_name);
    if (!spawn_child(child_exe_path, cmd_c, &pi_c)) goto cleanup;

    if (WaitForSingleObject(hc_ready, 25000u) != WAIT_OBJECT_0) {
        fprintf(stderr, "Timed out waiting for IPC child C ready\n");
        TerminateProcess(pi_c.hProcess, 1);
        goto cleanup;
    }
    MemoryBarrier();

    uint64_t stale_val = 0;
    if (ReadProcessMemory(pi_b.hProcess, remote_ptr, &stale_val, sizeof(stale_val), &nio)) {
        fprintf(stderr, "Stale handle to exited Child B erroneously succeeded ReadProcessMemory\n");
        SetEvent(hc_go);
        goto cleanup;
    }
    if (VirtualAllocEx(pi_b.hProcess, NULL, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != NULL) {
        fprintf(stderr, "Stale handle to exited Child B erroneously succeeded VirtualAllocEx\n");
        SetEvent(hc_go);
        goto cleanup;
    }

    uint64_t child_c_val = 0;
    if (!shm->reuse_child_ready || shm->reuse_child_buf == 0 ||
        !ReadProcessMemory(pi_c.hProcess, (LPCVOID)(uintptr_t)shm->reuse_child_buf,
                           &child_c_val, sizeof(child_c_val), &nio) ||
        nio != sizeof(child_c_val) || child_c_val != GUEST_IPC_REUSE_CHILD_M) {
        fprintf(stderr, "ReadProcessMemory(child C) failed (val=0x%" PRIx64 " Win32 %lu)\n",
                child_c_val, GetLastError());
        SetEvent(hc_go);
        goto cleanup;
    }

    SetEvent(hc_go);
    if (WaitForSingleObject(pi_c.hProcess, 25000u) != WAIT_OBJECT_0) {
        fprintf(stderr, "Timed out waiting for IPC child C exit\n");
        TerminateProcess(pi_c.hProcess, 1);
        goto cleanup;
    }
    DWORD exit_c = 0;
    GetExitCodeProcess(pi_c.hProcess, &exit_c);
    if (exit_c != GUEST_EXIT_PASS) {
        fprintf(stderr, "IPC child C unexpected exit code %lu\n", exit_c);
        goto cleanup;
    }

    ok = 1;

cleanup:
    if (pi_c.hThread) CloseHandle(pi_c.hThread);
    if (pi_c.hProcess) CloseHandle(pi_c.hProcess);
    if (pi_b.hThread) CloseHandle(pi_b.hThread);
    if (pi_b.hProcess) CloseHandle(pi_b.hProcess);
    if (parent_priv) VirtualFree(parent_priv, 0, MEM_RELEASE);
    if (shm_raw) UnmapViewOfFile(shm_raw);
    if (hc_go) CloseHandle(hc_go);
    if (hc_ready) CloseHandle(hc_ready);
    if (hdone) CloseHandle(hdone);
    if (hgo) CloseHandle(hgo);
    if (hready) CloseHandle(hready);
    if (hmap) CloseHandle(hmap);
    return ok;
}
