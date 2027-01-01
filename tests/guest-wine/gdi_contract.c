/* Validate the actual WoW64 array and packed DIB checks without a PE process. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gdi.c"

umeshu_guest_layout_v1 wow64_layout = {
    .abi_version = UMESHU_GUEST_ABI_VERSION, .struct_size = sizeof(wow64_layout),
    .instance_id = 2, .generation = 3, .guest_bits = 32,
    .guest_end = UMESHU_GUEST_WINDOW_SIZE, .shared_data = UMESHU_GUEST_SHARED_ADDRESS,
    .host_page_size = 4096, .guest_page_size = 4096, .allocation_granularity = 65536,
    .guest32_mode = UMESHU_GUEST_WINDOW,
};

static union { OUTLINETEXTMETRICW otm; BYTE data[512]; } native;
static union { OUTLINETEXTMETRIC32 otm; BYTE data[512]; } guest;
static BOOL bad_offset;

void WINAPI RtlRaiseStatus(NTSTATUS status) { abort(); }

void *WINAPI Wow64AllocateTemp(SIZE_T size)
{
    assert(size <= sizeof(native));
    return &native;
}

UINT WINAPI NtGdiGetOutlineTextMetricsInternalW(HDC dc, UINT size, OUTLINETEXTMETRICW *out, ULONG opts)
{
    const UINT len = sizeof(*out) + 4;
    if (!out) return len;
    assert(size == len || size == sizeof(*out));
    memset(out, 0, size);
    out->otmSize = len;
    out->otmpFamilyName = bad_offset ? (char *)out : (char *)sizeof(*out);
    if (size == len) ((WCHAR *)(out + 1))[0] = 'A';
    return size;
}

static void test_metrics(void)
{
    UINT args[] = {1, 0, 0, 0}, expected = sizeof(guest.otm) + 4;
    wow64_layout.base = (uintptr_t)&guest & ~(UMESHU_GUEST_WINDOW_SIZE - 1);
    assert(wow64_NtGdiGetOutlineTextMetricsInternalW(args) == expected);
    args[1] = expected;
    args[2] = guest_addr(&guest);
    memset(&guest, 0xcd, sizeof(guest));
    assert(wow64_NtGdiGetOutlineTextMetricsInternalW(args) == expected);
    assert(guest.otm.otmSize == expected && guest.otm.otmpFamilyName == sizeof(guest.otm));
    assert(guest.data[sizeof(guest.otm)] == 'A' && guest.data[expected] == 0xcd);
    bad_offset = TRUE;
    assert(!wow64_NtGdiGetOutlineTextMetricsInternalW(args));
    bad_offset = FALSE;
    args[1] = 12;
    memset(&guest, 0xcd, sizeof(guest));
    wow64_NtGdiGetOutlineTextMetricsInternalW(args);
    assert(guest.data[12] == 0xcd);
    args[1] = MAXDWORD;
    assert(!wow64_NtGdiGetOutlineTextMetricsInternalW(args));
    args[1] = expected;
    args[2] = MAXDWORD - 3;
    assert(!wow64_NtGdiGetOutlineTextMetricsInternalW(args));
}

int main(void)
{
    BITMAPINFOHEADER h = {.biSize = sizeof(h), .biWidth = 3, .biHeight = -2,
                          .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB};
    wow64_layout.base = (uintptr_t)&h & ~(UMESHU_GUEST_WINDOW_SIZE - 1);
    assert(guest_window_active());
    assert(guest_pen_dib(&h, DIB_RGB_COLORS, sizeof(h) + 24));
    assert(!guest_pen_dib(&h, DIB_RGB_COLORS, sizeof(h) + 23));
    assert(guest_pen_dib(&h, DIB_RGB_COLORS, 0));
    h.biBitCount = 8;
    assert(guest_pen_dib(&h, DIB_PAL_COLORS, sizeof(h) + 512 + 8));
    assert(!guest_pen_dib(&h, DIB_RGB_COLORS, sizeof(h) + 512 + 8));
    h.biHeight = 0x7fffffff;
    assert(!guest_pen_dib(&h, DIB_PAL_COLORS, 0));
    h.biCompression = BI_RLE8;
    assert(!guest_pen_dib(&h, DIB_PAL_COLORS, 0));

    BYTE *end = (void *)(uintptr_t)(wow64_layout.base + wow64_layout.guest_end);
    assert(guest_width_spans('A', 'C', NULL, FALSE, end - 12, sizeof(INT)));
    assert(!guest_width_spans('A', 'C', NULL, FALSE, end - 11, sizeof(INT)));
    assert(!guest_width_spans('C', 'A', NULL, FALSE, end - 12, sizeof(INT)));
    assert(guest_width_spans(37, 2, NULL, TRUE, end - 24, sizeof(ABC)));
    assert(!guest_width_spans(37, 2, NULL, TRUE, end - 23, sizeof(ABC)));
    assert(guest_width_spans(37, 2, (WCHAR *)(end - 4), FALSE, end - 24, sizeof(ABC)));
    assert(!guest_width_spans(37, 2, (WCHAR *)(end - 2), FALSE, end - 24, sizeof(ABC)));
    assert(!guest_width_spans(0, MAXDWORD, NULL, FALSE, end - 24, sizeof(ABC)));
    test_metrics();
    puts("PASS GDI packed pens, width spans, PE32 relative offsets, short and invalid buffers");
    return 0;
}
