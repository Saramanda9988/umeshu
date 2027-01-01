/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Desktop OpenGL compatibility and WoW64 address translation probe.
 * No import library beyond stock Windows OpenGL 1.1 is required.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "WMGL_FAIL %s, glError=%#x\n", #expr, glGetError()); \
    return FALSE; } } while (0)
#define LOAD(type, name) \
    type name = (type)wglGetProcAddress(#name); \
    CHECK(name && (uintptr_t)name > 3 && (uintptr_t)name != UINTPTR_MAX)

static BOOL check_pixel(GLubyte red, GLubyte green, GLubyte blue)
{
    GLubyte pixel[4] = {0};
    glReadPixels(160, 120, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    CHECK(glGetError() == GL_NO_ERROR);
    CHECK(pixel[0] == red && pixel[1] == green && pixel[2] == blue);
    return TRUE;
}

static BOOL compile_shader(GLuint program, GLenum type, const char *code)
{
    LOAD(PFNGLCREATESHADERPROC, glCreateShader);
    LOAD(PFNGLSHADERSOURCEPROC, glShaderSource);
    LOAD(PFNGLCOMPILESHADERPROC, glCompileShader);
    LOAD(PFNGLGETSHADERIVPROC, glGetShaderiv);
    LOAD(PFNGLATTACHSHADERPROC, glAttachShader);
    LOAD(PFNGLDELETESHADERPROC, glDeleteShader);

    /* An array of guest pointers plus a second pointer to signed lengths. */
    const char *parts[] = {"#version 140\n", code};
    const GLint lengths[] = {(GLint)strlen(parts[0]), -1};
    GLint ok = 0;
    GLuint shader = glCreateShader(type);
    CHECK(shader);
    glShaderSource(shader, 2, parts, lengths);
    glCompileShader(shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    CHECK(ok);
    glAttachShader(program, shader);
    glDeleteShader(shader);
    return TRUE;
}

static BOOL check_buffers(void)
{
    LOAD(PFNGLCREATEPROGRAMPROC, glCreateProgram);
    LOAD(PFNGLBINDATTRIBLOCATIONPROC, glBindAttribLocation);
    LOAD(PFNGLLINKPROGRAMPROC, glLinkProgram);
    LOAD(PFNGLGETPROGRAMIVPROC, glGetProgramiv);
    LOAD(PFNGLUSEPROGRAMPROC, glUseProgram);
    LOAD(PFNGLDELETEPROGRAMPROC, glDeleteProgram);
    LOAD(PFNGLGENBUFFERSPROC, glGenBuffers);
    LOAD(PFNGLBINDBUFFERPROC, glBindBuffer);
    LOAD(PFNGLBUFFERSTORAGEPROC, glBufferStorage);
    LOAD(PFNGLBUFFERDATAPROC, glBufferData);
    LOAD(PFNGLMULTIDRAWELEMENTSPROC, glMultiDrawElements);
    LOAD(PFNGLMAPBUFFERRANGEPROC, glMapBufferRange);
    LOAD(PFNGLGETBUFFERPOINTERVPROC, glGetBufferPointerv);
    LOAD(PFNGLUNMAPBUFFERPROC, glUnmapBuffer);
    LOAD(PFNGLDELETEBUFFERSPROC, glDeleteBuffers);
    LOAD(PFNGLENABLEVERTEXATTRIBARRAYPROC, glEnableVertexAttribArray);
    LOAD(PFNGLDISABLEVERTEXATTRIBARRAYPROC, glDisableVertexAttribArray);
    LOAD(PFNGLVERTEXATTRIBPOINTERPROC, glVertexAttribPointer);
    LOAD(PFNGLGETVERTEXATTRIBPOINTERVPROC, glGetVertexAttribPointerv);

    GLuint program = glCreateProgram(), buffer = 0;
    GLint linked = 0;
    CHECK(program);
    CHECK(compile_shader(program, GL_VERTEX_SHADER, "in vec2 pos; void main(){ gl_Position=vec4(pos,0,1); }"));
    CHECK(compile_shader(program, GL_FRAGMENT_SHADER, "out vec4 color; void main(){ color=vec4(0,1,0,1); }"));
    glBindAttribLocation(program, 0, "pos");
    glLinkProgram(program);
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    CHECK(linked);
    glUseProgram(program);

    /* Compatibility contexts must accept client vertices. */
    const GLfloat vertices[] = {-1,-1, 3,-1, -1,3};
    void *returned = NULL;
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, vertices);
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &returned);
    CHECK(returned == vertices);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(check_pixel(0, 255, 0));

    /* The same argument now means a nonzero VBO offset. A persistent
     * coherent map must be visible to the draw before it is unmapped. */
    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const GLintptr offset = 16;
    glGenBuffers(1, &buffer);
    CHECK(buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferStorage(GL_ARRAY_BUFFER, offset + sizeof(vertices), NULL, flags);
    CHECK(glGetError() == GL_NO_ERROR);
    void *mapped = glMapBufferRange(GL_ARRAY_BUFFER, offset, sizeof(vertices), flags);
    CHECK(mapped);
    glGetBufferPointerv(GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER, &returned);
    CHECK(returned == mapped);
    memcpy(mapped, vertices, sizeof(vertices));
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (const void *)offset);
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &returned);
    CHECK(returned == (const void *)offset);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(check_pixel(0, 0, 0));
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(check_pixel(0, 255, 0));
    /* One index-pointer array, first containing client pointers, then
     * containing byte offsets relative to the bound element buffer. */
    const GLushort indices[] = {0, 1, 2};
    const GLsizei count[] = {3};
    const void *draws[] = {indices};
    glClear(GL_COLOR_BUFFER_BIT);
    glMultiDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, draws, 1);
    CHECK(check_pixel(0, 255, 0));
    GLuint elements = 0;
    glGenBuffers(1, &elements);
    CHECK(elements);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, elements);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, offset + sizeof(indices), NULL, GL_DYNAMIC_DRAW);
    mapped = glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, offset, sizeof(indices), GL_MAP_WRITE_BIT);
    CHECK(mapped);
    memcpy(mapped, indices, sizeof(indices));
    CHECK(glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER));
    draws[0] = (const void *)offset;
    glClear(GL_COLOR_BUFFER_BIT);
    glMultiDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, draws, 1);
    CHECK(check_pixel(0, 255, 0));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDeleteBuffers(1, &elements);
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER));
    glGetBufferPointerv(GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER, &returned);
    CHECK(!returned);
    glDisableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDeleteBuffers(1, &buffer);
    glUseProgram(0);
    glDeleteProgram(program);
    CHECK(glGetError() == GL_NO_ERROR);
    return TRUE;
}

