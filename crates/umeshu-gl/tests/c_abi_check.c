#include <stddef.h>
#include <stdio.h>
#include "umeshu_gl.h"

_Static_assert(sizeof(struct umeshu_gl_caps) == 16, "umeshu_gl_caps size");
_Static_assert(sizeof(struct umeshu_gl_pixel_format) == 40, "umeshu_gl_pixel_format size");
_Static_assert(sizeof(struct umeshu_gl_context_desc) == 32, "umeshu_gl_context_desc size");
_Static_assert(sizeof(struct umeshu_gl_surface_desc) == 32, "umeshu_gl_surface_desc size");

#define CHECK_VALUE(name, value) _Static_assert((name) == (value), #name)
CHECK_VALUE(UMESHU_GL_ABI_VERSION, 1u);
CHECK_VALUE(UMESHU_GL_CAP_EGL, (1u << 0));
CHECK_VALUE(UMESHU_GL_CAP_ZINK, (1u << 1));
CHECK_VALUE(UMESHU_GL_CAP_CORE_PROFILE, (1u << 2));
CHECK_VALUE(UMESHU_GL_CAP_COMPAT_PROFILE, (1u << 3));
CHECK_VALUE(UMESHU_GL_CAP_SWAP_CONTROL, (1u << 4));
CHECK_VALUE(UMESHU_GL_CAP_PACER, (1u << 5));
CHECK_VALUE(UMESHU_GL_PROFILE_CORE, (1u << 0));
CHECK_VALUE(UMESHU_GL_PROFILE_COMPATIBILITY, (1u << 1));
CHECK_VALUE(UMESHU_GL_CTX_FLAG_DEBUG, (1u << 0));
CHECK_VALUE(UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE, (1u << 1));
CHECK_VALUE(UMESHU_GL_PF_FLAG_DOUBLEBUFFER, (1u << 0));
CHECK_VALUE(UMESHU_GL_PF_FLAG_SRGB, (1u << 1));
CHECK_VALUE(UMESHU_GL_PF_FLAG_FLOAT, (1u << 2));
CHECK_VALUE(UMESHU_GL_PF_FLAG_STEREO, (1u << 3));

CHECK_VALUE(UMESHU_GL_OK, 0);
CHECK_VALUE(UMESHU_GL_ERR_INVALID, -1);
CHECK_VALUE(UMESHU_GL_ERR_UNSUPPORTED, -2);
CHECK_VALUE(UMESHU_GL_ERR_NO_BACKEND, -3);
CHECK_VALUE(UMESHU_GL_ERR_BAD_HANDLE, -4);
CHECK_VALUE(UMESHU_GL_ERR_BUFFER_TOO_SMALL, -5);
CHECK_VALUE(UMESHU_GL_ERR_BACKEND, -6);
CHECK_VALUE(UMESHU_GL_ERR_VERSION, -7);
CHECK_VALUE(UMESHU_GL_ERR_BUSY, -8);

_Static_assert(_Generic(&umeshu_gl_abi_version, uint32_t (*)(void): 1, default: 0), "abi_version");
_Static_assert(_Generic(&umeshu_gl_probe_caps, int32_t (*)(struct umeshu_gl_caps *): 1, default: 0), "probe_caps");
_Static_assert(_Generic(&umeshu_gl_enumerate_pixel_formats,
                        int32_t (*)(struct umeshu_gl_pixel_format *, uint32_t, uint32_t *): 1, default: 0),
               "enumerate_pixel_formats");
_Static_assert(_Generic(&umeshu_gl_choose_pixel_format,
                        int32_t (*)(const struct umeshu_gl_pixel_format *, int32_t *): 1, default: 0),
               "choose_pixel_format");
_Static_assert(_Generic(&umeshu_gl_create_surface,
                        int32_t (*)(const struct umeshu_gl_surface_desc *, uint64_t *): 1, default: 0),
               "create_surface");
_Static_assert(_Generic(&umeshu_gl_resize_surface,
                        int32_t (*)(uint64_t, uint32_t, uint32_t): 1, default: 0),
               "resize_surface");
