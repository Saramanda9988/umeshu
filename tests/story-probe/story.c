/* A silent, self-contained Windows test. The slot belongs to this Wine prefix. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>

enum scene { TITLE, FORK, HILL, TIDE, FINISH };
static enum scene current;
static char slot[MAX_PATH];
static int saved;
static const COLORREF colors[] = {
    RGB(34, 51, 91), RGB(47, 111, 83), RGB(155, 91, 46), RGB(38, 125, 172), RGB(100, 66, 126)
};
static const char *const story[] = {
    "Evening Post     SPACE: Begin     L: Load",
    "Which road will you take?     A: Hill     B: Shore",
    "The lantern on the hill comes into view.     S: Save",
    "A boat returns with the tide.     S: Save",
    "The letter reaches home.     ESC: Close"
};

static void report(const char *line)
{
    DWORD n;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)strlen(line), &n, NULL);
}

static int read_slot(void)
{
    char data[5];
    DWORD n = 0;
    HANDLE file = CreateFileA(slot, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    BOOL ok = ReadFile(file, data, sizeof(data), &n, NULL);
    CloseHandle(file);
    if (!ok || n != 4 || memcmp(data, "EP1", 3)) return 0;
    return data[3] == 'A' ? HILL : data[3] == 'B' ? TIDE : 0;
}

static int save_slot(void)
{
    DWORD n = 0;
    HANDLE file = CreateFileA(slot, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    BOOL ok = WriteFile(file, current == TIDE ? "EP1B" : "EP1A", 4, &n, NULL);
    CloseHandle(file);
    return ok && n == 4 && read_slot() == (int)current;
}

static LRESULT CALLBACK procedure(HWND window, UINT msg, WPARAM key, LPARAM flags)
{
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        RECT r;
        GetClientRect(window, &r);
        SetDCBrushColor(dc, colors[current]);
        FillRect(dc, &r, GetStockObject(DC_BRUSH));
        if (saved) {
            RECT badge = {32, 380, 608, 432};
            SetDCBrushColor(dc, RGB(230, 197, 93));
            FillRect(dc, &badge, GetStockObject(DC_BRUSH));
        }
        SetTextColor(dc, RGB(255, 255, 255));
        SetBkMode(dc, TRANSPARENT);
        DrawTextA(dc, story[current], -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(window, &ps);
        return 0;
    }
    if (msg == WM_DESTROY) {
        report("POST_CLOSED\n");
        PostQuitMessage(0);
        return 0;
    }
    if (msg != WM_KEYDOWN) return DefWindowProcA(window, msg, key, flags);
    if (flags & (1L << 30)) return 0;
    if (key == VK_ESCAPE) {
        DestroyWindow(window);
        return 0;
    }
    if (current == TITLE && key == VK_SPACE) {
        current = FORK;
        report("POST_CHOICE\n");
    } else if (current == FORK && (key == 'A' || key == 'B')) {
        current = key == 'A' ? HILL : TIDE;
        report(current == TIDE ? "POST_BRANCH=B\n" : "POST_BRANCH=A\n");
    } else if (current == TITLE && key == 'L') {
        current = (enum scene)read_slot();
        if (!current) report("POST_LOAD_REJECTED\n");
        else report(current == TIDE ? "POST_LOADED=B\n" : "POST_LOADED=A\n");
    } else if ((current == HILL || current == TIDE) && key == 'S') {
        saved = save_slot();
        if (!saved) report("POST_SAVE_REJECTED\n");
        else report(current == TIDE ? "POST_SAVED=B\n" : "POST_SAVED=A\n");
    } else if ((current == HILL || current == TIDE) && key == VK_SPACE) {
        report(current == TIDE ? "POST_END=B\n" : "POST_END=A\n");
        current = FINISH;
    } else return 0;
    InvalidateRect(window, NULL, FALSE);
    UpdateWindow(window);
    return 0;
}

int main(void)
{
    static const char suffix[] = "\\UmeshuEveningPost.slot";
    DWORD length = GetEnvironmentVariableA("APPDATA", slot, MAX_PATH);
    if (!length || length > MAX_PATH - sizeof(suffix)) return 2;
    memcpy(slot + length, suffix, sizeof(suffix));
    saved = read_slot();
    SetProcessDPIAware();
    WNDCLASSA wc = {0};
    wc.lpfnWndProc = procedure;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "UmeshuEveningPost";
    if (!RegisterClassA(&wc)) return 3;
    HWND window = CreateWindowA(wc.lpszClassName, "Evening Post", WS_POPUP | WS_VISIBLE,
                                0, 0, 640, 480, NULL, NULL, wc.hInstance, NULL);
    if (!window) return 4;
    UpdateWindow(window);
    report(saved ? "POST_TITLE saved=1\n" : "POST_TITLE saved=0\n");
    MSG msg;
    int status;
    while ((status = GetMessageA(&msg, NULL, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return status < 0 ? 5 : (int)msg.wParam;
}
