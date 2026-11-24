/* SPDX-License-Identifier: CC0-1.0 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_M_X64) || defined(__x86_64__)
#define PROBE_ARCH "x64"
#elif defined(_M_IX86) || defined(__i386__)
#define PROBE_ARCH "x86"
#else
#error Build this probe for x86 or x64 Windows
#endif

#define WINDOW_CLASS "UmeshuGdiProbeWindow"
enum { GRID = 4, TILES = GRID * GRID, HEADER_HEIGHT = 48, EXIT_TIMER = 1 };

static const COLORREF palette[TILES] = {
    RGB(150, 43, 51), RGB(154, 72, 26), RGB(118, 88, 15), RGB(81, 100, 23),
    RGB(31, 104, 54), RGB(18, 104, 85), RGB(20, 94, 115), RGB(35, 81, 146),
    RGB(62, 66, 158), RGB(97, 54, 151), RGB(130, 49, 124), RGB(147, 47, 89),
    RGB(94, 65, 48), RGB(74, 86, 69), RGB(60, 77, 96), RGB(83, 67, 88)
};
static HFONT header_font, tile_font;
static unsigned long paint_count, click_count;
static int active_tile = -1, click_x = -1, click_y = -1;

/* GUI-subsystem processes can inherit a pipe or file without opening a console. */
static void write_line(DWORD stream, const char *text)
{
    DWORD length = (DWORD)strlen(text), written;
    HANDLE handle = GetStdHandle(stream);
    if (handle && handle != INVALID_HANDLE_VALUE &&
        WriteFile(handle, text, length, &written, NULL)) return;
    if (stream == STD_OUTPUT_HANDLE) write_line(STD_ERROR_HANDLE, text);
}

static int win_error(const char *operation)
{
    char line[128];
    snprintf(line, sizeof(line), "%s failed (Win32 %lu)\n", operation, GetLastError());
    write_line(STD_ERROR_HANDLE, line);
    return 1;
}

static RECT header_rect(RECT client)
{
    if (client.bottom > HEADER_HEIGHT) client.bottom = HEADER_HEIGHT;
    return client;
}

static RECT tile_rect(RECT client, int tile)
{
    LONG top = header_rect(client).bottom;
    LONG height = client.bottom - top;
    int col = tile % GRID, row = tile / GRID;
    RECT rect = {client.right * col / GRID, top + height * row / GRID,
                 client.right * (col + 1) / GRID, top + height * (row + 1) / GRID};
    return rect;
}

static void select_tile(HWND hwnd, RECT client, int tile)
{
    RECT rect = header_rect(client);
    InvalidateRect(hwnd, &rect, FALSE);
    if (active_tile != tile && active_tile >= 0) {
        rect = tile_rect(client, active_tile);
        InvalidateRect(hwnd, &rect, FALSE);
    }
    active_tile = tile;
    if (tile >= 0) {
        rect = tile_rect(client, tile);
        InvalidateRect(hwnd, &rect, FALSE);
    }
    UpdateWindow(hwnd);
}

static void draw_header(HDC dc, RECT rect, HBRUSH brush)
{
    char text[192];
    snprintf(text, sizeof(text), "Umeshu GDI Probe [%s] PID=%lu Paints=%lu Clicks=%lu Tile=%d (%d,%d)",
             PROBE_ARCH, GetCurrentProcessId(), paint_count, click_count, active_tile, click_x, click_y);
    SetDCBrushColor(dc, RGB(15, 27, 49));
    FillRect(dc, &rect, brush);
    SelectObject(dc, header_font);
    SetTextColor(dc, RGB(255, 255, 255));

    /* Wrap at spaces so the status also fits narrow viewports. */
    int x = 3, y = 0;
    const char *word = text;
    while (*word) {
        size_t length = strcspn(word, " ");
        SIZE size;
        if (!GetTextExtentPoint32A(dc, word, (int)length, &size)) break;
        if (x > 3 && x + size.cx > rect.right) {
            x = 3;
            y += size.cy;
        }
        if (y + size.cy > rect.bottom) break;
        TextOutA(dc, x, y, word, (int)length);
        x += size.cx + 3;
        word += length;
        if (*word) ++word;
    }
}

