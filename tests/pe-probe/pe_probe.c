#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#if defined(_M_X64) || defined(__x86_64__)
#define PROBE_ARCH "x64"
#elif defined(_M_IX86) || defined(__i386__)
#define PROBE_ARCH "x86"
#else
#error Build this probe for x86 or x64 Windows
#endif

#define EXPECTED_CHECKSUM UINT32_C(0x1e1a1d72)

static uint32_t arithmetic_checksum(void)
{
    volatile uint32_t seed = UINT32_C(0x6d2b79f5);
    uint32_t state = seed;
    _Static_assert(sizeof(double) == sizeof(uint64_t), "binary64 required");

    for (uint32_t i = 1; i <= 256; ++i) {
        state = (state ^ i) * UINT32_C(0x9e3779b1);
        state = (state << 7) | (state >> 25);
        /* Dyadic operands keep the square and sum exact on x87 and SSE2. */
        double sample = (double)(state & 0xffffu) / 256.0 - 128.0;
        volatile double square = sample * sample;
        double value = square + (double)(state >> 16) / 512.0;
        uint64_t bits;
        memcpy(&bits, &value, sizeof(bits));
        state ^= (uint32_t)bits ^ (uint32_t)(bits >> 32);
    }
    return state;
}

static void win_error(const char *operation)
{
    fprintf(stderr, "%s failed (Win32 %lu)\n", operation, GetLastError());
}

static int check_child(void)
{
    char path[32768];
    char command[] = "stage0_probe --child";
    SECURITY_ATTRIBUTES inherit = {sizeof(inherit), NULL, TRUE};
    HANDLE reader = NULL, writer = NULL, input = INVALID_HANDLE_VALUE;
    STARTUPINFOA startup = {0};
    PROCESS_INFORMATION process = {0};
    int ok = 0;
    DWORD length = GetModuleFileNameA(NULL, path, sizeof(path));
    if (!length || length >= sizeof(path)) {
        win_error("GetModuleFileNameA");
        return 0;
    }
    if (!CreatePipe(&reader, &writer, &inherit, 4096)) {
        win_error("CreatePipe");
        return 0;
    }
    if (!SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0)) {
        win_error("SetHandleInformation");
        goto done;
    }
    input = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (input == INVALID_HANDLE_VALUE) {
        win_error("CreateFileA(NUL)");
        goto done;
    }
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input;
    startup.hStdOutput = writer;
    startup.hStdError = writer;
    if (!CreateProcessA(path, command, NULL, NULL, TRUE, 0, NULL, NULL, &startup, &process)) {
        win_error("CreateProcessA");
        goto done;
    }
    CloseHandle(writer);
    writer = NULL;

    /* The child writes three short lines, well below the pipe capacity. */
    DWORD wait = WaitForSingleObject(process.hProcess, 30000);
    if (wait != WAIT_OBJECT_0) {
        if (wait == WAIT_TIMEOUT) {
            fputs("Child timed out\n", stderr);
            TerminateProcess(process.hProcess, 1);
        } else {
            win_error("WaitForSingleObject");
        }
        goto done;
    }
    DWORD exit_code;
    if (!GetExitCodeProcess(process.hProcess, &exit_code)) {
        win_error("GetExitCodeProcess");
        goto done;
    }
    char output[256];
    size_t used = 0;
    while (used < sizeof(output)) {
        DWORD count = 0;
        if (!ReadFile(reader, output + used, (DWORD)(sizeof(output) - used), &count, NULL)) {
            if (GetLastError() == ERROR_BROKEN_PIPE) break;
            win_error("ReadFile");
            goto done;
        }
        if (!count) break;
        used += count;
    }
    /* Normalize CRT newlines before logging and comparing the child's evidence. */
    char expected[128];
    size_t normalized = 0;
    for (size_t i = 0; i < used; ++i) {
        if (output[i] != '\r') output[normalized++] = output[i];
    }
    fwrite(output, 1, normalized, stdout);
    int n = snprintf(expected, sizeof(expected), "CHILD_PID=%lu\nCHILD_ARCH=%s\nCHILD_OK=1\n",
                     process.dwProcessId, PROBE_ARCH);
    ok = exit_code == 0 && used < sizeof(output) && normalized == (size_t)n &&
         memcmp(output, expected, normalized) == 0;
    if (!ok) fprintf(stderr, "Unexpected child result (exit %lu)\n", exit_code);

done:
    if (process.hThread) CloseHandle(process.hThread);
    if (process.hProcess) CloseHandle(process.hProcess);
    if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    if (writer) CloseHandle(writer);
    CloseHandle(reader);
    return ok;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--child") == 0) {
        printf("CHILD_PID=%lu\nCHILD_ARCH=%s\nCHILD_OK=1\n", GetCurrentProcessId(), PROBE_ARCH);
        return 0;
    }
    if (argc != 1) {
        fputs("Usage: stage0_probe [--child]\n", stderr);
        return 1;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("UMESHU_PE_PROBE_VERSION=1\nCOMPILE_ARCH=%s\nPTR_SIZE=%u\nPID=%lu\n",
           PROBE_ARCH, (unsigned)sizeof(void *), GetCurrentProcessId());
    BOOL wow64;
    if (!IsWow64Process(GetCurrentProcess(), &wow64)) {
        win_error("IsWow64Process");
        return 1;
    }
    SYSTEM_INFO info;
    GetNativeSystemInfo(&info);
    printf("IS_WOW64=%u\nNATIVE_ARCH=0x%04X\n", (unsigned)(wow64 != FALSE),
           (unsigned)info.wProcessorArchitecture);
    uint32_t checksum = arithmetic_checksum();
    printf("ARITH_CHECKSUM=%08lX\n", (unsigned long)checksum);
    if (checksum != EXPECTED_CHECKSUM) {
        fprintf(stderr, "EXPECTED_ARITH_CHECKSUM=%08lX\n", (unsigned long)EXPECTED_CHECKSUM);
        return 2;
    }
    int child_ok = check_child();
    printf("CHILD_SPAWN_OK=%d\n", child_ok);
    if (!child_ok) return 3;
    puts("UMESHU_PE_PROBE_PASS");
    return 0;
}
