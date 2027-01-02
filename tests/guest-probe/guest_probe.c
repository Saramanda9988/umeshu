/* Umeshu A2 / B2 / C1 Windows guest address-space probe entry point (x86 & x64).
 *
 * Suites:
 *   basic      - Image/relocation check, memory R/W/protect, KUSER const+dyn reads, basic thread
 *   advanced   - Hardware OOB/RO/16K-mixed/KUSER exceptions, 25 concurrent threads TEB/PEB, IPC
 *   all        - Both basic and advanced suites
 *   memory | kuser | thread | exceptions | smc | threads17 | ipc - Individual sub-tests
 *
 * Returns exit code 42 on pass, non-42 on failure.
 */
#include "common.h"

static int get_self_path(char *buf, DWORD cap)
{
    DWORD n = GetModuleFileNameA(NULL, buf, cap);
    if (n == 0 || n >= cap) {
        fprintf(stderr, "GetModuleFileNameA failed (Win32 %lu)\n", GetLastError());
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);

    /* Internal IPC child modes invoked by parent (same-arch or x64 launcher). */
    if (argc == 6 && strcmp(argv[1], "--ipc-worker") == 0) {
        return probe_run_ipc_worker(argv[2], argv[3], argv[4], argv[5]);
    }
    if (argc == 5 && strcmp(argv[1], "--ipc-reuse") == 0) {
        return probe_run_ipc_reuse_worker(argv[2], argv[3], argv[4]);
    }

    const char *suite = "basic";
    if (argc == 2) {
        suite = argv[1];
    } else if (argc == 3 && strcmp(argv[1], "--suite") == 0) {
        suite = argv[2];
    } else if (argc != 1) {
        fprintf(stderr, "Usage: guest_probe [basic|advanced|all|memory|kuser|thread|exceptions|smc|threads17|ipc]\n");
        return 2;
    }

    printf("GUEST_PROBE_START version=%u arch=%s ptr_size=%u pid=%lu suite=%s\n",
           GUEST_PROBE_VERSION, GUEST_ARCH_NAME, (unsigned)sizeof(void *),
           GetCurrentProcessId(), suite);

    GuestImageInfo info;
    if (!probe_inspect_image(&info)) {
        return 3;
    }

    if (strcmp(suite, "basic") == 0) {
        if (!probe_run_basic_memory(&info)) return 10;
        if (!probe_run_basic_kuser()) return 11;
        if (!probe_run_basic_thread(&info)) return 12;
        puts("GUEST_BASIC_PASS");
        return GUEST_EXIT_PASS;
    }

    if (strcmp(suite, "advanced") == 0) {
        char self_path[MAX_PATH];
        if (!get_self_path(self_path, sizeof(self_path))) return 19;
        if (!probe_run_adv_exceptions()) return 20;
        if (!probe_run_adv_threads17(&info)) return 21;
        if (!probe_run_ipc_parent(self_path, GUEST_ARCH_BITS)) return 22;
        puts("GUEST_ADV_IPC_OK");
        puts("GUEST_ADV_PASS");
        return GUEST_EXIT_PASS;
    }

    if (strcmp(suite, "all") == 0) {
        char self_path[MAX_PATH];
        if (!get_self_path(self_path, sizeof(self_path))) return 19;
        if (!probe_run_basic_memory(&info)) return 10;
        if (!probe_run_basic_kuser()) return 11;
        if (!probe_run_basic_thread(&info)) return 12;
        puts("GUEST_BASIC_PASS");
        if (!probe_run_adv_exceptions()) return 20;
        if (!probe_run_adv_threads17(&info)) return 21;
        if (!probe_run_ipc_parent(self_path, GUEST_ARCH_BITS)) return 22;
        puts("GUEST_ADV_IPC_OK");
        puts("GUEST_ADV_PASS");
        puts("GUEST_ALL_PASS");
        return GUEST_EXIT_PASS;
    }

    /* Granular sub-tests for focused triage. */
    if (strcmp(suite, "memory") == 0) {
        return probe_run_basic_memory(&info) ? GUEST_EXIT_PASS : 10;
    }
    if (strcmp(suite, "kuser") == 0) {
        return probe_run_basic_kuser() ? GUEST_EXIT_PASS : 11;
    }
    if (strcmp(suite, "thread") == 0) {
        return probe_run_basic_thread(&info) ? GUEST_EXIT_PASS : 12;
    }
    if (strcmp(suite, "exceptions") == 0) {
        return probe_run_adv_exceptions() ? GUEST_EXIT_PASS : 20;
    }
    if (strcmp(suite, "smc") == 0) {
        return probe_run_adv_subpage_smc() ? GUEST_EXIT_PASS : 23;
    }
    if (strcmp(suite, "threads17") == 0) {
        return probe_run_adv_threads17(&info) ? GUEST_EXIT_PASS : 21;
    }
    if (strcmp(suite, "ipc") == 0) {
        char self_path[MAX_PATH];
        if (!get_self_path(self_path, sizeof(self_path))) return 19;
        if (!probe_run_ipc_parent(self_path, GUEST_ARCH_BITS)) return 22;
        puts("GUEST_ADV_IPC_OK");
        return GUEST_EXIT_PASS;
    }

    fprintf(stderr, "Unknown suite: %s\n", suite);
    return 2;
}