_Static_assert(_Generic(&umeshu_gl_destroy_surface, int32_t (*)(uint64_t): 1, default: 0), "destroy_surface");
_Static_assert(_Generic(&umeshu_gl_create_context,
                        int32_t (*)(const struct umeshu_gl_context_desc *, uint64_t *): 1, default: 0),
               "create_context");
_Static_assert(_Generic(&umeshu_gl_destroy_context, int32_t (*)(uint64_t): 1, default: 0), "destroy_context");
_Static_assert(_Generic(&umeshu_gl_make_current, int32_t (*)(uint64_t, uint64_t): 1, default: 0), "make_current");
_Static_assert(_Generic(&umeshu_gl_get_current_context, uint64_t (*)(void): 1, default: 0), "get_current_context");
_Static_assert(_Generic(&umeshu_gl_swap_buffers, int32_t (*)(uint64_t): 1, default: 0), "swap_buffers");
_Static_assert(_Generic(&umeshu_gl_set_swap_interval, int32_t (*)(int32_t): 1, default: 0), "set_swap_interval");
_Static_assert(_Generic(&umeshu_gl_get_proc_address, void *(*)(const char *): 1, default: 0), "get_proc_address");
_Static_assert(_Generic(&umeshu_gl_get_wgl_extensions, const char *(*)(void): 1, default: 0), "get_wgl_extensions");

int main(void) {
    printf("abi=%u\n", (unsigned)UMESHU_GL_ABI_VERSION);
    printf("caps=%zu,%zu,%zu,%zu\n",
           sizeof(struct umeshu_gl_caps),
           offsetof(struct umeshu_gl_caps, max_gl_major),
           offsetof(struct umeshu_gl_caps, max_gl_minor),
           offsetof(struct umeshu_gl_caps, cap_flags));
    printf("pf=%zu,%zu,%zu,%zu,%zu\n",
           sizeof(struct umeshu_gl_pixel_format),
           offsetof(struct umeshu_gl_pixel_format, depth_bits),
           offsetof(struct umeshu_gl_pixel_format, stencil_bits),
           offsetof(struct umeshu_gl_pixel_format, samples),
           offsetof(struct umeshu_gl_pixel_format, flags));
    printf("ctx=%zu,%zu,%zu,%zu,%zu\n",
           sizeof(struct umeshu_gl_context_desc),
           offsetof(struct umeshu_gl_context_desc, major),
           offsetof(struct umeshu_gl_context_desc, profile_mask),
           offsetof(struct umeshu_gl_context_desc, flags),
           offsetof(struct umeshu_gl_context_desc, share_context));
    printf("surf=%zu,%zu,%zu,%zu,%zu,%zu\n",
           sizeof(struct umeshu_gl_surface_desc),
           offsetof(struct umeshu_gl_surface_desc, pixel_format_id),
           offsetof(struct umeshu_gl_surface_desc, window_id),
           offsetof(struct umeshu_gl_surface_desc, native_window),
           offsetof(struct umeshu_gl_surface_desc, width),
           offsetof(struct umeshu_gl_surface_desc, height));
    printf("cap_flags=%u,%u,%u,%u,%u,%u\n",
           (unsigned)UMESHU_GL_CAP_EGL,
           (unsigned)UMESHU_GL_CAP_ZINK,
           (unsigned)UMESHU_GL_CAP_CORE_PROFILE,
           (unsigned)UMESHU_GL_CAP_COMPAT_PROFILE,
           (unsigned)UMESHU_GL_CAP_SWAP_CONTROL,
           (unsigned)UMESHU_GL_CAP_PACER);
    printf("prof_ctx_pf=%u,%u,%u,%u,%u,%u\n",
           (unsigned)UMESHU_GL_PROFILE_CORE,
           (unsigned)UMESHU_GL_PROFILE_COMPATIBILITY,
           (unsigned)UMESHU_GL_CTX_FLAG_DEBUG,
           (unsigned)UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE,
           (unsigned)UMESHU_GL_PF_FLAG_DOUBLEBUFFER,
           (unsigned)UMESHU_GL_PF_FLAG_SRGB);
    return 0;
}
