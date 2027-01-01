#define WINE_UNIX_LIB 1
#define _WIN64 1
#define UMESHU_GUEST_EXPERIMENTAL 1

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "region.h"
#include <unistd.h>

#include "config.h"
#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wingdi.h"
#include "ntgdi.h"
#include "wine/opengl_driver.h"
#include "wine/unixlib.h"
#include "unixlib.h"
#include "unix_private.h"

extern const unixlib_entry_t __wine_unix_call_wow64_funcs[];

/* ==================== Controllable layout provider ==================== */

static umeshu_guest_layout_v1 g_layout;
static NTSTATUS g_layout_status = STATUS_SUCCESS;

__attribute__((visibility("default")))
NTSTATUS CDECL __wine_umeshu_guest_layout( umeshu_guest_layout_v1 *out, UINT size, UINT version )
{
    if (!out || size != sizeof(*out)) return STATUS_INFO_LENGTH_MISMATCH;
    if (version != UMESHU_GUEST_ABI_VERSION) return STATUS_REVISION_MISMATCH;
    if (g_layout_status != STATUS_SUCCESS) return g_layout_status;
    *out = g_layout;
    return STATUS_SUCCESS;
}

static uint32_t host_page_sz( void )
{
    long ps = sysconf( _SC_PAGESIZE );
    return (ps >= 4096 && ps <= 65536 && (ps & (ps - 1)) == 0) ? (uint32_t)ps : 4096u;
}

static void set_identity_layout( void )
{
    memset( &g_layout, 0, sizeof(g_layout) );
    g_layout.abi_version = UMESHU_GUEST_ABI_VERSION;
    g_layout.struct_size = sizeof(g_layout);
    g_layout.instance_id = 0x101;
    g_layout.generation = 1;
    g_layout.base = 0;
    g_layout.guest_end = UMESHU_GUEST_WINDOW_SIZE;
    g_layout.shared_data = UMESHU_GUEST_SHARED_ADDRESS;
    g_layout.guest_bits = 32;
    g_layout.guest32_mode = UMESHU_GUEST_IDENTITY;
    g_layout.shared_data_mode = UMESHU_GUEST_FIXED;
    g_layout.host_page_size = host_page_sz();
    g_layout.guest_page_size = 4096;
    g_layout.allocation_granularity = 65536;
    g_layout_status = STATUS_SUCCESS;
}

static uint64_t WINDOW_BASE;
static const uint64_t SHARED_DATA_RELOC = UINT64_C(0x2800000000);

static void set_window_layout( uint64_t generation )
{
    memset( &g_layout, 0, sizeof(g_layout) );
    g_layout.abi_version = UMESHU_GUEST_ABI_VERSION;
    g_layout.struct_size = sizeof(g_layout);
    g_layout.instance_id = 0x202;
    g_layout.generation = generation;
    g_layout.base = WINDOW_BASE;
    g_layout.guest_end = UMESHU_GUEST_WINDOW_SIZE;
    g_layout.shared_data = SHARED_DATA_RELOC;
    g_layout.guest_bits = 32;
    g_layout.guest32_mode = UMESHU_GUEST_WINDOW;
    g_layout.shared_data_mode = UMESHU_GUEST_RELOCATED;
    g_layout.host_page_size = host_page_sz();
    g_layout.guest_page_size = 4096;
    g_layout.allocation_granularity = 65536;
    g_layout_status = STATUS_SUCCESS;
}

/* ==================== Wine / ntdll runtime stubs ==================== */

static TEB *g_current_teb = NULL;
static DWORD g_last_error = 0;

unsigned char __wine_dbg_get_channel_flags( struct __wine_debug_channel *channel )
{
    (void)channel;
    return 0;
}

int __wine_dbg_header( enum __wine_debug_class cls, struct __wine_debug_channel *channel, const char *function )
{
    (void)cls; (void)channel; (void)function;
    return 0;
}

int __wine_dbg_output( const char *str )
{
    (void)str;
    return 0;
}

const char *__wine_dbg_strdup( const char *str )
{
    static char bufs[8][256];
    static int idx = 0;
    char *dst = bufs[idx++ & 7];
    if (!str) return "(null)";
    snprintf( dst, 256, "%s", str );
    return dst;
}

TEB * WINAPI NtCurrentTeb( void )
{
    return g_current_teb;
}

void WINAPI RtlSetLastWin32Error( DWORD err )
{
    g_last_error = err;
}

NTSTATUS WINAPI KeUserModeCallback( ULONG id, const void *args, ULONG len, void **ret_ptr, ULONG *ret_len )
{
    (void)id; (void)args; (void)len;
    if (ret_ptr) *ret_ptr = NULL;
    if (ret_len) *ret_len = 0;
    return STATUS_SUCCESS;
}

BOOL WINAPI NtGdiGetDCDword( HDC hdc, UINT method, DWORD *result )
{
    (void)hdc; (void)method;
    if (result) *result = 1;
    return TRUE;
}

