/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Local ARM64 PE test for Wine's macOS 16 KiB virtual memory implementation. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>

#ifndef __aarch64__
#error Compile this probe as an ARM64 PE
#endif

#define CHECK(x) do { if (!(x)) { printf("FAIL line=%d %s err=%lu\n", __LINE__, #x, GetLastError()); return 1; } } while (0)
typedef int (*test_func)(void);
typedef void (*store_func)(volatile DWORD *dst, DWORD value);
typedef LONG (WINAPI *write_func)(HANDLE, void *, const void *, SIZE_T, SIZE_T *);

int main(void)
{
    HANDLE self = GetCurrentProcess();
    DWORD old, value = 0xa55a;
    SIZE_T count = 0;
    write_func write_memory = (write_func)(void *)GetProcAddress(GetModuleHandleA("ntdll"), "NtWriteVirtualMemory");
    volatile DWORD *page = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    test_func execute = (test_func)page;
    store_func store = (store_func)(page + 4);
    volatile DWORD *next = page + 0x1000 / sizeof(*page);

    setvbuf(stdout, NULL, _IONBF, 0);
    CHECK(write_memory && page && !((uintptr_t)page & 0xffff));
    page[0] = 0x52800520; /* mov w0, #41 */
    page[1] = 0xd65f03c0; /* ret */
    CHECK(FlushInstructionCache(self, (const void *)page, 8));
    CHECK(execute() == 41);
    page[0] = 0x52800540; /* mov w0, #42 */
    CHECK(execute() == 42);
    puts("PASS explicit flush and instruction fetch after patch");

    page[4] = 0xb9000001; /* str w1, [x0] */
    page[5] = 0xd65f03c0;
    CHECK(FlushInstructionCache(self, (const void *)(page + 4), 8));
    store(page + 8, 0x1234);
    CHECK(page[8] == 0x1234 && execute() == 42);
    page[4] = 0x889ffc01; /* stlr w1, [x0] */
    CHECK(FlushInstructionCache(self, (const void *)(page + 4), 8));
    store(page + 8, 0x5678);
    CHECK(page[8] == 0x5678 && execute() == 42);
    puts("PASS stores from their own executable host page");

    CHECK(VirtualProtect((void *)next, 0x3000, PAGE_READWRITE, &old));
    CHECK(VirtualProtect((void *)page, 0x1000, PAGE_EXECUTE_READ, &old));
    store(next, 0x9876);
    CHECK(*next == 0x9876 && execute() == 42);
    CHECK(!write_memory(self, (void *)next, &value, sizeof(value), &count));
    CHECK(count == sizeof(value) && *next == value && execute() == 42);
    count = 0;
    CHECK(write_memory(self, (void *)(page + 8), &value, sizeof(value), &count) < 0);
    CHECK(!count && page[8] == 0x5678 && execute() == 42);
    CHECK(VirtualFree((void *)page, 0, MEM_RELEASE));
    puts("PASS guest_wx");
    return 0;
}
