/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Render with Apple's real OpenGL profiles. The producer runs the same
 * IOSurface blit, frame publication and release handling as winemac.drv. */
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#include <assert.h>
#include <stdio.h>
#include "umeshu_opengl.h"

static struct umeshu_gl_target targets[2];
static CGLContextObj renderers[2];
static uint64_t next_swap;

static CGLContextObj create_context(int core, CGLContextObj shared)
{
    CGLPixelFormatAttribute attr[] = { kCGLPFAAccelerated, kCGLPFAOpenGLProfile,
        (CGLPixelFormatAttribute)(core ? kCGLOGLPVersion_GL4_Core : kCGLOGLPVersion_Legacy), 0 };
    CGLPixelFormatObj pf;
    CGLContextObj ctx = NULL;
    GLint count;
    if (CGLChoosePixelFormat(attr, &pf, &count) || !pf) return NULL;
    CGLCreateContext(pf, shared, &ctx);
    CGLReleasePixelFormat(pf);
    return ctx;
}

int cgl_available(void)
{
    for (int core = 0; core <= 1; ++core)
    {
        CGLContextObj context = create_context(core, NULL);
        if (!context) return 0;
        CGLReleaseContext(context);
    }
    return 1;
}

void cgl_draw(void *hwnd, int selected, int core, int width, int height)
{
    struct umeshu_gl_target *target = &targets[core];
    CGLContextObj renderer = renderers[core];
    if (!renderer) renderers[core] = renderer = create_context(core, NULL);
    assert(renderer);
    CGLContextObj app = create_context(core, renderer);
    assert(app);
    assert(!CGLSetCurrentContext(app));
    printf("CGL %s, renderer %s, %dx%d\n", glGetString(GL_VERSION), glGetString(GL_RENDERER), width, height);
    GLuint fbo, textures[2];
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenTextures(2, textures);
    for (int i = 0; i <= core; ++i)
    {
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, textures[i], 0);
    }
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glDrawBuffer(GL_COLOR_ATTACHMENT0 + core);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    for (int i = 0; i < 2; ++i)
    {
        int color = i ? (selected == 1 ? 0xcca38c : 0x9a481a) : (selected == 0 ? 0xca9599 : 0x962b33);
        glScissor(i * 160, height - 156, 160, 108);
        glClearColor((color >> 16) / 255.f, ((color >> 8) & 255) / 255.f, (color & 255) / 255.f, 0);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glFlush();
    assert(glGetError() == GL_NO_ERROR);
    assert(!CGLSetCurrentContext(renderer));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    if (core)
    {
        glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, textures[1], 0);
        glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, textures[0], 0);
    }
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 1, 1);
    glEnable(GL_FRAMEBUFFER_SRGB);
    GLuint original_texture;
    glGenTextures(1, &original_texture);
    glBindTexture(GL_TEXTURE_RECTANGLE, original_texture);
    unsigned int previous = target->fbo;
    assert(umeshu_gl_present(target, hwnd, width, height, core, &next_swap));
    if (previous && width == 640) assert(previous == target->fbo);
    GLint bound;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &bound);
    assert(bound == 0);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &bound);
    assert(bound == fbo);
    glGetIntegerv(GL_TEXTURE_BINDING_RECTANGLE, &bound);
    assert(bound == original_texture);
    assert(glIsEnabled(GL_SCISSOR_TEST) && glIsEnabled(GL_FRAMEBUFFER_SRGB));
    assert(glGetError() == GL_NO_ERROR);
    glDeleteTextures(1, &original_texture);
    assert(!CGLSetCurrentContext(app));
    glDeleteTextures(2, textures);
    glDeleteFramebuffers(1, &fbo);
    assert(!CGLSetCurrentContext(NULL));
    CGLReleaseContext(app);
}

void cgl_end(void)
{
    for (int i = 0; i < 2; ++i)
    {
        assert(!CGLSetCurrentContext(renderers[i]));
        umeshu_gl_release(&targets[i]);
        assert(!targets[i].surface && !targets[i].fbo && !targets[i].texture);
        assert(!CGLSetCurrentContext(NULL));
        CGLReleaseContext(renderers[i]);
    }
}
