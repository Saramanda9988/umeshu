/* Compile a separate executable for each actual Wine bridge to test scope
 * restoration and pointer domains, without creating a graphics device. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef TEST_OPENGL
#include "unix_wgl.c"
#else
#include "vulkan.c"
#include "vulkan_guest_wow64_begin.h"
#endif

static umeshu_guest_layout_v1 layout = {
    .abi_version = UMESHU_GUEST_ABI_VERSION, .struct_size = sizeof(layout),
    .instance_id = 1, .generation = 3, .guest_bits = 32,
    .guest_end = UMESHU_GUEST_WINDOW_SIZE, .shared_data = UMESHU_GUEST_SHARED_ADDRESS,
    .host_page_size = 16384, .guest_page_size = 4096, .allocation_granularity = 65536
};

NTSTATUS CDECL __wine_umeshu_guest_layout( umeshu_guest_layout_v1 *out, UINT size, UINT version )
{
    assert(size == sizeof(layout) && version == UMESHU_GUEST_ABI_VERSION);
    *out = layout;
    return STATUS_SUCCESS;
}

#ifdef TEST_OPENGL
static GLint binding;
static BOOL entered;
static TEB *expected_teb;
static const void *expected_pointer;

static UINT observed_flags, blits;
static GLenum draw_buffer;

static BOOL record_flush( struct opengl_context *ctx, void (*flush)(void), UINT flags )
{
    assert(ctx && flush);
    observed_flags = flags;
    return TRUE;
}

static void flush(void) {}
static void bind_framebuffer(GLenum target, GLuint fbo) { assert(!fbo); }
static void set_read_buffer(GLenum buffer) {}
static void set_draw_buffer(GLenum buffer) { draw_buffer = buffer; }
static void blit(GLint x0, GLint y0, GLint x1, GLint y1, GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                 GLbitfield mask, GLenum filter)
{
    assert(x1 == 320 && y1 == 240 && dx1 == x1 && dy1 == y1);
    ++blits;
}

/* Replay the WGL probe with a conventional front buffer and with the EGL
 * Android window's mapping. A normal GL_BACK flush must not cause a swap. */
static void test_front_buffer(TEB *teb, struct opengl_funcs *funcs)
{
    struct opengl_client_context client = {0};
    struct opengl_drawable target = {.virtual_size = {320, 240}};
    struct opengl_context ctx = {.client_context = &client.obj, .draw = &target, .read = &target};

    target.client = (struct client_surface *)&client;
    teb->glContext = &ctx;
    funcs->p_context_flush = record_flush;
    funcs->p_glBindFramebuffer = bind_framebuffer;
    funcs->p_glDrawBuffer = set_draw_buffer;
    funcs->p_glReadBuffer = set_read_buffer;
    funcs->p_glBlitFramebuffer = blit;

    opengl_drawable_map_buffer(&target, GL_FRONT, GL_FRONT);
    opengl_drawable_map_buffer(&target, GL_FRONT_LEFT, GL_FRONT_LEFT);
    opengl_drawable_map_buffer(&target, GL_BACK, GL_BACK);
    wrap_glDrawBuffer(teb, GL_FRONT, set_draw_buffer);
    wrap_glFlush(teb, flush);
    assert(draw_buffer == GL_FRONT && observed_flags == GL_FLUSH_PRESENT && !blits);

    opengl_drawable_map_buffer(&target, GL_FRONT_LEFT, GL_BACK_LEFT);
    opengl_drawable_map_buffer(&target, GL_FRONT, GL_BACK);
    wrap_glDrawBuffer(teb, GL_BACK, set_draw_buffer);
    wrap_glFlush(teb, flush);
    assert(draw_buffer == GL_BACK && !observed_flags && !blits);
    wrap_glDrawBuffer(teb, GL_FRONT, set_draw_buffer);
    wrap_glFlush(teb, flush);
    assert(draw_buffer == GL_BACK && observed_flags == (GL_FLUSH_PRESENT | GL_FLUSH_FORCE_SWAP) && blits == 1);
    teb->glContext = NULL;
    puts("PASS native WGL front flush, EGL front emulation and ordinary back-buffer flush");
}