BOOL check_winemetalgl(HDC dc, HGLRC *context)
{
    /* Like games requesting 3.1 without WGL_CONTEXT_PROFILE_MASK_ARB,
     * expect both fixed-function calls and shaders to work. */
    LOAD(PFNWGLCREATECONTEXTATTRIBSARBPROC, wglCreateContextAttribsARB);
    const int attrs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 1, 0};
    HGLRC fresh = wglCreateContextAttribsARB(dc, NULL, attrs);
    CHECK(fresh);
    CHECK(wglMakeCurrent(dc, fresh));
    CHECK(wglDeleteContext(*context));
    *context = fresh;
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION);
    CHECK(renderer && strstr(renderer, "WineMetalGL"));
    CHECK(version && strstr(version, "Compatibility Profile"));
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    CHECK(major > 4 || (major == 4 && minor >= 6));
    glViewport(0, 0, 320, 240);
    glDrawBuffer(GL_BACK);
    glReadBuffer(GL_BACK);
    glColor3ub(255, 0, 0);
    glBegin(GL_TRIANGLES);
    glVertex2f(-1, -1);
    glVertex2f(3, -1);
    glVertex2f(-1, 3);
    glEnd();
    CHECK(check_pixel(255, 0, 0));
    CHECK(check_buffers());
    printf("WMGL_PASS guest=%u compat=3.1 immediate=1 glsl=140 client=1 vbo=1 ebo=1 persistent=1 readback=1\n",
           (unsigned)(sizeof(void *) * 8));
    fflush(stdout);
    return TRUE;
}
