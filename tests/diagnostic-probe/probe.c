/* Synthetic loader, SEH, and process-tree cases. No user data or dependencies. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>

#ifdef REQUIRED_IMPORT
__declspec(dllimport) int missing_entry(void);
int main(void)
{
    return missing_entry();
}
#else
#define TEST_EXCEPTION 0xe0424321u
static LONG CALLBACK handle_exception(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode == TEST_EXCEPTION)
        return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(int argc, char **argv)
{
    const char *mode = argc == 2 ? argv[1] : "";
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (!strcmp(mode, "optional"))
        return LoadLibraryA("umeshu_probe_missing.dll") != NULL;
    if (!strcmp(mode, "handled")) {
        void *handler = AddVectoredExceptionHandler(1, handle_exception);
        if (!handler) return 2;
        RaiseException(TEST_EXCEPTION, 0, 0, NULL);
        RemoveVectoredExceptionHandler(handler);
        return 0;
    }
    if (!strcmp(mode, "unhandled")) {
        RaiseException(TEST_EXCEPTION, EXCEPTION_NONCONTINUABLE, 0, NULL);
        return 3;
    }
    if (!strcmp(mode, "child")) return (int)0x81234567u;
    if (!strcmp(mode, "helper") || !strcmp(mode, "handoff")) {
        WCHAR exe[MAX_PATH], normal[] = L"probe.exe child", fault[] = L"probe.exe unhandled";
        STARTUPINFOW startup = { .cb = sizeof(startup) };
        PROCESS_INFORMATION child;
        DWORD status;
        BOOL wait = !strcmp(mode, "helper");
        DWORD size = GetModuleFileNameW(NULL, exe, MAX_PATH);
        if (!size || size >= MAX_PATH || !CreateProcessW(exe, wait ? normal : fault, NULL,
            NULL, FALSE, 0, NULL, NULL, &startup, &child)) return 4;
        CloseHandle(child.hThread);
        if (wait && (WaitForSingleObject(child.hProcess, 10000) != WAIT_OBJECT_0 ||
                     !GetExitCodeProcess(child.hProcess, &status) || status != 0x81234567u)) return 5;
        CloseHandle(child.hProcess);
        return 0;
    }
    return 6;
}
#endif
