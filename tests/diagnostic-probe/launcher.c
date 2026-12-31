/* 64-bit launcher exits while the 32-bit guest is still initializing. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

int main(void)
{
    STARTUPINFOW startup = { .cb = sizeof(startup) };
    PROCESS_INFORMATION child;
    WCHAR args[] = L"child32.exe";

    if (!CreateProcessW(L".\\child32.exe", args, NULL, NULL, TRUE, 0, NULL, NULL, &startup, &child))
        return 1;
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return 0;
}
