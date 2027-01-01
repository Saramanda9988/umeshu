/* Reserve the complete window first and only commit its own subranges.
 * A hint outside this window is optional and must not replace a live map. */
static uintptr_t window_base;

static inline uintptr_t reserve_test_window(void)
{
    const size_t size = UINT64_C(1) << 32;
    void *raw = mmap(NULL, size * 2, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    uintptr_t first = (uintptr_t)raw;
    if (raw == MAP_FAILED) abort();
    window_base = (first + size - 1) & ~(size - 1);
    if (window_base > first && munmap(raw, window_base - first)) abort();
    if (munmap((void *)(window_base + size), first + size - window_base)) abort();
    return window_base;
}

static inline void *map_test_region(void *addr, size_t size)
{
    uintptr_t offset = (uintptr_t)addr - window_base;
    void *result;

    if (offset < UINT64_C(0x100000000))
    {
        if (size > UINT64_C(0x100000000) - offset) return MAP_FAILED;
        return mprotect(addr, size, PROT_READ | PROT_WRITE) ? MAP_FAILED : addr;
    }
    result = mmap(addr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (!addr || result == addr || result == MAP_FAILED) return result;
    munmap(result, size);
    return MAP_FAILED;
}