static void query_binding( GLenum pname, GLint *result )
{
    assert(pname == GL_ARRAY_BUFFER_BINDING || pname == GL_ELEMENT_ARRAY_BUFFER_BINDING);
    *result = binding;
}

static NTSTATUS identity( void *arg )
{
    assert(opengl_tls.active && !opengl_tls.window_mode);
    assert(!memcmp(&opengl_tls.layout, &layout, sizeof(layout)));
    assert(opengl_guest_decode_tls(*(PTR32 *)arg) == (void *)(uintptr_t)*(PTR32 *)arg);
    entered = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS vertex( void *arg )
{
    PTR32 *args = arg;
    assert(opengl_tls.active && opengl_tls.window_mode);
    assert(opengl_guest_enter_teb64(args[0]) == expected_teb);
    assert(opengl_guest_decode_tls(args[1]) == expected_pointer);
    entered = TRUE;
    return STATUS_SUCCESS;
}

int main(void)
{
    static struct opengl_funcs funcs;
    const uint8_t offsets[] = {sizeof(PTR32)};
    PTR32 args[2] = {0x170000, 0x120};
    TEB *teb = calloc(1, 0x8000);
    TEB32 *wow = (void *)((char *)teb + 0x2000);

    assert(teb);
    assert(!opengl_guest_call_raw_identity(&layout, identity, args));
    assert(entered && !opengl_tls.active);
    layout.base = (uintptr_t)teb & ~(UMESHU_GUEST_WINDOW_SIZE - 1);
    layout.guest32_mode = UMESHU_GUEST_WINDOW;
    assert(umeshu_guest_validate(&layout) == UMESHU_GUEST_OK);
    assert((uintptr_t)teb - layout.base < layout.guest_end - 0x8000);
    args[0] = (uintptr_t)wow - layout.base;
    wow->WowTebOffset = -0x2000;
    funcs.p_glGetIntegerv = query_binding;
    teb->glTable = &funcs;
    expected_teb = teb;
    entered = FALSE;
    assert(opengl_guest_call_unadapted(identity, args) == STATUS_NOT_SUPPORTED && !entered);

    for (binding = 0; binding <= 1; ++binding)
    {
        entered = FALSE;
        expected_pointer = (void *)(uintptr_t)(args[1] + (binding ? 0 : layout.base));
        assert(!opengl_guest_call_with_binding(vertex, args, GL_ARRAY_BUFFER_BINDING, offsets, 1));
        assert(entered && !opengl_tls.active);
        entered = FALSE;
        assert(!opengl_guest_call_with_binding(vertex, args, GL_ELEMENT_ARRAY_BUFFER_BINDING, offsets, 1));
        assert(entered && !opengl_tls.active);
    }
    test_front_buffer(teb, &funcs);
    free(teb);
    puts("PASS OpenGL identity TLS, vertex and element buffer offsets, rejected unadapted calls");
    return 0;
}

#else
static void *seen;
WINE_VK_GUEST_PERF(thunk32_check_scalar, TRUE)
{
    seen = UlongToPtr(*(PTR32 *)args);
}
WINE_VK_GUEST_PERF(thunk32_check_unsupported, FALSE)
{
    seen = UlongToPtr(*(PTR32 *)args);
}

int main(void)
{
    PTR32 cmd = 0x123400;
    assert(!thunk32_check_unsupported(&cmd) && seen == (void *)(uintptr_t)cmd);
    assert(!wine_vk_tls.active);
    layout.base = UINT64_C(0x1000000000);
    layout.guest32_mode = UMESHU_GUEST_WINDOW;
    seen = NULL;
    assert(thunk32_check_unsupported(&cmd) == STATUS_NOT_SUPPORTED && !seen);
    assert(!thunk32_check_scalar(&cmd) && seen == (void *)(uintptr_t)(layout.base + cmd));
    assert(!wine_vk_tls.active);
    seen = NULL;
    cmd = UINT32_MAX - 1;
    assert(thunk32_check_scalar(&cmd) == STATUS_ACCESS_VIOLATION && !seen);
    layout.abi_version++;
    assert(thunk32_check_scalar(&cmd) == STATUS_REVISION_MISMATCH && !seen);
    puts("PASS Vulkan scalar dispatch, identity fallback, rejected unsafe and stale calls");
    return 0;
}
#endif
