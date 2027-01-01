/* 64-bit launcher verifying x64 -> x86 WoW64 process creation and cross-arch IPC. */
#include "common.h"

#if GUEST_ARCH_BITS != 64u
#error "launcher_x64.c must be compiled as x86_64"
#endif

static int resolve_sibling_path(const char *child_name, char *out, size_t cap)
{
    char self_path[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, self_path, sizeof(self_path));
    if (len == 0 || len >= sizeof(self_path)) {
        fprintf(stderr, "GetModuleFileNameA failed (Win32 %lu)\n", GetLastError());
        return 0;
    }
    char *sep = strrchr(self_path, '\\');
    char *sep2 = strrchr(self_path, '/');
    if (sep2 && (!sep || sep2 > sep)) sep = sep2;
    if (sep) {
        sep[1] = '\0';
        int n = snprintf(out, cap, "%s%s", self_path, child_name);
        return n > 0 && (size_t)n < cap;
    }
    int n = snprintf(out, cap, "%s", child_name);
    return n > 0 && (size_t)n < cap;
}

static int run_child_suite(const char *child_path, const char *child_suite, DWORD *exit_out)
{
    char cmd[1024];
    int n = snprintf(cmd, sizeof(cmd), "\"%s\" %s", child_path, child_suite);
    if (n <= 0 || (size_t)n >= sizeof(cmd)) {
        fprintf(stderr, "Child command line too long\n");
        return 0;
    }

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));

    fflush(stdout);
    fflush(stderr);
    if (!CreateProcessA(child_path, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "CreateProcessA(%s) failed (Win32 %lu)\n", child_path, GetLastError());
        return 0;
    }
    CloseHandle(pi.hThread);

    DWORD wait = WaitForSingleObject(pi.hProcess, 60000u);
    DWORD code = 0;
    int ok = 0;
    if (wait == WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess, &code)) {
        *exit_out = code;
        ok = (code == GUEST_EXIT_PASS);
    } else {
        fprintf(stderr, "Child wait failed (wait=%lu Win32 %lu)\n", wait, GetLastError());
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hProcess);
    return ok;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);

    const char *mode = "basic";
    const char *child_name = "guest_probe_x86.exe";

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) {
            mode = argv[++i];
        } else if (strcmp(argv[i], "--child") == 0 && i + 1 < argc) {
            child_name = argv[++i];
        } else {
            fprintf(stderr, "Usage: guest_launcher_x64 [--mode basic|advanced|ipc] [--child exe]\n");
            return 2;
        }
    }

    BOOL wow64 = TRUE;
    if (!IsWow64Process(GetCurrentProcess(), &wow64) || wow64) {
        fprintf(stderr, "x64 launcher unexpectedly reported wow64=%d\n", (int)wow64);
        return 3;
    }

    uint32_t mult = probe_kuser_const_read32_mult();
    if (mult == 0) {
        fprintf(stderr, "x64 launcher failed to read KUSER TickCountMultiplier\n");
        return 4;
    }

    printf("GUEST_LAUNCHER_X64_START version=%u pid=%lu mode=%s child=%s kuser_mult=%lu\n",
           GUEST_PROBE_VERSION, GetCurrentProcessId(), mode, child_name, (unsigned long)mult);

    char child_path[MAX_PATH];
    if (!resolve_sibling_path(child_name, child_path, sizeof(child_path))) {
        return 5;
    }

    if (strcmp(mode, "basic") == 0) {
        DWORD child_exit = 0;
        if (!run_child_suite(child_path, "basic", &child_exit)) {
            fprintf(stderr, "x86 child basic suite failed (exit=%lu)\n", child_exit);
            return 10;
        }
        printf("GUEST_LAUNCHER_X64_BASIC_OK child_exit=%lu\n", child_exit);
        return GUEST_EXIT_PASS;
    }

    if (strcmp(mode, "advanced") == 0) {
        DWORD child_exit = 0;
        if (!run_child_suite(child_path, "advanced", &child_exit)) {
            fprintf(stderr, "x86 child advanced suite failed (exit=%lu)\n", child_exit);
            return 11;
        }
        printf("GUEST_LAUNCHER_X64_ADVANCED_OK child_exit=%lu\n", child_exit);
        return GUEST_EXIT_PASS;
    }

    if (strcmp(mode, "ipc") == 0) {
        if (!probe_run_ipc_parent(child_path, 32u)) {
            fprintf(stderr, "x64 -> x86 cross-arch IPC failed\n");
            return 12;
        }
        puts("GUEST_LAUNCHER_X64_IPC_OK child_exit=42");
        return GUEST_EXIT_PASS;
    }

    fprintf(stderr, "Unknown launcher mode: %s\n", mode);
    return 2;
}