NTSTATUS WINAPI NtQuerySystemInformation( SYSTEM_INFORMATION_CLASS cls, void *info, ULONG len, ULONG *ret_len )
{
    if (cls == SystemBasicInformation && info && len >= sizeof(SYSTEM_BASIC_INFORMATION))
    {
        SYSTEM_BASIC_INFORMATION *sbi = info;
        memset( sbi, 0, sizeof(*sbi) );
        sbi->PageSize = host_page_sz();
        sbi->AllocationGranularity = 65536;
        sbi->HighestUserAddress = (void *)UINT64_C(0x7fffffffffff);
        if (ret_len) *ret_len = sizeof(*sbi);
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_IMPLEMENTED;
}

/* VM bump allocator honoring MEM_ADDRESS_REQUIREMENTS inside the guest window */
static uint64_t g_vm_cursor_low = 0x10400000u;
static uint64_t g_vm_cursor_win;
static int g_vm_ex_calls = 0;

static NTSTATUS alloc_at( uint64_t addr, SIZE_T size, void **out_ptr, SIZE_T *out_size )
{
    size_t page = host_page_sz();
    size_t aligned = (size + page - 1) & ~(page - 1);
    if (!aligned) aligned = page;
    void *p = map_test_region((void *)(uintptr_t)addr, aligned);
    if (p == MAP_FAILED) return STATUS_NO_MEMORY;
    *out_ptr = p;
    *out_size = aligned;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtAllocateVirtualMemory( HANDLE process, PVOID *ret, ULONG_PTR zero_bits,
                                         SIZE_T *size_ptr, ULONG type, ULONG protect )
{
    (void)process; (void)zero_bits; (void)type; (void)protect;
    uint64_t addr = g_vm_cursor_low;
    NTSTATUS st = alloc_at( addr, *size_ptr, ret, size_ptr );
    if (st == STATUS_SUCCESS) g_vm_cursor_low += (*size_ptr + 0x10000u) & ~UINT64_C(0xffff);
    return st;
}

NTSTATUS WINAPI NtAllocateVirtualMemoryEx( HANDLE process, PVOID *ret, SIZE_T *size_ptr, ULONG type,
                                           ULONG protect, MEM_EXTENDED_PARAMETER *params, ULONG count )
{
    (void)process; (void)type; (void)protect;
    g_vm_ex_calls++;
    uint64_t low = g_vm_cursor_low;
    uint64_t high = UMESHU_GUEST_WINDOW_SIZE - 1;
    for (ULONG i = 0; i < count; i++)
    {
        if (params[i].Type == MemExtendedParameterAddressRequirements && params[i].Pointer)
        {
            const MEM_ADDRESS_REQUIREMENTS *req = params[i].Pointer;
            low = (uint64_t)(uintptr_t)req->LowestStartingAddress;
            high = (uint64_t)(uintptr_t)req->HighestEndingAddress;
        }
    }
    uint64_t addr;
    if (g_layout.guest32_mode == UMESHU_GUEST_WINDOW)
    {
        assert(low == g_layout.allocation_granularity && high == g_layout.guest_end - 1);
        low += g_layout.base;
        high += g_layout.base;
        addr = g_vm_cursor_win;
        if (addr < low) addr = (low + 0xffffu) & ~UINT64_C(0xffff);
        if (addr + *size_ptr - 1 > high) return STATUS_NO_MEMORY;
        NTSTATUS st = alloc_at( addr, *size_ptr, ret, size_ptr );
        if (st == STATUS_SUCCESS) g_vm_cursor_win = addr + ((*size_ptr + 0x10000u) & ~UINT64_C(0xffff));
        return st;
    }
    addr = g_vm_cursor_low;
    if (addr < low) addr = (low + 0xffffu) & ~UINT64_C(0xffff);
    NTSTATUS st = alloc_at( addr, *size_ptr, ret, size_ptr );
    if (st == STATUS_SUCCESS) g_vm_cursor_low = addr + ((*size_ptr + 0x10000u) & ~UINT64_C(0xffff));
    return st;
}

NTSTATUS WINAPI NtFreeVirtualMemory( HANDLE process, PVOID *addr_ptr, SIZE_T *size_ptr, ULONG type )
{
    (void)process; (void)type;
    if (addr_ptr && *addr_ptr && size_ptr && *size_ptr)
        munmap( *addr_ptr, *size_ptr );
    if (addr_ptr) *addr_ptr = NULL;
    if (size_ptr) *size_ptr = 0;
    return STATUS_SUCCESS;
}

/* ==================== Mock OpenGL Driver & Table ==================== */

static struct opengl_funcs g_gl_funcs;
static struct opengl_context g_mock_ctx;

static GLint g_array_buf_binding = 0;
static GLint g_vertex_array_binding, g_attrib_binding;
static GLint g_elem_buf_binding = 0;
static GLint g_unpack_buf_binding = 0;
static GLint g_pack_buf_binding = 0;
static GLint g_draw_indirect_binding = 0;
static GLint g_buf_size = 64;
static GLint g_buf_map_len = 64;
static GLenum g_mock_gl_error = GL_NO_ERROR;

static struct {
    int get_pf_calls;
    struct wgl_pixel_format *get_pf_ptr;
    int set_pf_calls;
    HDC set_pf_hdc;
    const PIXELFORMATDESCRIPTOR *set_pf_pfd;
    int create_ctx_calls;
    HDC create_ctx_hdc;
    const int *create_ctx_attribs;
    int create_pb_calls;
    HDC create_pb_hdc;
    const int *create_pb_attribs;
    int get_pb_dc_calls;
    HPBUFFERARB get_pb_dc_pb;
    int make_cur_calls;
    HDC make_cur_draw, make_cur_read;
    int swap_calls;
    HDC swap_hdc;

    int vertex_ptr_calls;
    const void *vertex_ptr;
    int attrib_ptr_calls;
    const void *attrib_ptr;
    int draw_elem_calls;
    const void *draw_elem_indices;
    int multi_draw_calls;
    const GLsizei *multi_draw_counts;
    const void *multi_draw_indices[4];
    int tex2d_calls;
    const void *tex2d_pixels;
    int read_px_calls;
    void *read_px_pixels;
    int draw_ind_calls;
    const void *draw_ind_ptr;
    int buf_data_calls;
    GLsizeiptr buf_data_size;
    const void *buf_data_ptr;
    int buf_subdata_calls;
    GLintptr buf_subdata_off;
    GLsizeiptr buf_subdata_size;
    const void *buf_subdata_ptr;
    int shader_src_calls;
    char shader_src_buf[128];
    int bind_bufs_range_calls;
    GLuint bind_bufs_first_buf;
    GLintptr bind_bufs_offsets[2];
    GLsizeiptr bind_bufs_sizes[2];
    int debug_cb_calls;
    int fence_sync_calls;
    int delete_sync_calls;
    GLsync deleted_sync;
    int map_buf_calls;
    int map_buf_range_calls;
    int unmap_buf_calls;
    void *next_map_ptr;
    void *get_ptr_val;
    int vdpau_calls;
    int cl_sync_calls;
    int egl_img_calls;
    int wgl_free_nv_calls;
} g_rec;

static void reset_rec( void )
{
    memset( &g_rec, 0, sizeof(g_rec) );
    g_mock_gl_error = GL_NO_ERROR;
}

static void mock_get_pixel_formats( struct wgl_pixel_format *formats, UINT max_formats,
                                    UINT *num_formats, UINT *num_onscreen_formats )
{
    g_rec.get_pf_calls++;
    g_rec.get_pf_ptr = formats;
    if (formats && max_formats >= 1)
    {
        memset( &formats[0], 0, sizeof(formats[0]) );
        formats[0].pfd.nSize = sizeof(PIXELFORMATDESCRIPTOR);
        formats[0].pfd.cColorBits = 32;
    }
    *num_formats = 2;
    *num_onscreen_formats = 1;
}

static BOOL WINAPI mock_wglSetPixelFormat( HDC hdc, int ipfd, const PIXELFORMATDESCRIPTOR *ppfd )
{
    (void)ipfd;
    g_rec.set_pf_calls++;
    g_rec.set_pf_hdc = hdc;
    g_rec.set_pf_pfd = ppfd;
    return TRUE;
}

static BOOL WINAPI mock_wglSwapBuffers( HDC hdc )
{
    g_rec.swap_calls++;
    g_rec.swap_hdc = hdc;
    return TRUE;
}

static struct opengl_context *mock_context_create( HDC hdc, struct opengl_context *shared, const int *attribs )
{
    static struct opengl_context created;
    (void)shared;
    g_rec.create_ctx_calls++;
    g_rec.create_ctx_hdc = hdc;
    g_rec.create_ctx_attribs = attribs;
    memset( &created, 0, sizeof(created) );
    created.attrs.major = attribs ? attribs[1] : 4;
    return &created;
}

static BOOL mock_context_destroy( struct opengl_context *ctx )
{
    (void)ctx;
    return TRUE;
}

static BOOL mock_context_flush( struct opengl_context *ctx, void (*flush)(void), UINT flags )
{
    assert( ctx == &g_mock_ctx && !flags );
    if (flush) flush();
    return TRUE;
}

static BOOL mock_make_current( HDC draw_hdc, HDC read_hdc, struct opengl_context *ctx )
{
    if (ctx != &g_mock_ctx) return FALSE;
    g_rec.make_cur_calls++;
    g_rec.make_cur_draw = draw_hdc;
    g_rec.make_cur_read = read_hdc;
    return TRUE;
}

static BOOL mock_pbuffer_create( HDC hdc, int format, SIZE size, const int *attribs, HPBUFFERARB client_pbuffer )
{
    struct opengl_client_pbuffer *pb = opengl_client_pbuffer_from_client( client_pbuffer );
    (void)format; (void)size;
    g_rec.create_pb_calls++;
    g_rec.create_pb_hdc = hdc;
    g_rec.create_pb_attribs = attribs;
    pb->unix_handle = 0x55AA;
    pb->unix_funcs = (UINT_PTR)&g_gl_funcs;
    return TRUE;
}

static HDC WINAPI mock_wglGetPbufferDCARB( HPBUFFERARB pb )
{
    g_rec.get_pb_dc_calls++;
    g_rec.get_pb_dc_pb = pb;
    return (HDC)(UINT_PTR)0x0002BEEFu;
}

static void WINAPI mock_glGetIntegerv( GLenum pname, GLint *data )
{
    switch (pname)
    {
    case GL_ARRAY_BUFFER_BINDING: *data = g_array_buf_binding; break;
    case GL_VERTEX_ARRAY_BUFFER_BINDING: *data = g_vertex_array_binding; break;
    case GL_ELEMENT_ARRAY_BUFFER_BINDING: *data = g_elem_buf_binding; break;
    case GL_PIXEL_UNPACK_BUFFER_BINDING: *data = g_unpack_buf_binding; break;
    case GL_PIXEL_PACK_BUFFER_BINDING: *data = g_pack_buf_binding; break;
    case GL_DRAW_INDIRECT_BUFFER_BINDING: *data = g_draw_indirect_binding; break;
    default: *data = 0; break;
    }
}

static void WINAPI mock_glGetVertexAttribiv( GLuint index, GLenum pname, GLint *params )
{
    (void)index;
    if (pname == GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING) *params = g_attrib_binding;
    else *params = 0;
}

static GLenum WINAPI mock_glGetError( void )
{
    GLenum e = g_mock_gl_error;
    g_mock_gl_error = GL_NO_ERROR;
    return e;
}

static void WINAPI mock_glGetBufferParameteriv( GLenum target, GLenum pname, GLint *params )
{
    (void)target;
    if (pname == GL_BUFFER_SIZE) *params = g_buf_size;
    else if (pname == GL_BUFFER_MAP_LENGTH) *params = g_buf_map_len;
    else *params = 0;
}

static void WINAPI mock_glVertexPointer( GLint size, GLenum type, GLsizei stride, const void *ptr )
{
    (void)size; (void)type; (void)stride;
    g_rec.vertex_ptr_calls++;
    g_vertex_array_binding = g_array_buf_binding;
    g_rec.vertex_ptr = ptr;
}

static void WINAPI mock_glVertexAttribPointer( GLuint index, GLint size, GLenum type,
                                               GLboolean normalized, GLsizei stride, const void *ptr )
{
    (void)index; (void)size; (void)type; (void)normalized; (void)stride;
    g_rec.attrib_ptr_calls++;
    g_attrib_binding = g_array_buf_binding;
    g_rec.attrib_ptr = ptr;
}

static void WINAPI mock_glDrawElements( GLenum mode, GLsizei count, GLenum type, const void *indices )
{
    (void)mode; (void)count; (void)type;
    g_rec.draw_elem_calls++;
    g_rec.draw_elem_indices = indices;
}

static void WINAPI mock_glMultiDrawElements( GLenum mode, const GLsizei *count, GLenum type,
                                             const void *const *indices, GLsizei drawcount )
{
    (void)mode; (void)type;
    g_rec.multi_draw_calls++;
    g_rec.multi_draw_counts = count;
    for (GLsizei i = 0; i < drawcount && i < 4; i++) g_rec.multi_draw_indices[i] = indices[i];
}

static void WINAPI mock_glTexImage2D( GLenum target, GLint level, GLint internalformat, GLsizei width,
                                      GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels )
{
    (void)target; (void)level; (void)internalformat; (void)width; (void)height; (void)border; (void)format; (void)type;
    g_rec.tex2d_calls++;
    g_rec.tex2d_pixels = pixels;
}

static void WINAPI mock_glReadPixels( GLint x, GLint y, GLsizei width, GLsizei height,
                                      GLenum format, GLenum type, void *pixels )
{
    (void)x; (void)y; (void)width; (void)height; (void)format; (void)type;
    g_rec.read_px_calls++;
    g_rec.read_px_pixels = pixels;
}

static void WINAPI mock_glDrawArraysIndirect( GLenum mode, const void *indirect )
{
    (void)mode;
    g_rec.draw_ind_calls++;
    g_rec.draw_ind_ptr = indirect;
}

static void WINAPI mock_glGetPointerv( GLenum pname, void **params )
{
    (void)pname;
    *params = g_rec.get_ptr_val;
}

static void WINAPI mock_glGetVertexAttribPointerv( GLuint index, GLenum pname, void **pointer )
{
    (void)index; (void)pname;
    *pointer = g_rec.get_ptr_val;
}

static void WINAPI mock_glBufferData( GLenum target, GLsizeiptr size, const void *data, GLenum usage )
{
    (void)target; (void)usage;
    g_rec.buf_data_calls++;
    g_rec.buf_data_size = size;
    g_rec.buf_data_ptr = data;
}

static void WINAPI mock_glBufferSubData( GLenum target, GLintptr offset, GLsizeiptr size, const void *data )
{
    (void)target;
    g_rec.buf_subdata_calls++;
    g_rec.buf_subdata_off = offset;
    g_rec.buf_subdata_size = size;
    g_rec.buf_subdata_ptr = data;
}

static void WINAPI mock_glShaderSource( GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length )
{
    (void)shader; (void)length;
    g_rec.shader_src_calls++;
    g_rec.shader_src_buf[0] = '\0';
    for (GLsizei i = 0; i < count; i++)
    {
        if (string && string[i]) strncat( g_rec.shader_src_buf, string[i], sizeof(g_rec.shader_src_buf) - strlen(g_rec.shader_src_buf) - 1 );
    }
}

static void WINAPI mock_glBindBuffersRange( GLenum target, GLuint first, GLsizei count,
                                            const GLuint *buffers, const GLintptr *offsets, const GLsizeiptr *sizes )
{
    (void)target; (void)first;
    g_rec.bind_bufs_range_calls++;
    g_rec.bind_bufs_first_buf = buffers ? buffers[0] : 0;
    for (GLsizei i = 0; i < count && i < 2; i++)
    {
        g_rec.bind_bufs_offsets[i] = offsets ? offsets[i] : -1;
        g_rec.bind_bufs_sizes[i] = sizes ? sizes[i] : -1;
    }
}

static const GLubyte * WINAPI mock_glGetString( GLenum name )
{
    if (name == GL_VENDOR) return (const GLubyte *)"UmeshuGuestGL";
    return (const GLubyte *)"4.6";
}

static void WINAPI mock_glDebugMessageCallback( GLDEBUGPROC callback, const void *userParam )
{
    (void)callback; (void)userParam;
    g_rec.debug_cb_calls++;
}

static GLsync WINAPI mock_glFenceSync( GLenum condition, GLbitfield flags )
{
    (void)condition; (void)flags;
    g_rec.fence_sync_calls++;
    return (GLsync)(uintptr_t)0xFEEDFACE1234ULL;
}

static void WINAPI mock_glDeleteSync( GLsync sync )
{
    g_rec.delete_sync_calls++;
    g_rec.deleted_sync = sync;
}

static void * WINAPI mock_glMapBuffer( GLenum target, GLenum access )
{
    (void)target; (void)access;
    g_rec.map_buf_calls++;
    return g_rec.next_map_ptr;
}

static void * WINAPI mock_glMapBufferRange( GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access )
{
    (void)target; (void)offset; (void)length; (void)access;
    g_rec.map_buf_range_calls++;
    return g_rec.next_map_ptr;
}

static void WINAPI mock_glGetBufferPointerv( GLenum target, GLenum pname, void **params )
{
    (void)target; (void)pname;
    *params = g_rec.next_map_ptr;
}

static GLboolean WINAPI mock_glUnmapBuffer( GLenum target )
{
    (void)target;
    g_rec.unmap_buf_calls++;
    return GL_TRUE;
}

static void WINAPI mock_glVDPAUInitNV( const void *vdpDevice, const void *getProcAddress )
{
    (void)vdpDevice; (void)getProcAddress;
    g_rec.vdpau_calls++;
}

static GLsync WINAPI mock_glCreateSyncFromCLeventARB( struct _cl_context *ctx, struct _cl_event *ev, GLbitfield flags )
{
    (void)ctx; (void)ev; (void)flags;
    g_rec.cl_sync_calls++;
    return (GLsync)(uintptr_t)0x1234;
}

static void WINAPI mock_glEGLImageTargetTexStorageEXT( GLenum target, GLeglImageOES image, const GLint *attrib_list )
{
    (void)target; (void)image; (void)attrib_list;
    g_rec.egl_img_calls++;
}

static void WINAPI mock_wglFreeMemoryNV( void *pointer )
{
    (void)pointer;
    g_rec.wgl_free_nv_calls++;
}

const struct opengl_funcs * CDECL __wine_get_opengl_driver( UINT version )
{
    (void)version;
    return &g_gl_funcs;
}

const struct vulkan_funcs * CDECL __wine_get_vulkan_driver( UINT version )
{
    (void)version;
    return NULL;
}

static void init_mock_gl_funcs( void )
{
    memset( &g_gl_funcs, 0, sizeof(g_gl_funcs) );
    g_gl_funcs.p_get_pixel_formats = mock_get_pixel_formats;
    g_gl_funcs.p_wglSetPixelFormat = mock_wglSetPixelFormat;
    g_gl_funcs.p_wglSwapBuffers = mock_wglSwapBuffers;
    g_gl_funcs.p_context_create = mock_context_create;
    g_gl_funcs.p_context_destroy = mock_context_destroy;
    g_gl_funcs.p_context_flush = mock_context_flush;
    g_gl_funcs.p_make_current = mock_make_current;
    g_gl_funcs.p_pbuffer_create = mock_pbuffer_create;
    g_gl_funcs.p_wglGetPbufferDCARB = mock_wglGetPbufferDCARB;
    g_gl_funcs.p_glGetIntegerv = mock_glGetIntegerv;
    g_gl_funcs.p_glGetVertexAttribiv = mock_glGetVertexAttribiv;
    g_gl_funcs.p_glGetError = mock_glGetError;
    g_gl_funcs.p_glGetBufferParameteriv = mock_glGetBufferParameteriv;
    g_gl_funcs.p_glVertexPointer = mock_glVertexPointer;
    g_gl_funcs.p_glVertexAttribPointer = mock_glVertexAttribPointer;
    g_gl_funcs.p_glDrawElements = mock_glDrawElements;
    g_gl_funcs.p_glMultiDrawElements = mock_glMultiDrawElements;
    g_gl_funcs.p_glTexImage2D = mock_glTexImage2D;
    g_gl_funcs.p_glReadPixels = mock_glReadPixels;
    g_gl_funcs.p_glDrawArraysIndirect = mock_glDrawArraysIndirect;
    g_gl_funcs.p_glGetPointerv = mock_glGetPointerv;
    g_gl_funcs.p_glGetVertexAttribPointerv = mock_glGetVertexAttribPointerv;
    g_gl_funcs.p_glBufferData = mock_glBufferData;
    g_gl_funcs.p_glBufferSubData = mock_glBufferSubData;
    g_gl_funcs.p_glShaderSource = mock_glShaderSource;
    g_gl_funcs.p_glBindBuffersRange = mock_glBindBuffersRange;
    g_gl_funcs.p_glGetString = mock_glGetString;
    g_gl_funcs.p_glDebugMessageCallback = mock_glDebugMessageCallback;
    g_gl_funcs.p_glFenceSync = mock_glFenceSync;
    g_gl_funcs.p_glDeleteSync = mock_glDeleteSync;
    g_gl_funcs.p_glMapBuffer = mock_glMapBuffer;
    g_gl_funcs.p_glMapBufferRange = mock_glMapBufferRange;
    g_gl_funcs.p_glGetBufferPointerv = mock_glGetBufferPointerv;
    g_gl_funcs.p_glUnmapBuffer = mock_glUnmapBuffer;
    g_gl_funcs.p_glVDPAUInitNV = mock_glVDPAUInitNV;
    g_gl_funcs.p_glCreateSyncFromCLeventARB = mock_glCreateSyncFromCLeventARB;
    g_gl_funcs.p_glEGLImageTargetTexStorageEXT = mock_glEGLImageTargetTexStorageEXT;
    g_gl_funcs.p_wglFreeMemoryNV = mock_wglFreeMemoryNV;
}

/* Helper to set up TEB64 + TEB32 inside a mapped region at `region_base` (guest offset `guest_off`) */
static void setup_teb_pair( void *region_base, uint32_t guest_off, PTR32 *teb32_guest_out, TEB **teb64_host_out,
                            struct opengl_client_context **client_ctx_host_out, PTR32 *client_ctx_guest_out )
{
    char *base = (char *)region_base;
    static struct opengl_drawable drawable;
    TEB *teb64 = (TEB *)(base + 0x0000);
    TEB32 *teb32 = (TEB32 *)(base + 0x2000);
    struct opengl_client_context *cctx = (struct opengl_client_context *)(base + 0x4000);

    memset( teb64, 0, sizeof(*teb64) );
    memset( teb32, 0, sizeof(*teb32) );
    memset( cctx, 0, sizeof(*cctx) );

    teb32->WowTebOffset = -0x2000;
    teb64->glTable = &g_gl_funcs;
    teb64->glContext = &g_mock_ctx;
    /* The current offscreen context is independent of subsequent creates.
     * Its framebuffer belongs to the caller, with no WGL default drawable. */
    cctx->initialized = TRUE;
    g_mock_ctx.draw = g_mock_ctx.read = &drawable;
    g_mock_ctx.draw_fbo = g_mock_ctx.read_fbo = 1;
    g_mock_ctx.client_context = &cctx->obj;
    cctx->unix_handle = (UINT_PTR)&g_mock_ctx;
    cctx->unix_funcs = (UINT_PTR)&g_gl_funcs;

    g_current_teb = teb64;
    *teb32_guest_out = guest_off + 0x2000u;
    *teb64_host_out = teb64;
    *client_ctx_host_out = cctx;
    *client_ctx_guest_out = guest_off + 0x4000u;
}

#define CHECK(cond) do { if (!(cond)) { fprintf( stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond ); exit(1); } } while (0)

int main( void )
{
    /* Map 3 distinct regions:
     * 1) Low <4GiB identity memory at 0x10000000 (2 MiB)
     * 2) High-address guest window at WINDOW_BASE + 0x00100000 (2 MiB) + boundary page at WINDOW_BASE + 0xFFFF0000
     * 3) Out-of-window host memory (64 KiB)
     */
    const uint32_t LOW_GUEST_OFF = 0x10000000u;
    const uint32_t WIN_GUEST_OFF = 0x00100000u;
    WINDOW_BASE = reserve_test_window();
    void *low_mem = map_test_region((void *)(uintptr_t)LOW_GUEST_OFF, 0x200000);
    void *win_mem = map_test_region((void *)(uintptr_t)(WINDOW_BASE + WIN_GUEST_OFF), 0x200000);
    void *win_tail = map_test_region((void *)(uintptr_t)(WINDOW_BASE + 0xFFFF0000u), 0x10000);
    void *outside_mem = map_test_region(NULL, 0x10000);
    CHECK( win_mem != MAP_FAILED && win_tail != MAP_FAILED && outside_mem != MAP_FAILED );

    g_vm_cursor_win = WINDOW_BASE + 0x2000000;
    init_mock_gl_funcs();

    /* ==================== 1. IDENTITY MODE TESTS ==================== */
    set_identity_layout();
    if (low_mem != MAP_FAILED)
    {
        PTR32 teb32 = 0, cctx32 = 0;
        TEB *teb64 = NULL;
        struct opengl_client_context *cctx = NULL;
        setup_teb_pair( low_mem, LOW_GUEST_OFF, &teb32, &teb64, &cctx, &cctx32 );

        struct process_attach_params pa = { .call_gl_debug_message_callback = 0x1111 };
        CHECK( __wine_unix_call_wow64_funcs[unix_process_attach]( &pa ) == STATUS_SUCCESS );
        CHECK( __wine_unix_call_wow64_funcs[unix_thread_attach]( NULL ) == STATUS_SUCCESS );

        /* Identity glVertexPointer (unbound & bound) */
        reset_rec();
        g_array_buf_binding = 0;
        struct { PTR32 teb; GLint size; GLenum type; GLsizei stride; PTR32 pointer; } vp = {
            teb32, 3, GL_FLOAT, 12, LOW_GUEST_OFF + 0x8000u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glVertexPointer]( &vp ) == STATUS_SUCCESS );
        CHECK( g_rec.vertex_ptr_calls == 1 && g_rec.vertex_ptr == (void *)(uintptr_t)(LOW_GUEST_OFF + 0x8000u) );

        /* Identity unadapted entry preserves original behavior */
        reset_rec();
        struct { PTR32 teb; PTR32 vdpDevice; PTR32 getProcAddress; } vdp = { teb32, 0x1234, 0x5678 };
        CHECK( __wine_unix_call_wow64_funcs[unix_glVDPAUInitNV]( &vdp ) == STATUS_SUCCESS );
        CHECK( g_rec.vdpau_calls == 1 );

        /* Identity glMapBuffer in low memory */
        reset_rec();
        g_array_buf_binding = 1;
        g_buf_size = 64;
        g_rec.next_map_ptr = (char *)low_mem + 0x10000;
        struct { PTR32 teb; GLenum target; GLenum access; PTR32 ret; } mb = { teb32, GL_ARRAY_BUFFER, GL_READ_WRITE, 0 };
        CHECK( __wine_unix_call_wow64_funcs[unix_glMapBuffer]( &mb ) == STATUS_SUCCESS );
        CHECK( mb.ret == LOW_GUEST_OFF + 0x10000u );
        struct { PTR32 teb; GLenum target; GLboolean ret; } ub = { teb32, GL_ARRAY_BUFFER, 0 };
        CHECK( __wine_unix_call_wow64_funcs[unix_glUnmapBuffer]( &ub ) == STATUS_SUCCESS );
        CHECK( ub.ret == GL_TRUE );
    }
    puts(low_mem == MAP_FAILED ? "[opengl32] SKIP low identity mapping (unavailable)" : "[opengl32] identity mode tests PASSED");

    /* ==================== 2. WINDOW MODE TESTS ==================== */
    set_window_layout( 1 );
    {
        PTR32 teb32 = 0, cctx32 = 0;
        TEB *teb64 = NULL;
        struct opengl_client_context *cctx = NULL;
        setup_teb_pair( win_mem, WIN_GUEST_OFF, &teb32, &teb64, &cctx, &cctx32 );

        struct process_attach_params pa = { .call_gl_debug_message_callback = 0x2222 };
        CHECK( __wine_unix_call_wow64_funcs[unix_process_attach]( &pa ) == STATUS_SUCCESS );
        CHECK( __wine_unix_call_wow64_funcs[unix_thread_attach]( NULL ) == STATUS_SUCCESS );

        /* 2a. wow64_get_pixel_formats: raw HDC, decoded formats */
        reset_rec();
        struct {
            PTR32 teb; PTR32 hdc; PTR32 formats; UINT max_formats; UINT num_formats; UINT num_onscreen_formats;
        } gpf = { teb32, 0x00010042u, WIN_GUEST_OFF + 0x8000u, 2, 0, 0 };
        CHECK( __wine_unix_call_wow64_funcs[unix_get_pixel_formats]( &gpf ) == STATUS_SUCCESS );
        CHECK( g_rec.get_pf_calls == 1 );
        CHECK( g_rec.get_pf_ptr == (struct wgl_pixel_format *)((char *)win_mem + 0x8000) );
        CHECK( gpf.num_formats == 2 && gpf.num_onscreen_formats == 1 );
        CHECK( ((struct wgl_pixel_format *)((char *)win_mem + 0x8000))->pfd.cColorBits == 32 );

        /* 2b. WGL special wrappers: raw HDC, decoded structs, reverse-encoded context/pbuffer */
        reset_rec();
        PIXELFORMATDESCRIPTOR *pfd_host = (PIXELFORMATDESCRIPTOR *)((char *)win_mem + 0x9000);
        memset( pfd_host, 0, sizeof(*pfd_host) );
        pfd_host->nSize = sizeof(*pfd_host);
        struct { PTR32 teb; PTR32 hdc; int ipfd; PTR32 ppfd; BOOL ret; } spf = {
            teb32, 0x00010042u, 1, WIN_GUEST_OFF + 0x9000u, FALSE
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_wglSetPixelFormat]( &spf ) == STATUS_SUCCESS );
        CHECK( spf.ret == TRUE && g_rec.set_pf_hdc == (HDC)(UINT_PTR)0x00010042u && g_rec.set_pf_pfd == pfd_host );

        reset_rec();
        int *attribs_host = (int *)((char *)win_mem + 0x9200);
        attribs_host[0] = 0x2091; attribs_host[1] = 4; attribs_host[2] = 0;
        PTR32 new_ctx_guest = WIN_GUEST_OFF + 0x10000u;
        struct { PTR32 teb; PTR32 hDC; PTR32 hShareContext; PTR32 attribList; PTR32 ret; } cc = {
            teb32, 0x00010042u, 0, WIN_GUEST_OFF + 0x9200u, new_ctx_guest
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_wglCreateContextAttribsARB]( &cc ) == STATUS_SUCCESS );
        CHECK( g_rec.create_ctx_calls == 1 && g_rec.create_ctx_hdc == (HDC)(UINT_PTR)0x00010042u );
        CHECK( g_rec.create_ctx_attribs == attribs_host );
        CHECK( cc.ret == new_ctx_guest );

        reset_rec();
        PTR32 pb_guest = WIN_GUEST_OFF + 0x18000u;
        struct { PTR32 teb; PTR32 hDC; int iPixelFormat; int iWidth; int iHeight; PTR32 piAttribList; PTR32 ret; } cpb = {
            teb32, 0x00010042u, 1, 64, 64, WIN_GUEST_OFF + 0x9200u, pb_guest
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_wglCreatePbufferARB]( &cpb ) == STATUS_SUCCESS );
        CHECK( g_rec.create_pb_calls == 1 && g_rec.create_pb_hdc == (HDC)(UINT_PTR)0x00010042u && cpb.ret == pb_guest );

        reset_rec();
        struct { PTR32 teb; PTR32 hPbuffer; PTR32 ret; } gpbdc = { teb32, pb_guest, 0 };
        CHECK( __wine_unix_call_wow64_funcs[unix_wglGetPbufferDCARB]( &gpbdc ) == STATUS_SUCCESS );
        CHECK( g_rec.get_pb_dc_calls == 1 && g_rec.get_pb_dc_pb == (HPBUFFERARB)((char *)win_mem + 0x18000) );
        CHECK( gpbdc.ret == 0x0002BEEFu ); /* raw HDC NOT shifted! */

        reset_rec();
        struct { PTR32 teb; PTR32 hDrawDC; PTR32 hReadDC; PTR32 hglrc; BOOL ret; } mc = {
            teb32, 0x00010042u, 0x00010043u, cctx32, FALSE
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_wglMakeContextCurrentARB]( &mc ) == STATUS_SUCCESS );
        CHECK( mc.ret == TRUE && g_rec.make_cur_draw == (HDC)(UINT_PTR)0x00010042u && g_rec.make_cur_read == (HDC)(UINT_PTR)0x00010043u );

        CHECK( g_mock_ctx.client_context == &cctx->obj && teb64->glContext == &g_mock_ctx );

        /* 2c. VBO binding distinction: glVertexPointer & glVertexAttribPointer */
        reset_rec();
        g_array_buf_binding = 0; /* NO VBO bound -> client memory pointer MUST be decoded (+ B) */
        struct { PTR32 teb; GLint size; GLenum type; GLsizei stride; PTR32 pointer; } vp_unbound = {
            teb32, 3, GL_FLOAT, 12, WIN_GUEST_OFF + 0xA000u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glVertexPointer]( &vp_unbound ) == STATUS_SUCCESS );
        CHECK( g_rec.vertex_ptr_calls == 1 && g_rec.vertex_ptr == (void *)((char *)win_mem + 0xA000) );

        reset_rec();
        g_array_buf_binding = 7; /* VBO bound -> raw byte offset MUST NOT get + B! */
        struct { PTR32 teb; GLint size; GLenum type; GLsizei stride; PTR32 pointer; } vp_bound = {
            teb32, 3, GL_FLOAT, 12, 0x20u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glVertexPointer]( &vp_bound ) == STATUS_SUCCESS );
        CHECK( g_rec.vertex_ptr_calls == 1 && g_rec.vertex_ptr == (void *)(uintptr_t)0x20u );

        reset_rec();
        g_array_buf_binding = 0;
        struct { PTR32 teb; GLuint index; GLint size; GLenum type; GLboolean normalized; GLsizei stride; PTR32 pointer; } vap_u = {
            teb32, 0, 4, GL_FLOAT, GL_FALSE, 16, WIN_GUEST_OFF + 0xA100u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glVertexAttribPointer]( &vap_u ) == STATUS_SUCCESS );
        CHECK( g_rec.attrib_ptr_calls == 1 && g_rec.attrib_ptr == (void *)((char *)win_mem + 0xA100) );

        reset_rec();
        g_array_buf_binding = 9;
        struct { PTR32 teb; GLuint index; GLint size; GLenum type; GLboolean normalized; GLsizei stride; PTR32 pointer; } vap_b = {
            teb32, 0, 4, GL_FLOAT, GL_FALSE, 16, 0x40u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glVertexAttribPointer]( &vap_b ) == STATUS_SUCCESS );
        CHECK( g_rec.attrib_ptr_calls == 1 && g_rec.attrib_ptr == (void *)(uintptr_t)0x40u );

        /* 2d. EBO binding distinction: glDrawElements & glMultiDrawElements */
        reset_rec();
        g_elem_buf_binding = 0;
        struct { PTR32 teb; GLenum mode; GLsizei count; GLenum type; PTR32 indices; } de_u = {
            teb32, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, WIN_GUEST_OFF + 0xA200u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glDrawElements]( &de_u ) == STATUS_SUCCESS );
        CHECK( g_rec.draw_elem_calls == 1 && g_rec.draw_elem_indices == (void *)((char *)win_mem + 0xA200) );

        reset_rec();
        g_elem_buf_binding = 11;
        struct { PTR32 teb; GLenum mode; GLsizei count; GLenum type; PTR32 indices; } de_b = {
            teb32, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0x18u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glDrawElements]( &de_b ) == STATUS_SUCCESS );
        CHECK( g_rec.draw_elem_calls == 1 && g_rec.draw_elem_indices == (void *)(uintptr_t)0x18u );

        /* glMultiDrawElements: array of pointers when EBO==0 vs raw offsets when EBO!=0 */
        GLsizei *mde_counts = (GLsizei *)((char *)win_mem + 0xA300);
        mde_counts[0] = 3; mde_counts[1] = 6;
        PTR32 *mde_ptrs = (PTR32 *)((char *)win_mem + 0xA340);
        mde_ptrs[0] = WIN_GUEST_OFF + 0xA400u;
        mde_ptrs[1] = WIN_GUEST_OFF + 0xA420u;
        struct { PTR32 teb; GLenum mode; PTR32 count; GLenum type; PTR32 indices; GLsizei drawcount; } mde = {
            teb32, GL_TRIANGLES, WIN_GUEST_OFF + 0xA300u, GL_UNSIGNED_INT, WIN_GUEST_OFF + 0xA340u, 2
        };
        reset_rec();
        g_elem_buf_binding = 0;
        CHECK( __wine_unix_call_wow64_funcs[unix_glMultiDrawElements]( &mde ) == STATUS_SUCCESS );
        CHECK( g_rec.multi_draw_calls == 1 && g_rec.multi_draw_counts == mde_counts );
        CHECK( g_rec.multi_draw_indices[0] == (void *)((char *)win_mem + 0xA400) );
        CHECK( g_rec.multi_draw_indices[1] == (void *)((char *)win_mem + 0xA420) );

        reset_rec();
        g_elem_buf_binding = 12;
        mde_ptrs[0] = 0x10u;
        mde_ptrs[1] = 0x30u;
        CHECK( __wine_unix_call_wow64_funcs[unix_glMultiDrawElements]( &mde ) == STATUS_SUCCESS );
        CHECK( g_rec.multi_draw_calls == 1 );
        CHECK( g_rec.multi_draw_indices[0] == (void *)(uintptr_t)0x10u );
        CHECK( g_rec.multi_draw_indices[1] == (void *)(uintptr_t)0x30u );

        /* 2e. PBO & DrawIndirect binding distinction */
        reset_rec();
        g_unpack_buf_binding = 0;
        struct { PTR32 teb; GLenum target; GLint level; GLint internalformat; GLsizei width; GLsizei height; GLint border; GLenum format; GLenum type; PTR32 pixels; } tex = {
            teb32, GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, WIN_GUEST_OFF + 0xB000u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glTexImage2D]( &tex ) == STATUS_SUCCESS );
        CHECK( g_rec.tex2d_pixels == (void *)((char *)win_mem + 0xB000) );

        reset_rec();
        g_unpack_buf_binding = 3;
        tex.pixels = 0x80u;
        CHECK( __wine_unix_call_wow64_funcs[unix_glTexImage2D]( &tex ) == STATUS_SUCCESS );
        CHECK( g_rec.tex2d_pixels == (void *)(uintptr_t)0x80u );

        reset_rec();
        g_pack_buf_binding = 0;
        struct { PTR32 teb; GLint x; GLint y; GLsizei width; GLsizei height; GLenum format; GLenum type; PTR32 pixels; } rpx = {
            teb32, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, WIN_GUEST_OFF + 0xB100u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glReadPixels]( &rpx ) == STATUS_SUCCESS );
        CHECK( g_rec.read_px_pixels == (void *)((char *)win_mem + 0xB100) );

        reset_rec();
        g_pack_buf_binding = 4;
        rpx.pixels = 0x100u;
        CHECK( __wine_unix_call_wow64_funcs[unix_glReadPixels]( &rpx ) == STATUS_SUCCESS );
        CHECK( g_rec.read_px_pixels == (void *)(uintptr_t)0x100u );

        reset_rec();
        g_draw_indirect_binding = 0;
        struct { PTR32 teb; GLenum mode; PTR32 indirect; } di = { teb32, GL_TRIANGLES, WIN_GUEST_OFF + 0xB200u };
        CHECK( __wine_unix_call_wow64_funcs[unix_glDrawArraysIndirect]( &di ) == STATUS_SUCCESS );
        CHECK( g_rec.draw_ind_ptr == (void *)((char *)win_mem + 0xB200) );

        reset_rec();
        g_draw_indirect_binding = 5;
        di.indirect = 0x20u;
        CHECK( __wine_unix_call_wow64_funcs[unix_glDrawArraysIndirect]( &di ) == STATUS_SUCCESS );
        CHECK( g_rec.draw_ind_ptr == (void *)(uintptr_t)0x20u );

        /* 2f. glGetPointerv & glGetVertexAttribPointerv */
        PTR32 *out_ptr32 = (PTR32 *)((char *)win_mem + 0xB300);
        reset_rec();
        g_array_buf_binding = 0;
        CHECK( __wine_unix_call_wow64_funcs[unix_glVertexPointer]( &vp_unbound ) == STATUS_SUCCESS );
        g_array_buf_binding = 7; /* A later bind does not change the stored array binding. */
        g_rec.get_ptr_val = (char *)win_mem + 0xA000;
        struct { PTR32 teb; GLenum pname; PTR32 params; } gpv = { teb32, GL_VERTEX_ARRAY_POINTER, WIN_GUEST_OFF + 0xB300u };
        CHECK( __wine_unix_call_wow64_funcs[unix_glGetPointerv]( &gpv ) == STATUS_SUCCESS );
        CHECK( *out_ptr32 == WIN_GUEST_OFF + 0xA000u );

        /* Bound VBO -> raw byte offset preserved */
        CHECK( __wine_unix_call_wow64_funcs[unix_glVertexPointer]( &vp_bound ) == STATUS_SUCCESS );
        g_array_buf_binding = 0;
        g_rec.get_ptr_val = (void *)(uintptr_t)0x20u;
        CHECK( __wine_unix_call_wow64_funcs[unix_glGetPointerv]( &gpv ) == STATUS_SUCCESS );
        CHECK( *out_ptr32 == 0x20u );

        /* Unbound VBO returning out-of-window host VA -> rejected without leaking B */
        CHECK( __wine_unix_call_wow64_funcs[unix_glVertexAttribPointer]( &vap_u ) == STATUS_SUCCESS );
        g_rec.get_ptr_val = outside_mem;
        *out_ptr32 = 0xDEADBEEFu;
        struct { PTR32 teb; GLuint index; GLenum pname; PTR32 pointer; } gvap = {
            teb32, 0, GL_VERTEX_ATTRIB_ARRAY_POINTER, WIN_GUEST_OFF + 0xB300u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glGetVertexAttribPointerv]( &gvap ) == STATUS_ACCESS_VIOLATION );
        CHECK( *out_ptr32 == 0u );

        /* 2g. glBufferData & glBufferSubData: GLsizeiptr/GLintptr NOT shifted, tail overflow rejected */
        reset_rec();
        g_array_buf_binding = 1;
        struct { PTR32 teb; GLenum target; PTR32 size; PTR32 data; GLenum usage; } bd = {
            teb32, GL_ARRAY_BUFFER, 256u, WIN_GUEST_OFF + 0xC000u, GL_STATIC_DRAW
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glBufferData]( &bd ) == STATUS_SUCCESS );
        CHECK( g_rec.buf_data_calls == 1 && g_rec.buf_data_size == 256 && g_rec.buf_data_ptr == (char *)win_mem + 0xC000 );

        /* Tail crossing guest_end -> STATUS_ACCESS_VIOLATION without calling driver! */
        reset_rec();
        bd.size = 64u;
        bd.data = 0xFFFFFFE0u; /* only 32 bytes left before 4GiB! */
        CHECK( __wine_unix_call_wow64_funcs[unix_glBufferData]( &bd ) == STATUS_ACCESS_VIOLATION );
        CHECK( g_rec.buf_data_calls == 0 );

        reset_rec();
        struct { PTR32 teb; GLenum target; PTR32 offset; PTR32 size; PTR32 data; } bsd = {
            teb32, GL_ARRAY_BUFFER, 128u, 64u, WIN_GUEST_OFF + 0xC000u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glBufferSubData]( &bsd ) == STATUS_SUCCESS );
        CHECK( g_rec.buf_subdata_calls == 1 && g_rec.buf_subdata_off == 128 && g_rec.buf_subdata_size == 64 );
        CHECK( g_rec.buf_subdata_ptr == (char *)win_mem + 0xC000 );

        /* 2h. glBindBuffersRange: integer offsets & sizes NOT shifted by B! */
        reset_rec();
        GLuint *bbr_bufs = (GLuint *)((char *)win_mem + 0xC400);
        PTR32 *bbr_offs = (PTR32 *)((char *)win_mem + 0xC420);
        PTR32 *bbr_sizes = (PTR32 *)((char *)win_mem + 0xC440);
        bbr_bufs[0] = 42; bbr_bufs[1] = 43;
        bbr_offs[0] = 0x100u; bbr_offs[1] = 0x200u;
        bbr_sizes[0] = 0x40u; bbr_sizes[1] = 0x80u;
        struct { PTR32 teb; GLenum target; GLuint first; GLsizei count; PTR32 buffers; PTR32 offsets; PTR32 sizes; } bbr = {
            teb32, GL_UNIFORM_BUFFER, 0, 2, WIN_GUEST_OFF + 0xC400u, WIN_GUEST_OFF + 0xC420u, WIN_GUEST_OFF + 0xC440u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glBindBuffersRange]( &bbr ) == STATUS_SUCCESS );
        CHECK( g_rec.bind_bufs_range_calls == 1 && g_rec.bind_bufs_first_buf == 42 );
        CHECK( g_rec.bind_bufs_offsets[0] == 0x100 && g_rec.bind_bufs_offsets[1] == 0x200 );
        CHECK( g_rec.bind_bufs_sizes[0] == 0x40 && g_rec.bind_bufs_sizes[1] == 0x80 );

        /* 2i. glShaderSource: array of 32-bit string pointers decoded cleanly */
        reset_rec();
        strcpy( (char *)win_mem + 0xC500, "void main(){" );
        strcpy( (char *)win_mem + 0xC540, "}" );
        PTR32 *ss_ptrs = (PTR32 *)((char *)win_mem + 0xC580);
        ss_ptrs[0] = WIN_GUEST_OFF + 0xC500u;
        ss_ptrs[1] = WIN_GUEST_OFF + 0xC540u;
        struct { PTR32 teb; GLuint shader; GLsizei count; PTR32 string; PTR32 length; } ss = {
            teb32, 1, 2, WIN_GUEST_OFF + 0xC580u, 0
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glShaderSource]( &ss ) == STATUS_SUCCESS );
        CHECK( g_rec.shader_src_calls == 1 && strcmp( g_rec.shader_src_buf, "void main(){}" ) == 0 );

        /* 2j. glGetString: return_wow64_string header + full destination span */
        struct opengl_wow64_str *wstr = (struct opengl_wow64_str *)((char *)win_mem + 0xC600);
        wstr->len = 4; /* too small */
        struct { PTR32 teb; GLenum name; PTR32 ret; } gs = {
            teb32, GL_VENDOR, WIN_GUEST_OFF + 0xC600u + (PTR32)offsetof(struct opengl_wow64_str, ptr)
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glGetString]( &gs ) == STATUS_BUFFER_TOO_SMALL );
        CHECK( wstr->len == strlen("UmeshuGuestGL") + 1 );
        wstr->len = 64;
        CHECK( __wine_unix_call_wow64_funcs[unix_glGetString]( &gs ) == STATUS_SUCCESS );
        CHECK( strcmp( (const char *)wstr->ptr, "UmeshuGuestGL" ) == 0 );

        /* 2k. glDebugMessageCallback: raw guest callback & userParam (NO + B leak!) */
        reset_rec();
        struct { PTR32 teb; PTR32 callback; PTR32 userParam; } dmc = { teb32, 0x00401234u, 0x0050ABCDu };
        CHECK( __wine_unix_call_wow64_funcs[unix_glDebugMessageCallback]( &dmc ) == STATUS_SUCCESS );
        CHECK( g_rec.debug_cb_calls == 1 );
        CHECK( cctx->debug_callback == 0x00401234ULL && cctx->debug_user == 0x0050ABCDULL );

        /* 2l. glFenceSync / glDeleteSync */
        reset_rec();
        PTR32 sync_guest = WIN_GUEST_OFF + 0xC700u;
        struct __GLsync *sync_host = (struct __GLsync *)((char *)win_mem + 0xC700);
        sync_host->unix_handle = 0;
        struct { PTR32 teb; GLenum condition; GLbitfield flags; PTR32 ret; } fs = {
            teb32, GL_SYNC_GPU_COMMANDS_COMPLETE, 0, sync_guest
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glFenceSync]( &fs ) == STATUS_SUCCESS );
        CHECK( fs.ret == sync_guest && sync_host->unix_handle == 0xFEEDFACE1234ULL );
        struct { PTR32 teb; PTR32 sync; } ds = { teb32, sync_guest };
        CHECK( __wine_unix_call_wow64_funcs[unix_glDeleteSync]( &ds ) == STATUS_SUCCESS );
        CHECK( g_rec.delete_sync_calls == 1 && g_rec.deleted_sync == (GLsync)(uintptr_t)0xFEEDFACE1234ULL );

        /* 2m. wow64_map_buffer FULL-SPAN reverse encoding & bounce buffer tests! */
        /* Case A: in-window driver mapping -> direct reverse-encoded guest32 ptr */
        reset_rec();
        g_array_buf_binding = 21;
        g_buf_size = 64;
        g_buf_map_len = 64;
        g_rec.next_map_ptr = (char *)win_mem + 0x20000;
        struct { PTR32 teb; GLenum target; GLenum access; PTR32 ret; } mb_a = { teb32, GL_ARRAY_BUFFER, GL_READ_WRITE, 0 };
        CHECK( __wine_unix_call_wow64_funcs[unix_glMapBuffer]( &mb_a ) == STATUS_SUCCESS );
        CHECK( mb_a.ret == WIN_GUEST_OFF + 0x20000u );

        PTR32 *mapped_q = (PTR32 *)((char *)win_mem + 0xC800);
        struct { PTR32 teb; GLenum target; GLenum pname; PTR32 params; } gbp = {
            teb32, GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER, WIN_GUEST_OFF + 0xC800u
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glGetBufferPointerv]( &gbp ) == STATUS_SUCCESS );
        CHECK( *mapped_q == WIN_GUEST_OFF + 0x20000u );

        struct { PTR32 teb; GLenum target; GLboolean ret; } ub_a = { teb32, GL_ARRAY_BUFFER, 0 };
        CHECK( __wine_unix_call_wow64_funcs[unix_glUnmapBuffer]( &ub_a ) == STATUS_SUCCESS );
        CHECK( ub_a.ret == GL_TRUE && g_rec.unmap_buf_calls == 1 );

        /* Case B: driver mapping starts inside window (guest_end - 16) with length=32 (TAIL OVERFLOW!) */
        reset_rec();
        g_array_buf_binding = 22;
        g_buf_size = 32;
        g_buf_map_len = 32;
        g_rec.next_map_ptr = (char *)win_tail + 0xFFF0; /* WINDOW_BASE + 0xFFFFFFF0 */
        /* Persistent MUST be rejected without truncating! */
        struct { PTR32 teb; GLenum target; PTR32 offset; PTR32 length; GLbitfield access; PTR32 ret; } mbr_p = {
            teb32, GL_ARRAY_BUFFER, 0, 32, GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT, 0xDEADBEEFu
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glMapBufferRange]( &mbr_p ) == STATUS_SUCCESS );
        CHECK( mbr_p.ret == 0u && g_rec.unmap_buf_calls == 1 ); /* immediately unmapped & rejected! */

        /* Case C: out-of-window host mapping -> non-persistent bounces inside window with readback + writeback! */
        reset_rec();
        g_vm_ex_calls = 0;
        g_array_buf_binding = 23;
        g_buf_size = 64;
        g_buf_map_len = 64;
        memset( outside_mem, 0, 64 );
        memcpy( outside_mem, "HOST_INITIAL_DATA", 18 );
        g_rec.next_map_ptr = outside_mem;
        struct { PTR32 teb; GLenum target; PTR32 offset; PTR32 length; GLbitfield access; PTR32 ret; } mbr_o = {
            teb32, GL_ARRAY_BUFFER, 0, 64, GL_MAP_READ_BIT | GL_MAP_WRITE_BIT, 0
        };
        CHECK( __wine_unix_call_wow64_funcs[unix_glMapBufferRange]( &mbr_o ) == STATUS_SUCCESS );
        CHECK( mbr_o.ret != 0u && g_vm_ex_calls >= 1 );
        char *guest_bounce_host = (char *)(uintptr_t)(WINDOW_BASE + (uint64_t)mbr_o.ret);
        CHECK( memcmp( guest_bounce_host, "HOST_INITIAL_DATA", 18 ) == 0 );
        /* glGetBufferPointerv returns the exact bounce guest32 address */
        *mapped_q = 0;
        CHECK( __wine_unix_call_wow64_funcs[unix_glGetBufferPointerv]( &gbp ) == STATUS_SUCCESS );
        CHECK( *mapped_q == mbr_o.ret );
        /* Guest mutates bounce buffer, unmap writes it back to outside_mem! */
        memcpy( guest_bounce_host, "GUEST_WRITTEN_OK!", 18 );
        struct { PTR32 teb; GLenum target; GLboolean ret; } ub_o = { teb32, GL_ARRAY_BUFFER, 0 };
        CHECK( __wine_unix_call_wow64_funcs[unix_glUnmapBuffer]( &ub_o ) == STATUS_SUCCESS );
        CHECK( ub_o.ret == GL_TRUE && memcmp( outside_mem, "GUEST_WRITTEN_OK!", 18 ) == 0 );

        /* Case D: out-of-window host mapping + GL_MAP_PERSISTENT_BIT -> explicitly rejected! */
        reset_rec();
        g_array_buf_binding = 24;
        g_rec.next_map_ptr = outside_mem;
        mbr_p.ret = 0xDEADBEEFu;
        CHECK( __wine_unix_call_wow64_funcs[unix_glMapBufferRange]( &mbr_p ) == STATUS_SUCCESS );
        CHECK( mbr_p.ret == 0u && g_rec.unmap_buf_calls == 1 );

        /* Case E: stale generation on active bounce mapping -> refuses without writeback or leaking */
        reset_rec();
        g_array_buf_binding = 25;
        memcpy( outside_mem, "BEFORE_STALE_TEST", 18 );
        g_rec.next_map_ptr = outside_mem;
        mbr_o.ret = 0;
        CHECK( __wine_unix_call_wow64_funcs[unix_glMapBufferRange]( &mbr_o ) == STATUS_SUCCESS );
        CHECK( mbr_o.ret != 0u );
        memcpy( (char *)(uintptr_t)(WINDOW_BASE + (uint64_t)mbr_o.ret), "STALE_CORRUPTION!", 18 );
        set_window_layout( 2 ); /* bump generation! */
        *mapped_q = 0xCAFEBABEu;
        CHECK( __wine_unix_call_wow64_funcs[unix_glGetBufferPointerv]( &gbp ) == STATUS_SUCCESS );
        CHECK( *mapped_q == 0u ); /* stale -> 0! */
        CHECK( __wine_unix_call_wow64_funcs[unix_glUnmapBuffer]( &ub_o ) == STATUS_SUCCESS );
        CHECK( memcmp( outside_mem, "BEFORE_STALE_TEST", 18 ) == 0 ); /* NO stale writeback! */

        /* 2n. Unadapted entries in window mode -> STATUS_NOT_SUPPORTED without calling driver! */
        reset_rec();
        struct { PTR32 teb; PTR32 a; PTR32 b; } vdp2 = { teb32, 0x1000, 0x2000 };
        CHECK( __wine_unix_call_wow64_funcs[unix_glVDPAUInitNV]( &vdp2 ) == STATUS_NOT_SUPPORTED );
        struct { PTR32 teb; PTR32 ctx; PTR32 ev; GLbitfield flags; PTR32 ret; } cl = { teb32, 0, 0, 0, 0 };
        CHECK( __wine_unix_call_wow64_funcs[unix_glCreateSyncFromCLeventARB]( &cl ) == STATUS_NOT_SUPPORTED );
        struct { PTR32 teb; GLenum target; PTR32 img; PTR32 attr; } egl = { teb32, GL_TEXTURE_2D, 0, 0 };
        CHECK( __wine_unix_call_wow64_funcs[unix_glEGLImageTargetTexStorageEXT]( &egl ) == STATUS_NOT_SUPPORTED );
        struct { PTR32 teb; PTR32 ptr; } wfnv = { teb32, 0x1000 };
        CHECK( __wine_unix_call_wow64_funcs[unix_wglFreeMemoryNV]( &wfnv ) == STATUS_NOT_SUPPORTED );
        CHECK( g_rec.vdpau_calls == 0 && g_rec.cl_sync_calls == 0 && g_rec.egl_img_calls == 0 && g_rec.wgl_free_nv_calls == 0 );

        /* 2o. ABI / invalid layout rejection */
        g_layout_status = STATUS_REVISION_MISMATCH;
        CHECK( __wine_unix_call_wow64_funcs[unix_glVertexPointer]( &vp_unbound ) == STATUS_REVISION_MISMATCH );
        g_layout_status = STATUS_SUCCESS;
        g_layout.guest_bits = 64;
        CHECK( __wine_unix_call_wow64_funcs[unix_glVertexPointer]( &vp_unbound ) == STATUS_INVALID_PARAMETER );
    }
    printf( "[opengl32] window mode + VBO + map_buffer + unadapted + ABI tests PASSED\n" );
    return 0;
}
