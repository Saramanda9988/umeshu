/* Minimal 32-bit Windows (PE32) OpenGL/VBO guest probe for WoW64 high-address window validation.
 * Exercises WGL context creation, client-array vs VBO-offset glVertexPointer, glBufferData,
 * glMapBuffer / glGetBufferPointerv / glUnmapBuffer, and glGetString.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#define GL_ARRAY_BUFFER 0x8892
#define GL_STATIC_DRAW 0x88E4
#define GL_READ_WRITE 0x88BA
#define GL_BUFFER_MAP_POINTER 0x88BD

typedef void (APIENTRY *PFN_glGenBuffers)(GLsizei, GLuint *);
typedef void (APIENTRY *PFN_glBindBuffer)(GLenum, GLuint);
typedef void (APIENTRY *PFN_glBufferData)(GLenum, ptrdiff_t, const void *, GLenum);
typedef void *(APIENTRY *PFN_glMapBuffer)(GLenum, GLenum);
typedef GLboolean (APIENTRY *PFN_glUnmapBuffer)(GLenum);
typedef void (APIENTRY *PFN_glGetBufferPointerv)(GLenum, GLenum, void **);
typedef void (APIENTRY *PFN_glDeleteBuffers)(GLsizei, const GLuint *);

int main(void) {
  WNDCLASSA wc = {0};
  wc.lpfnWndProc = DefWindowProcA;
  wc.hInstance = GetModuleHandleA(NULL);
  wc.lpszClassName = "UmeshuGuestGLProbe";
  RegisterClassA(&wc);

  HWND hwnd = CreateWindowA(wc.lpszClassName, "Probe", WS_OVERLAPPEDWINDOW,
                            0, 0, 64, 64, NULL, NULL, wc.hInstance, NULL);
  if (!hwnd) {
    printf("FAIL CreateWindowA=%lu\n", (unsigned long)GetLastError());
    return 1;
  }

  HDC hdc = GetDC(hwnd);
  PIXELFORMATDESCRIPTOR pfd = {0};
  pfd.nSize = sizeof(pfd);
  pfd.nVersion = 1;
  pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
  pfd.iPixelType = PFD_TYPE_RGBA;
  pfd.cColorBits = 32;
  int pf = ChoosePixelFormat(hdc, &pfd);
  if (!pf || !SetPixelFormat(hdc, pf, &pfd)) {
    printf("FAIL pixel format pf=%d err=%lu\n", pf, (unsigned long)GetLastError());
    return 2;
  }

  HGLRC ctx = wglCreateContext(hdc);
  if (!ctx || !wglMakeCurrent(hdc, ctx)) {
    printf("FAIL wglCreateContext/MakeCurrent err=%lu\n", (unsigned long)GetLastError());
    return 3;
  }

  const unsigned char *vendor = glGetString(GL_VENDOR);
  printf("GL_VENDOR=%s\n", vendor ? (const char *)vendor : "(null)");

  if (!vendor || !vendor[0]) return 6;

  /* Client vertex array (VBO=0) */
  float verts[6] = { -0.5f, -0.5f, 0.5f, -0.5f, 0.0f, 0.5f };
  glEnableClientState(GL_VERTEX_ARRAY);
  glVertexPointer(2, GL_FLOAT, 0, verts);
  glDrawArrays(GL_TRIANGLES, 0, 3);

  if (glGetError() != GL_NO_ERROR) {
    puts("FAIL client vertex array");
    return 7;
  }

  /* VBO bound: nonzero byte offset + glMapBuffer / glGetBufferPointerv / glUnmapBuffer */
  PFN_glGenBuffers pGenBuffers = (PFN_glGenBuffers)wglGetProcAddress("glGenBuffers");
  PFN_glBindBuffer pBindBuffer = (PFN_glBindBuffer)wglGetProcAddress("glBindBuffer");
  PFN_glBufferData pBufferData = (PFN_glBufferData)wglGetProcAddress("glBufferData");
  PFN_glMapBuffer pMapBuffer = (PFN_glMapBuffer)wglGetProcAddress("glMapBuffer");
  PFN_glUnmapBuffer pUnmapBuffer = (PFN_glUnmapBuffer)wglGetProcAddress("glUnmapBuffer");
  PFN_glGetBufferPointerv pGetBufferPointerv = (PFN_glGetBufferPointerv)wglGetProcAddress("glGetBufferPointerv");
  PFN_glDeleteBuffers pDeleteBuffers = (PFN_glDeleteBuffers)wglGetProcAddress("glDeleteBuffers");

  if (pGenBuffers && pBindBuffer && pBufferData && pMapBuffer && pUnmapBuffer && pGetBufferPointerv) {
    GLuint vbo = 0;
    pGenBuffers(1, &vbo);
    pBindBuffer(GL_ARRAY_BUFFER, vbo);
    float data[8] = { 10, 20 };
    memcpy(data + 2, verts, sizeof(verts));
    pBufferData(GL_ARRAY_BUFFER, sizeof(data), data, GL_STATIC_DRAW);
    glVertexPointer(2, GL_FLOAT, 0, (const void *)(uintptr_t)(2 * sizeof(float)));
    glDrawArrays(GL_TRIANGLES, 0, 3);

    void *mapped = pMapBuffer(GL_ARRAY_BUFFER, GL_READ_WRITE);
    void *queried = NULL;
    pGetBufferPointerv(GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER, &queried);
    printf("VBO_MAP=%p QUERIED=%p\n", mapped, queried);
    if (!mapped || mapped != queried || memcmp(mapped, data, sizeof(data))) {
      printf("FAIL map mismatch\n");
      return 4;
    }
    ((float *)mapped)[2] = -0.25f;
    if (!pUnmapBuffer(GL_ARRAY_BUFFER)) {
      printf("FAIL unmap\n");
      return 5;
    }
    pBindBuffer(GL_ARRAY_BUFFER, 0);
    if (pDeleteBuffers) pDeleteBuffers(1, &vbo);
    if (glGetError() != GL_NO_ERROR) {
      puts("FAIL vertex buffer");
      return 8;
    }
  } else {
    puts("BLOCKED missing required buffer extensions");
    return 9;
  }

  wglMakeCurrent(NULL, NULL);
  wglDeleteContext(ctx);
  ReleaseDC(hwnd, hdc);
  DestroyWindow(hwnd);
  printf("PASS guest32_gl_probe\n");
  return 0;
}