static void draw_tile(HDC dc, RECT rect, HBRUSH brush, int tile)
{
    COLORREF color = palette[tile];
    if (tile == active_tile) {
        color = RGB((GetRValue(color) + 255) / 2, (GetGValue(color) + 255) / 2,
                    (GetBValue(color) + 255) / 2);
    }
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, brush);
    if (tile == active_tile) {
        RECT border = rect;
        InflateRect(&border, -2, -2);
        SetDCBrushColor(dc, RGB(255, 236, 0));
        FrameRect(dc, &border, brush);
        InflateRect(&border, -1, -1);
        FrameRect(dc, &border, (HBRUSH)GetStockObject(WHITE_BRUSH));
    }
    char label[16];
    int length = snprintf(label, sizeof(label), "%d", tile);
    SetTextColor(dc, tile == active_tile ? RGB(0, 0, 0) : RGB(255, 255, 255));
    DrawTextA(dc, label, length, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void paint_window(HWND hwnd)
{
    RECT client, intersection;
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    GetClientRect(hwnd, &client);
    ++paint_count;
    HBRUSH brush = (HBRUSH)GetStockObject(DC_BRUSH);
    SetBkMode(dc, TRANSPARENT);
    RECT rect = header_rect(client);
    if (IntersectRect(&intersection, &ps.rcPaint, &rect) && RectVisible(dc, &intersection))
        draw_header(dc, rect, brush);
    SelectObject(dc, tile_font);
    for (int tile = 0; tile < TILES; ++tile) {
        rect = tile_rect(client, tile);
        /* rcPaint bounds the union. The DC clip preserves holes between dirty tiles. */
        if (IntersectRect(&intersection, &ps.rcPaint, &rect) && RectVisible(dc, &intersection))
            draw_tile(dc, rect, brush, tile);
    }
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    RECT client;
    char line[128];
    switch (message) {
    case WM_PAINT:
        paint_window(hwnd);
        return 0;
    case WM_LBUTTONDOWN: {
        POINT point = {(int)(short)LOWORD(lparam), (int)(short)HIWORD(lparam)};
        int tile = -1;
        GetClientRect(hwnd, &client);
        for (int i = 0; i < TILES; ++i) {
            RECT rect = tile_rect(client, i);
            if (PtInRect(&rect, point)) {
                tile = i;
                break;
            }
        }
        click_x = (int)point.x;
        click_y = (int)point.y;
        ++click_count;
        select_tile(hwnd, client, tile);
        snprintf(line, sizeof(line), "GDI_PROBE_CLICK tile=%d x=%d y=%d clicks=%lu\n",
                 tile, click_x, click_y, click_count);
        write_line(STD_OUTPUT_HANDLE, line);
        return 0;
    }
    case WM_KEYDOWN:
        if (wparam == VK_SPACE) {
            GetClientRect(hwnd, &client);
            select_tile(hwnd, client, (active_tile + 1) % TILES);
            return 0;
        }
        if (wparam != VK_ESCAPE) break;
        DestroyWindow(hwnd);
        return 0;
    case WM_TIMER:
        if (wparam != EXIT_TIMER) break;
        DestroyWindow(hwnd);
        return 0;
    case WM_RBUTTONDOWN:
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        snprintf(line, sizeof(line), "UMESHU_GDI_PROBE_EXIT paints=%lu clicks=%lu\n", paint_count, click_count);
        write_line(STD_OUTPUT_HANDLE, line);
        PostQuitMessage(0);
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wparam) != WA_INACTIVE) InvalidateRect(hwnd, NULL, FALSE);
        break;
    case WM_SIZE:
    case WM_DISPLAYCHANGE:
        InvalidateRect(hwnd, NULL, FALSE);
        break;
    }
    return DefWindowProcA(hwnd, message, wparam, lparam);
}

int main(int argc, char **argv)
{
    int width = 640, height = 480;
    UINT exit_ms = 0;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 == argc) goto usage;
        char *end;
        long long value = strtoll(argv[i + 1], &end, 10);
        if (end == argv[i + 1] || *end) goto usage;
        if (strcmp(argv[i], "--width") == 0) width = (int)min(3840, max(160, value));
        else if (strcmp(argv[i], "--height") == 0) height = (int)min(2160, max(120, value));
        else if (strcmp(argv[i], "--auto-exit-ms") == 0 && value > 0 && value <= USER_TIMER_MAXIMUM)
            exit_ms = (UINT)value;
        else goto usage;
    }

    SetProcessDPIAware();
    HINSTANCE instance = GetModuleHandleA(NULL);
    WNDCLASSA wc = {0};
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = WINDOW_CLASS;
    if (!RegisterClassA(&wc)) return win_error("RegisterClassA");
    header_font = CreateFontA(-10, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, ANSI_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                              DEFAULT_PITCH, "Arial");
    tile_font = CreateFontA(-16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, ANSI_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                            DEFAULT_PITCH, "Arial");
    int result = 1;
    HWND hwnd = CreateWindowExA(0, WINDOW_CLASS, "Umeshu GDI Probe", WS_POPUP | WS_VISIBLE,
                                0, 0, width, height, NULL, NULL, instance, NULL);
    if (!hwnd) {
        win_error("CreateWindowExA");
        goto done;
    }
    if (exit_ms && !SetTimer(hwnd, EXIT_TIMER, exit_ms, NULL)) {
        win_error("SetTimer");
        DestroyWindow(hwnd);
        goto done;
    }
    UpdateWindow(hwnd);
    RECT client;
    GetClientRect(hwnd, &client);
    char line[192];
    snprintf(line, sizeof(line), "UMESHU_GDI_PROBE_VERSION=1\nCOMPILE_ARCH=%s\nPID=%lu\n"
             "WINDOW_SIZE=%ldx%ld\nGDI_PROBE_READY\n", PROBE_ARCH, GetCurrentProcessId(),
             client.right, client.bottom);
    write_line(STD_OUTPUT_HANDLE, line);

    MSG msg;
    int status;
    while ((status = GetMessageA(&msg, NULL, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    result = status < 0 ? win_error("GetMessageA") : (int)msg.wParam;
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
done:
    if (tile_font) DeleteObject(tile_font);
    if (header_font) DeleteObject(header_font);
    return result;
usage:
    write_line(STD_ERROR_HANDLE, "Usage: gdi_probe [--width N] [--height N] [--auto-exit-ms N]\n");
    return 1;
}
