/* A Windows launcher and its WoW64 child must select different DXVK drivers. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    char driver[32];
    WCHAR cmd[] = L"dxvk_probe_d3d9.exe";
    STARTUPINFOW startup = { .cb = sizeof(startup) };
    PROCESS_INFORMATION child;
    DWORD code = 0, size = GetEnvironmentVariableA("DXVK_WSI_DRIVER", driver, sizeof(driver));
    if (size >= sizeof(driver) || (size && !strcmp(driver, "Umeshu"))) return 10;
    puts("WSI_LAUNCHER_PE_OK");
    fflush(stdout);
    if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &startup, &child)) return 11;
    CloseHandle(child.hThread);
    if (WaitForSingleObject(child.hProcess, 60000) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(child.hProcess, &code)) code = 12;
    CloseHandle(child.hProcess);
    return (int)code;
}
