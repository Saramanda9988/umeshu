/*
 * Native ARM64 OpenGL (EGL/Zink) bridge and WGL context/surface C11 ABI for Umeshu.
 *
 * Loaded via `dlopen("libumeshu_gl.so")` inside the Wine game process (`opengl32.so`
 * Unix library or companion display bridge).
 * Must stay strictly synchronized with `crates/umeshu-gl/src/abi.rs`.
 *
 * Constraints:
 * - Fixed-width integer fields only for identical 32-bit/64-bit struct layouts.
 * - Zero implicit padding, zero async runtime, zero signal handlers.
 */

#ifndef UMESHU_GL_H
#define UMESHU_GL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UMESHU_GL_ABI_VERSION 1u

/* Runtime capability flag bits for `umeshu_gl_caps.cap_flags`. */
#define UMESHU_GL_CAP_EGL            (1u << 0)
#define UMESHU_GL_CAP_ZINK           (1u << 1)
#define UMESHU_GL_CAP_CORE_PROFILE   (1u << 2)
#define UMESHU_GL_CAP_COMPAT_PROFILE (1u << 3)
#define UMESHU_GL_CAP_SWAP_CONTROL   (1u << 4)
#define UMESHU_GL_CAP_PACER          (1u << 5)

/* OpenGL profile mask bits for `umeshu_gl_context_desc.profile_mask`. */
#define UMESHU_GL_PROFILE_CORE          (1u << 0)
#define UMESHU_GL_PROFILE_COMPATIBILITY (1u << 1)

/* Context creation flag bits for `umeshu_gl_context_desc.flags`. */
#define UMESHU_GL_CTX_FLAG_DEBUG              (1u << 0)
#define UMESHU_GL_CTX_FLAG_FORWARD_COMPATIBLE (1u << 1)

/* Pixel format attribute bits for `umeshu_gl_pixel_format.flags`. */
#define UMESHU_GL_PF_FLAG_DOUBLEBUFFER (1u << 0)
#define UMESHU_GL_PF_FLAG_SRGB         (1u << 1)
#define UMESHU_GL_PF_FLAG_FLOAT        (1u << 2)
#define UMESHU_GL_PF_FLAG_STEREO       (1u << 3)

/* Status codes returned by the C ABI. */
enum umeshu_gl_status {
    UMESHU_GL_OK                   = 0,
    UMESHU_GL_ERR_INVALID          = -1,
    UMESHU_GL_ERR_UNSUPPORTED      = -2,
    UMESHU_GL_ERR_NO_BACKEND       = -3,
    UMESHU_GL_ERR_BAD_HANDLE       = -4,
    UMESHU_GL_ERR_BUFFER_TOO_SMALL = -5,
    UMESHU_GL_ERR_BACKEND          = -6,
    UMESHU_GL_ERR_VERSION          = -7,
    UMESHU_GL_ERR_BUSY             = -8,
};

struct umeshu_gl_caps {
    uint32_t abi_version;
    uint32_t max_gl_major;
    uint32_t max_gl_minor;
    uint32_t cap_flags;
};

struct umeshu_gl_pixel_format {
    int32_t  format_id;    /* 1-based WGL pixel format index */
    uint32_t red_bits;
    uint32_t green_bits;
    uint32_t blue_bits;
    uint32_t alpha_bits;
    uint32_t depth_bits;
    uint32_t stencil_bits;
    uint32_t samples;      /* 0 or 1 = single-sampled; 2/4/8 = MSAA */
    uint32_t flags;        /* UMESHU_GL_PF_FLAG_* */
    uint32_t _pad0;        /* explicit padding to 40 bytes */
};

struct umeshu_gl_context_desc {
    uint32_t abi_version;   /* must equal UMESHU_GL_ABI_VERSION */
    uint32_t major;         /* requested GL major version (1..=4) */
    uint32_t minor;         /* requested GL minor version */
    uint32_t profile_mask;  /* UMESHU_GL_PROFILE_* (0 selects default) */
    uint32_t flags;         /* UMESHU_GL_CTX_FLAG_* */
    uint32_t _pad0;         /* explicit padding for 8-byte alignment */
    uint64_t share_context; /* optional generation handle to share lists/objects with */
};

struct umeshu_gl_surface_desc {
    uint32_t abi_version;     /* must equal UMESHU_GL_ABI_VERSION */
    uint32_t pixel_format_id; /* 1-based ID from enumerate/choose_pixel_format */
    uint64_t window_id;       /* Win32 HWND value as uint64_t */
    uint64_t native_window;   /* ANativeWindow* / EGLNativeWindowType value (0 if headless) */
    uint32_t width;           /* surface width in pixels */
    uint32_t height;          /* surface height in pixels */
};

uint32_t    umeshu_gl_abi_version(void);
int32_t     umeshu_gl_probe_caps(struct umeshu_gl_caps *out_caps);
int32_t     umeshu_gl_enumerate_pixel_formats(struct umeshu_gl_pixel_format *out_formats,
                                              uint32_t capacity,
                                              uint32_t *out_count);
int32_t     umeshu_gl_choose_pixel_format(const struct umeshu_gl_pixel_format *desired,
                                          int32_t *out_format_id);
int32_t     umeshu_gl_create_surface(const struct umeshu_gl_surface_desc *desc,
                                     uint64_t *out_surface);
int32_t     umeshu_gl_resize_surface(uint64_t surface, uint32_t width, uint32_t height);
int32_t     umeshu_gl_destroy_surface(uint64_t surface);
int32_t     umeshu_gl_create_context(const struct umeshu_gl_context_desc *desc,
                                     uint64_t *out_context);
int32_t     umeshu_gl_destroy_context(uint64_t context);
int32_t     umeshu_gl_make_current(uint64_t surface, uint64_t context);
uint64_t    umeshu_gl_get_current_context(void);
int32_t     umeshu_gl_swap_buffers(uint64_t surface);
int32_t     umeshu_gl_set_swap_interval(int32_t interval);
void       *umeshu_gl_get_proc_address(const char *name);
const char *umeshu_gl_get_wgl_extensions(void);

#ifdef __cplusplus
}
#endif

#endif /* UMESHU_GL_H */
