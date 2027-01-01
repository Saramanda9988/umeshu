/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Exercise the actual PE32 WoW64 service table, including Wine's private
 * win32u entries. Use this probe with the matching Wine fork. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(void *) == 4, "PE32 required");
#define CHECK(x) do { if (!(x)) { printf("FAIL guest_gdi11 line=%d %s err=%lu\n", __LINE__, #x, GetLastError()); return 1; } } while (0)

static int valid_name(const OUTLINETEXTMETRICW *otm, const void *field)
{
    uint32_t off = (uintptr_t)field;
    if (off < sizeof(*otm) || (off & 1) || off >= otm->otmSize) return 0;
    for (; off + sizeof(WCHAR) <= otm->otmSize; off += sizeof(WCHAR))
        if (!*(const WCHAR *)((const BYTE *)otm + off)) return 1;
    return 0;
}

int main(void)
{
    HMODULE win32u = LoadLibraryW(L"win32u.dll");
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontW(-24, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, L"Arial");
    CHECK(win32u && dc && font);
    HFONT orig = SelectObject(dc, font);
    CHECK(orig);
    WORD glyphs[4] = {0, 0, 0, 0xfeda};
    ABC abc[3], by_index[3];
    INT widths[4] = {0, 0, 0, 0x12345678};
    CHECK(GetGlyphIndicesW(dc, L"ABC", 3, glyphs, 0) == 3 && glyphs[0] && glyphs[3] == 0xfeda);
    CHECK(GetCharABCWidthsW(dc, 'A', 'C', abc));
    CHECK(GetCharWidth32W(dc, 'A', 'C', widths) && widths[0] > 0 && widths[3] == 0x12345678);
    CHECK(GetCharABCWidthsI(dc, 0, 3, glyphs, by_index));
    CHECK(!memcmp(abc, by_index, sizeof(abc)));
    INT iw[3];
    CHECK(GetCharWidthI(dc, 0, 3, glyphs, iw) && iw[0] > 0);
    CHECK(GetCharWidthI(dc, glyphs[0], 1, NULL, iw) && iw[0] > 0);

    BYTE head[9] = {0};
    head[8] = 0xab;
    DWORD len = GetFontData(dc, 0, 0, NULL, 0);
    CHECK(len != GDI_ERROR && len >= 8);
    CHECK(GetFontData(dc, 0, 0, head, 8) == 8 && head[8] == 0xab);
    UINT bytes = GetOutlineTextMetricsW(dc, 0, NULL);
    CHECK(bytes >= sizeof(OUTLINETEXTMETRICW) && bytes < 65536);
    OUTLINETEXTMETRICW *otm = malloc(bytes + 1);
    CHECK(otm);
    memset(otm, 0x5d, bytes + 1);
    CHECK(GetOutlineTextMetricsW(dc, bytes, otm) == bytes && otm->otmSize == bytes);
    CHECK(((BYTE *)otm)[bytes] == 0x5d);
    CHECK(valid_name(otm, otm->otmpFamilyName) && valid_name(otm, otm->otmpFaceName));
    CHECK(valid_name(otm, otm->otmpStyleName) && valid_name(otm, otm->otmpFullName));
    free(otm);

    HRGN r1 = CreateRectRgn(1, 2, 10, 20), r2 = CreateRectRgn(5, 7, 15, 25);
    RECT bounds;
    CHECK(r1 && r2 && CombineRgn(r1, r1, r2, RGN_AND) == SIMPLEREGION);
    CHECK(SelectClipRgn(dc, r1) == SIMPLEREGION);
    CHECK(GetRandomRgn(dc, r2, 1) == 1 && GetRgnBox(r2, &bounds) == SIMPLEREGION);
    CHECK(bounds.left == 5 && bounds.top == 7 && bounds.right == 10 && bounds.bottom == 20);

    BOOL (WINAPI *compute)(HDC) = (void *)GetProcAddress(win32u, "NtGdiComputeXformCoefficients");
    BOOL (WINAPI *set_fnid)(HWND, WORD) = (void *)GetProcAddress(win32u, "NtUserSetWindowFNID");
    CHECK(compute && compute(dc));
    POINT pts[] = {{1, 2}, {-4, 7}};
    CHECK(LPtoDP(dc, pts, 2) && DPtoLP(dc, pts, 2));
    CHECK(pts[0].x == 1 && pts[0].y == 2 && pts[1].x == -4 && pts[1].y == 7);
    LOGBRUSH brush = {BS_HATCHED, RGB(15, 30, 45), HS_DIAGCROSS};
    DWORD pattern[] = {1, 2};
    HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_USERSTYLE, 4, &brush, 2, pattern);
    CHECK(pen && DeleteObject(pen));
    struct { BITMAPINFOHEADER hdr; DWORD pixel; } dib = {
        {sizeof(BITMAPINFOHEADER), 1, 1, 1, 32, BI_RGB, 4}, 0x123456
    };
    brush = (LOGBRUSH){BS_DIBPATTERNPT, DIB_RGB_COLORS, (ULONG_PTR)&dib};
    pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID, 2, &brush, 0, NULL);
    CHECK(pen);
    EXTLOGPEN info;
    CHECK(GetObjectW(pen, sizeof(info), &info) && info.elpHatch == brush.lbHatch);
    CHECK(DeleteObject(pen));

    HWND hwnd = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 20, 20, NULL, NULL, GetModuleHandleW(NULL), NULL);
    /* MAKE_FNID(NTUSER_WNDPROC_STATIC) in the target Wine include/ntuser.h. */
    CHECK(hwnd && set_fnid && set_fnid(hwnd, 0x800e));
    CHECK(DestroyWindow(hwnd));
    SelectObject(dc, orig);
    DeleteObject(font);
    DeleteObject(r1);
    DeleteObject(r2);
    DeleteDC(dc);
    FreeLibrary(win32u);
    puts("PASS guest_gdi11");
    return 0;
}
