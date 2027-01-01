/* SPDX-License-Identifier: LGPL-2.1-or-later
 * A Win32 WGL application. The host must capture both halves in the right
 * orientation, then deliver SPACE and observe another swapped image.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>

extern BOOL check_winemetalgl(HDC dc, HGLRC *context);

static HDC dc;
static HGLRC context;
static BOOL swapped, single;

static BOOL draw(void)
{
    glEnable(GL_SCISSOR_TEST);
    for (int half = 0; half < 2; ++half)
    {
        int red = half != swapped;
        glScissor(0, half * 120, 320, 120);
        glClearColor(red, 0, !red, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glDisable(GL_SCISSOR_TEST);
    if (single) glFlush();
    else if (!SwapBuffers(dc)) return FALSE;
    return glGetError() == GL_NO_ERROR;
}

static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) PostQuitMessage(0);
        if (wp == VK_SPACE && !(lp & (1UL << 30)))
        {
            swapped = !swapped;
            if (!draw()) PostQuitMessage(6);
        }
        return 0;
    case WM_PAINT:
        ValidateRect(hwnd, NULL);
        if (context && !draw()) PostQuitMessage(5);
        return 0;
    case WM_CLOSE:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int main(int argc, char **argv)
{
    WNDCLASSA cls = { .style = CS_OWNDC, .lpfnWndProc = proc, .hInstance = GetModuleHandle(NULL),
                     .lpszClassName = "UmeshuWglProbe" };
    PIXELFORMATDESCRIPTOR fmt = {
        .nSize = sizeof(fmt), .nVersion = 1, .dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL,
        .iPixelType = PFD_TYPE_RGBA, .cColorBits = 32, .cDepthBits = 24, .cStencilBits = 8,
    };
    HWND window;
    MSG msg;
    int format, rc;
    single = argc > 1 && !lstrcmpA(argv[1], "front");
    if (!single) fmt.dwFlags |= PFD_DOUBLEBUFFER;
    if (!RegisterClassA(&cls)) return 1;
    window = CreateWindowA(cls.lpszClassName, "WGL probe", WS_POPUP | WS_VISIBLE, 0, 0,
                           320, 240, NULL, NULL, cls.hInstance, NULL);
    if (!window || !(dc = GetDC(window))) return 2;
    if (!(format = ChoosePixelFormat(dc, &fmt)) || !SetPixelFormat(dc, format, &fmt)) return 3;
    if (!(context = wglCreateContext(dc)) || !wglMakeCurrent(dc, context)) return 4;
    if (argc > 1 && !lstrcmpA(argv[1], "wmgl") && !check_winemetalgl(dc, &context)) return 8;
    glViewport(0, 0, 320, 240);
    glDrawBuffer(single ? GL_FRONT : GL_BACK);
    if (!draw()) return 5;
    printf("WGL_READY %s %s %s\n", single ? "front" : "back", glGetString(GL_VERSION), glGetString(GL_RENDERER));
    fflush(stdout);
    while ((rc = GetMessage(&msg, NULL, 0, 0)) > 0) DispatchMessage(&msg);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return rc == -1 ? 7 : (int)msg.wParam;
}
