#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <assert.h>
#include <dispatch/dispatch.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "region.h"
#include <unistd.h>

#define WINEMETAL_API
#include "winemetal_thunks.h"
#include "airconv_thunks.h"
#include "umeshu_wsi.h"
#include "umeshu_guest.h"

typedef int NTSTATUS;
#define STATUS_SUCCESS 0
#define STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004)
#define STATUS_ACCESS_VIOLATION ((NTSTATUS)0xC0000005)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define STATUS_REVISION_MISMATCH ((NTSTATUS)0xC0000059)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BB)

typedef NTSTATUS (*wow64_fn_t)(void *);
extern const void *__wine_unix_call_wow64_funcs[];
extern void dxmt_umeshu_wsi_set_callbacks(const struct DxmtUmeshuWsiCallbacks *cb);

/* ==================== Controllable layout provider ==================== */

static umeshu_guest_layout_v1 g_layout;
static NTSTATUS g_layout_status = STATUS_SUCCESS;

__attribute__((visibility("default")))
NTSTATUS __wine_umeshu_guest_layout(umeshu_guest_layout_v1 *out, unsigned int size, unsigned int version) {
  if (!out || size != sizeof(*out))
    return STATUS_INFO_LENGTH_MISMATCH;
  if (version != UMESHU_GUEST_ABI_VERSION)
    return STATUS_REVISION_MISMATCH;
  if (g_layout_status != STATUS_SUCCESS)
    return g_layout_status;
  *out = g_layout;
  return STATUS_SUCCESS;
}

static uint32_t host_page_sz(void) {
  long ps = sysconf(_SC_PAGESIZE);
  return (ps >= 4096 && ps <= 65536 && (ps & (ps - 1)) == 0) ? (uint32_t)ps : 4096u;
}

static uint64_t WINDOW_BASE;
static const uint64_t SHARED_DATA_RELOC = UINT64_C(0x2800000000);

static void set_identity_layout(void) {
  memset(&g_layout, 0, sizeof(g_layout));
  g_layout.abi_version = UMESHU_GUEST_ABI_VERSION;
  g_layout.struct_size = sizeof(g_layout);
  g_layout.instance_id = 0x505;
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

static void set_window_layout(uint64_t generation) {
  memset(&g_layout, 0, sizeof(g_layout));
  g_layout.abi_version = UMESHU_GUEST_ABI_VERSION;
  g_layout.struct_size = sizeof(g_layout);
  g_layout.instance_id = 0x606;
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

/* ==================== Stubs for host-present / NtSetEvent / SM50 / DXSO ==================== */

int umeshu_dxmt_host_present_enabled(void) { return 0; }
int umeshu_dxmt_is_host_layer(void *p) { (void)p; return 0; }
int umeshu_dxmt_is_host_drawable(void *p) { (void)p; return 0; }
void *umeshu_dxmt_host_layer_create(uint64_t h, void *d, uint32_t w, uint32_t hh) { (void)h;(void)d;(void)w;(void)hh; return NULL; }
void umeshu_dxmt_host_layer_destroy(void *l) { (void)l; }
int umeshu_dxmt_host_layer_resize(void *l, uint32_t w, uint32_t h) { (void)l;(void)w;(void)h; return 0; }
void umeshu_dxmt_host_layer_set_props(void *l, const void *p) { (void)l;(void)p; }
void umeshu_dxmt_host_layer_get_props(void *l, void *p) { (void)l;(void)p; }
int umeshu_dxmt_host_layer_set_colorspace(void *l, uint64_t cs) { (void)l;(void)cs; return 0; }
void umeshu_dxmt_host_layer_get_edr(void *l, void *e) { (void)l;(void)e; }
void umeshu_dxmt_host_layer_query_display_setting(void *l, uint64_t *v, uint64_t *cs, void *h, void *e) { (void)l;(void)v;(void)cs;(void)h;(void)e; }
void *umeshu_dxmt_host_layer_next_drawable(void *l) { (void)l; return NULL; }
void *umeshu_dxmt_host_drawable_texture(void *d) { (void)d; return NULL; }
void umeshu_dxmt_host_present_drawable(void *c, void *d, double t) { (void)c;(void)d;(void)t; }

NTSTATUS NtSetEvent(void *handle, void *prev_state) { (void)handle; (void)prev_state; return STATUS_SUCCESS; }

static struct {
  int sm50_init_calls;
  const void *sm50_bc_ptr;
  size_t sm50_bc_size;
  int sm50_compile_calls;
  char sm50_func_name[64];
  const void *sm50_ia_elems;
  uint32_t sm50_ia_count;
  const void *sm50_rs_bc;
  size_t sm50_rs_len;
  int sm50_destroy_bc_calls;
  int dxso_init_calls;
  const void *dxso_bc_ptr;
  int dxso_compile_calls;
  char dxso_func_name[64];
  const void *dxso_ia_elems;
  uint32_t dxso_ffp_kind;
  int dxso_destroy_bc_calls;
  uint64_t wsi_last_hwnd;
} g_air_rec;

static const char kMockSm50Bitcode[] = "MOCK_AIR_SM50_BITCODE_PAYLOAD!";
static const char kMockDxsoBitcode[] = "MOCK_AIR_DXSO_BITCODE_PAYLOAD!";

AIRCONV_API int SM50Initialize(const void *pBytecode, size_t BytecodeSize, sm50_shader_t *ppShader,
                               struct MTL_SHADER_REFLECTION *pRefl, sm50_error_t *ppError) {
  g_air_rec.sm50_init_calls++;
  g_air_rec.sm50_bc_ptr = pBytecode;
  g_air_rec.sm50_bc_size = BytecodeSize;
  if (ppShader) *ppShader = (sm50_shader_t)(uintptr_t)0xA1A10001ULL;
  if (pRefl) { memset(pRefl, 0, sizeof(*pRefl)); pRefl->NumConstantBuffers = 2; }
  if (ppError) *ppError = NULL;
  return 0;
}
AIRCONV_API void SM50Destroy(sm50_shader_t pShader) { (void)pShader; }
AIRCONV_API int SM50Compile(sm50_shader_t pShader, struct SM50_SHADER_COMPILATION_ARGUMENT_DATA *pArgs,
                            const char *FunctionName, sm50_bitcode_t *ppBitcode, sm50_error_t *ppError) {
  (void)pShader;
  g_air_rec.sm50_compile_calls++;
  snprintf(g_air_rec.sm50_func_name, sizeof(g_air_rec.sm50_func_name), "%s", FunctionName ? FunctionName : "");
  for (struct SM50_SHADER_COMPILATION_ARGUMENT_DATA *cur = pArgs; cur; cur = cur->next) {
    if (cur->type == SM50_SHADER_IA_INPUT_LAYOUT) {
      struct SM50_SHADER_IA_INPUT_LAYOUT_DATA *ia = (void *)cur;
      g_air_rec.sm50_ia_elems = ia->elements;
      g_air_rec.sm50_ia_count = ia->num_elements;
    } else if (cur->type == SM50_SHADER_ROOT_SIGNATURE) {
      struct SM50_SHADER_ROOT_SIGNATURE_DATA *rs = (void *)cur;
      g_air_rec.sm50_rs_bc = rs->bytecode;
      g_air_rec.sm50_rs_len = rs->bytecode_length;
    }
  }
  if (ppBitcode) *ppBitcode = (sm50_bitcode_t)(uintptr_t)0xB1B10001ULL;
  if (ppError) *ppError = NULL;
  return 0;
}
AIRCONV_API void SM50GetCompiledBitcode(sm50_bitcode_t pBitcode, struct SM50_COMPILED_BITCODE *pData) {
  (void)pBitcode;
  pData->Data = (sm50_ptr64_t)kMockSm50Bitcode;
  pData->Size = sizeof(kMockSm50Bitcode);
}
AIRCONV_API void SM50DestroyBitcode(sm50_bitcode_t pBitcode) { (void)pBitcode; g_air_rec.sm50_destroy_bc_calls++; }
AIRCONV_API size_t SM50GetErrorMessage(sm50_error_t pError, char *pBuffer, size_t BufferSize) {
  (void)pError;
  const char *msg = "mock_err";
  size_t len = strlen(msg);
  if (pBuffer && BufferSize) {
    size_t n = len < BufferSize - 1 ? len : BufferSize - 1;
    memcpy(pBuffer, msg, n);
    pBuffer[n] = '\0';
  }
  return len;
}
AIRCONV_API void SM50FreeError(sm50_error_t pError) { (void)pError; }
AIRCONV_API int SM50CompileTessellationPipelineHull(sm50_shader_t v, sm50_shader_t h,
    struct SM50_SHADER_COMPILATION_ARGUMENT_DATA *a, const char *f, sm50_bitcode_t *b, sm50_error_t *e) {
  (void)v;(void)h;(void)a;(void)f;(void)b;(void)e; return 0;
}
AIRCONV_API int SM50CompileTessellationPipelineDomain(sm50_shader_t h, sm50_shader_t d,
    struct SM50_SHADER_COMPILATION_ARGUMENT_DATA *a, const char *f, sm50_bitcode_t *b, sm50_error_t *e) {
  (void)h;(void)d;(void)a;(void)f;(void)b;(void)e; return 0;
}
AIRCONV_API int SM50CompileGeometryPipelineVertex(sm50_shader_t v, sm50_shader_t g,
    struct SM50_SHADER_COMPILATION_ARGUMENT_DATA *a, const char *f, sm50_bitcode_t *b, sm50_error_t *e) {
  (void)v;(void)g;(void)a;(void)f;(void)b;(void)e; return 0;
}
AIRCONV_API int SM50CompileGeometryPipelineGeometry(sm50_shader_t v, sm50_shader_t g,
    struct SM50_SHADER_COMPILATION_ARGUMENT_DATA *a, const char *f, sm50_bitcode_t *b, sm50_error_t *e) {
  (void)v;(void)g;(void)a;(void)f;(void)b;(void)e; return 0;
}
AIRCONV_API void SM50GetArgumentsInfo(sm50_shader_t s, struct MTL_SM50_SHADER_ARGUMENT *cb,
                                      struct MTL_SM50_SHADER_ARGUMENT *a) {
  (void)s;
  if (cb) cb[0].SM50BindingSlot = 7;
  if (a) a[0].SM50BindingSlot = 9;
}
AIRCONV_API int DXSOInitialize(const void *pBytecode, size_t BytecodeSize, dxso_shader_t *ppShader) {
  (void)BytecodeSize;
  g_air_rec.dxso_init_calls++;
  g_air_rec.dxso_bc_ptr = pBytecode;
  if (ppShader) *ppShader = (dxso_shader_t)(uintptr_t)0xD1D10001ULL;
  return 0;
}
AIRCONV_API void DXSODestroy(dxso_shader_t pShader) { (void)pShader; }
AIRCONV_API int DXSOCompile(dxso_shader_t pShader, struct DXSO_SHADER_COMPILATION_ARGUMENT_DATA *pArgs,
                            const char *FunctionName, dxso_bitcode_t *ppBitcode) {
  (void)pShader;
  g_air_rec.dxso_compile_calls++;
  snprintf(g_air_rec.dxso_func_name, sizeof(g_air_rec.dxso_func_name), "%s", FunctionName ? FunctionName : "");
  for (struct DXSO_SHADER_COMPILATION_ARGUMENT_DATA *cur = pArgs; cur; cur = cur->next) {
    if (cur->type == DXSO_SHADER_IA_INPUT_LAYOUT) {
      struct DXSO_SHADER_IA_INPUT_LAYOUT_DATA *ia = (void *)cur;
      g_air_rec.dxso_ia_elems = ia->elements;
    } else if (cur->type == DXSO_SHADER_FFP_KEY) {
      struct DXSO_SHADER_FFP_KEY_DATA *ffp = (void *)cur;
      g_air_rec.dxso_ffp_kind = ffp->kind;
    }
  }
  if (ppBitcode) *ppBitcode = (dxso_bitcode_t)(uintptr_t)0xE1E10001ULL;
  return 0;
}
AIRCONV_API void DXSOGetCompiledBitcode(dxso_bitcode_t pBitcode, struct SM50_COMPILED_BITCODE *pData) {
  (void)pBitcode;
  pData->Data = (sm50_ptr64_t)kMockDxsoBitcode;
  pData->Size = sizeof(kMockDxsoBitcode);
}
AIRCONV_API void DXSODestroyBitcode(dxso_bitcode_t pBitcode) { (void)pBitcode; g_air_rec.dxso_destroy_bc_calls++; }

static void mock_wsi_get_window_size(uint64_t hwnd, uint32_t *w, uint32_t *h) {
  g_air_rec.wsi_last_hwnd = hwnd;
  *w = 1280;
  *h = 720;
}

/* ==================== Lightweight Objective-C Metal mocks ==================== */

@interface MockMTLBuffer : NSObject {
@public
  void *_contents;
  MTLStorageMode _storageMode;
  uint64_t _gpuAddress;
  NSUInteger _length;
}
- (void *)contents;
- (MTLStorageMode)storageMode;
- (uint64_t)gpuAddress;
- (void)didModifyRange:(NSRange)range;
@end

@implementation MockMTLBuffer
- (void *)contents { return _contents; }
- (MTLStorageMode)storageMode { return _storageMode; }
- (uint64_t)gpuAddress { return _gpuAddress; }
- (void)didModifyRange:(NSRange)range { (void)range; }
@end

@interface MockMTLDevice : NSObject {
@public
  void *lastNoCopyPtr;
  NSUInteger lastNoCopyLen;
  MockMTLBuffer *nextAllocBuffer;
  NSUInteger lastBinaryArchiveCount;
  id lastBinaryArchive0;
  NSString *lastSourceStr;
}
@end

@implementation MockMTLDevice
- (id)newBufferWithBytesNoCopy:(void *)pointer length:(NSUInteger)length
                       options:(MTLResourceOptions)options deallocator:(void (^)(void *, NSUInteger))deallocator {
  (void)options; (void)deallocator;
  lastNoCopyPtr = pointer;
  lastNoCopyLen = length;
  MockMTLBuffer *b = [[MockMTLBuffer alloc] init];
  b->_contents = pointer;
  b->_storageMode = MTLStorageModeShared;
  b->_gpuAddress = 0x10000000ULL;
  b->_length = length;
  return b;
}
- (id)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
  (void)length; (void)options;
  return [nextAllocBuffer retain];
}
- (id)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc options:(MTLPipelineOption)opt
                                reflection:(void *)refl error:(NSError **)err {
  (void)opt; (void)refl;
  if (err) *err = nil;
  lastBinaryArchiveCount = desc.binaryArchives.count;
  lastBinaryArchive0 = desc.binaryArchives.count ? desc.binaryArchives[0] : nil;
  return [[NSObject alloc] init];
}
- (id)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)desc options:(MTLPipelineOption)opt
                                 reflection:(void *)refl error:(NSError **)err {
  (void)opt; (void)refl;
  if (err) *err = nil;
  lastBinaryArchiveCount = desc.binaryArchives.count;
  lastBinaryArchive0 = desc.binaryArchives.count ? desc.binaryArchives[0] : nil;
  return [[NSObject alloc] init];
}
- (id)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options error:(NSError **)error {
  (void)options;
  if (error) *error = nil;
  lastSourceStr = [source copy];
  return [[NSObject alloc] init];
}
@end

@interface MockMTLHeap : NSObject {
@public
  MockMTLBuffer *nextAllocBuffer;
  MTLStorageMode _storageMode;
}
@end

@implementation MockMTLHeap
- (MTLStorageMode)storageMode { return _storageMode; }
- (id)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
  (void)length; (void)options;
  return [nextAllocBuffer retain];
}
- (id)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(NSUInteger)offset {
  (void)length; (void)options; (void)offset;
  return [nextAllocBuffer retain];
}
@end

@interface MockMTLLibrary : NSObject {
@public
  NSString *lastFuncName;
  int constFuncCalls;
}
@end

@implementation MockMTLLibrary
- (id)newFunctionWithName:(NSString *)name {
  lastFuncName = [name copy];
  return [[NSObject alloc] init];
}
- (id)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values error:(NSError **)error {
  (void)values;
  if (error) *error = nil;
  lastFuncName = [name copy];
  constFuncCalls++;
  return [[NSObject alloc] init];
}
@end

@interface MockMTLTexture : NSObject {
@public
  const void *lastReplacePtr;
  void *lastGetBytesPtr;
  uint8_t backing[64];
}
@end

@implementation MockMTLTexture
- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice
            withBytes:(const void *)pixelBytes bytesPerRow:(NSUInteger)bytesPerRow bytesPerImage:(NSUInteger)bytesPerImage {
  (void)region;(void)level;(void)slice;(void)bytesPerImage;
  lastReplacePtr = pixelBytes;
  if (pixelBytes && bytesPerRow <= sizeof(backing)) memcpy(backing, pixelBytes, bytesPerRow);
}
- (void)getBytes:(void *)pixelBytes bytesPerRow:(NSUInteger)bytesPerRow bytesPerImage:(NSUInteger)bytesPerImage
      fromRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice {
  (void)bytesPerImage;(void)region;(void)level;(void)slice;
  lastGetBytesPtr = pixelBytes;
  if (pixelBytes && bytesPerRow <= sizeof(backing)) memcpy(pixelBytes, backing, bytesPerRow);
}
@end

@interface MockMTLBlitEncoder : NSObject {
@public
  int fillCalls;
  uint8_t lastFillVal;
}
@end

@implementation MockMTLBlitEncoder
- (void)fillBuffer:(id)buf range:(NSRange)range value:(uint8_t)value {
  (void)buf; (void)range;
  fillCalls++;
  lastFillVal = value;
}
@end

@interface MockMTLComputeEncoder : NSObject {
@public
  int dispatchCalls;
  MTLSize lastTgSize;
  const void *lastSetBytesPtr;
  NSUInteger lastSetBytesLen;
  uint32_t lastSetBytesWord;
}
@end

@implementation MockMTLComputeEncoder
- (void)setComputePipelineState:(id)pso { (void)pso; }
- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
  (void)index;
  lastSetBytesPtr = bytes;
  lastSetBytesLen = length;
  if (bytes && length >= 4) memcpy(&lastSetBytesWord, bytes, 4);
}
- (void)dispatchThreadgroups:(MTLSize)grid threadsPerThreadgroup:(MTLSize)tg {
  (void)grid;
  dispatchCalls++;
  lastTgSize = tg;
}
@end

@interface MockMTLRenderEncoder : NSObject {
@public
  const void *lastFragBytesPtr;
  uint32_t lastFragWord;
  double lastVpWidth;
  NSUInteger lastScissorWidth;
  int drawCalls;
}
@end

@implementation MockMTLRenderEncoder
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
  (void)index;
  lastFragBytesPtr = bytes;
  if (bytes && length >= 4) memcpy(&lastFragWord, bytes, 4);
}
- (void)setViewports:(const MTLViewport *)vps count:(NSUInteger)count {
  if (vps && count > 0) lastVpWidth = vps[0].width;
}
- (void)setScissorRects:(const MTLScissorRect *)rects count:(NSUInteger)count {
  if (rects && count > 0) lastScissorWidth = rects[0].width;
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)c
         instanceCount:(NSUInteger)ic baseInstance:(NSUInteger)bi {
  (void)t;(void)s;(void)c;(void)ic;(void)bi;
  drawCalls++;
}
@end

@interface MockMTLResidencySet : NSObject {
@public
  NSUInteger lastAddCount;
  id lastAdd0;
}
@end

@implementation MockMTLResidencySet
- (void)addAllocations:(const id *)allocs count:(NSUInteger)count {
  lastAddCount = count;
  lastAdd0 = (allocs && count) ? allocs[0] : nil;
}
@end

#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)
#define CALL_WOW64(slot, arg) (((wow64_fn_t)__wine_unix_call_wow64_funcs[(slot)])(arg))

int main(void) {
  @autoreleasepool {
    const uint32_t LOW_OFF = 0x10000000u;
    const uint32_t WIN_OFF = 0x00100000u;
    WINDOW_BASE = reserve_test_window();
    void *low_mem = map_test_region((void *)(uintptr_t)LOW_OFF, 0x200000);
    void *win_mem = map_test_region((void *)(uintptr_t)(WINDOW_BASE + WIN_OFF), 0x200000);
    void *win_tail = map_test_region((void *)(uintptr_t)(WINDOW_BASE + 0xFFFF0000u), 0x10000);
    void *outside_mem = map_test_region(NULL, 0x10000);
    CHECK(win_mem != MAP_FAILED && win_tail != MAP_FAILED && outside_mem != MAP_FAILED);

    /* ==================== 1. IDENTITY MODE ==================== */
    set_identity_layout();
    if (low_mem != MAP_FAILED)
    {
      strcpy((char *)low_mem + 0x1000, "IdentityString");
      struct unixcall_nsstring_string sp = { .buffer_ptr = { (void *)(uintptr_t)(LOW_OFF + 0x1000u) },
                                             .encoding = WMTUTF8StringEncoding, .ret = 0 };
      CHECK(CALL_WOW64(60, &sp) == STATUS_SUCCESS && sp.ret != 0);
      struct unixcall_nsstring_getcstring gcp = { .str = sp.ret, .buffer_ptr = LOW_OFF + 0x1100u,
                                                  .max_length = 64, .encoding = WMTUTF8StringEncoding, .ret = 0 };
      CHECK(CALL_WOW64(8, &gcp) == STATUS_SUCCESS && gcp.ret == 1);
      CHECK(strcmp((char *)low_mem + 0x1100, "IdentityString") == 0);
    }
    puts(low_mem == MAP_FAILED ? "[winemetal] SKIP low identity mapping (unavailable)" : "[winemetal] identity mode tests PASSED");

    /* ==================== 2. WINDOW MODE ==================== */
    set_window_layout(1);
    {
      /* 2a. NSString_string (UTF-8 + UTF-16LE) & NSString_getCString */
      strcpy((char *)win_mem + 0x1000, "WindowMetalUTF8");
      struct unixcall_nsstring_string sp = { .buffer_ptr = { (void *)(uintptr_t)(WIN_OFF + 0x1000u) },
                                             .encoding = WMTUTF8StringEncoding, .ret = 0 };
      CHECK(CALL_WOW64(60, &sp) == STATUS_SUCCESS && sp.ret != 0);
      CHECK(sp.buffer_ptr.ptr == (void *)(uintptr_t)(WIN_OFF + 0x1000u)); /* PE struct NOT mutated! */

      struct unixcall_nsstring_getcstring gcp = { .str = sp.ret, .buffer_ptr = WIN_OFF + 0x1100u,
                                                  .max_length = 64, .encoding = WMTUTF8StringEncoding, .ret = 0 };
      CHECK(CALL_WOW64(8, &gcp) == STATUS_SUCCESS && gcp.ret == 1);
      CHECK(gcp.buffer_ptr == WIN_OFF + 0x1100u); /* PE struct NOT mutated! */
      CHECK(strcmp((char *)win_mem + 0x1100, "WindowMetalUTF8") == 0);

      /* UTF-16LE string */
      uint16_t *u16 = (uint16_t *)((char *)win_mem + 0x1200);
      u16[0] = 'H'; u16[1] = 'i'; u16[2] = 0;
      struct unixcall_nsstring_string sp16 = { .buffer_ptr = { (void *)(uintptr_t)(WIN_OFF + 0x1200u) },
                                               .encoding = WMTUTF16LittleEndianStringEncoding, .ret = 0 };
      CHECK(CALL_WOW64(61, &sp16) == STATUS_SUCCESS && sp16.ret != 0);
      CHECK([(NSString *)sp16.ret isEqualToString:@"Hi"]);
      [(NSString *)sp16.ret release];

      /* Unaligned UTF-32BE and an unterminated, truncated final code unit. */
      const unsigned char be[] = {0,0,0,'H', 0,0,0,'i', 0,0,0,0};
      memcpy((char *)win_mem + 0x1301, be, sizeof(be));
      struct unixcall_nsstring_string sp32 = { .buffer_ptr = { (void *)(uintptr_t)(WIN_OFF + 0x1301u) },
                                               .encoding = WMTUTF32BigEndianStringEncoding, .ret = 0 };
      CHECK(CALL_WOW64(60, &sp32) == STATUS_SUCCESS && [(NSString *)sp32.ret isEqualToString:@"Hi"]);
      memcpy((char *)win_tail + 0xfff9, be, 7);
      sp32.buffer_ptr.ptr = (void *)(uintptr_t)0xfffffff9u;
      CHECK(CALL_WOW64(60, &sp32) == STATUS_ACCESS_VIOLATION && !sp32.ret);

      /* Out-of-range getCString rejected */
      gcp.buffer_ptr = 0xFFFFFFF0u;
      gcp.max_length = 64;
      CHECK(CALL_WOW64(8, &gcp) == STATUS_ACCESS_VIOLATION);

      /* 2b. MTLDevice_newBuffer & MTLHeap_newBuffer (placed + in-window + tail-crossing + out-of-window) */
      MockMTLDevice *dev = [[MockMTLDevice alloc] init];
      struct WMTBufferInfo *bi = (struct WMTBufferInfo *)((char *)win_mem + 0x2000);
      memset(bi, 0, sizeof(*bi));
      bi->length = 256;
      bi->options = WMTResourceStorageModeShared;
      bi->memory.ptr = (void *)(uintptr_t)(WIN_OFF + 0x2400u);
      struct unixcall_mtldevice_newbuffer nb = { .device = (obj_handle_t)dev,
                                                 .info = { (void *)(uintptr_t)(WIN_OFF + 0x2000u) }, .ret = 0 };
      CHECK(CALL_WOW64(18, &nb) == STATUS_SUCCESS && nb.ret != 0);
      CHECK(dev->lastNoCopyPtr == (char *)win_mem + 0x2400 && dev->lastNoCopyLen == 256);
      CHECK(bi->memory.ptr == (void *)(uintptr_t)(WIN_OFF + 0x2400u)); /* guest32 ptr preserved! */
      [(id)nb.ret release];

      /* Metal-allocated inside window -> reverse-encoded guest32 */
      MockMTLBuffer *inWinBuf = [[MockMTLBuffer alloc] init];
      inWinBuf->_contents = (char *)win_mem + 0x3000;
      inWinBuf->_storageMode = MTLStorageModeShared;
      inWinBuf->_gpuAddress = 0x20000000ULL;
      dev->nextAllocBuffer = inWinBuf;
      bi->length = 128;
      bi->memory.ptr = NULL;
      CHECK(CALL_WOW64(18, &nb) == STATUS_SUCCESS && nb.ret != 0);
      CHECK(bi->memory.ptr == (void *)(uintptr_t)(WIN_OFF + 0x3000u));
      CHECK(bi->gpu_address == 0x20000000ULL);
      [(id)nb.ret release];

      /* Metal-allocated with tail crossing guest_end -> NULL (NO host VA leak!) */
      inWinBuf->_contents = (char *)win_tail + 0xFFF0;
      bi->length = 32;
      bi->memory.ptr = NULL;
      CHECK(CALL_WOW64(18, &nb) == STATUS_SUCCESS && nb.ret != 0);
      CHECK(bi->memory.ptr == NULL);
      [(id)nb.ret release];

      /* Metal-allocated outside window -> NULL (NO host VA leak!) */
      inWinBuf->_contents = outside_mem;
      bi->length = 64;
      bi->memory.ptr = NULL;
      CHECK(CALL_WOW64(18, &nb) == STATUS_SUCCESS && nb.ret != 0);
      CHECK(bi->memory.ptr == NULL);
      [(id)nb.ret release];

      /* MTLHeap_newBuffer: inside window -> guest32, outside -> NULL */
      MockMTLHeap *heap = [[MockMTLHeap alloc] init];
      heap->_storageMode = MTLStorageModeShared;
      heap->nextAllocBuffer = inWinBuf;
      inWinBuf->_contents = (char *)win_mem + 0x3400;
      bi->length = 64;
      bi->memory.ptr = NULL;
      struct unixcall_mtlheap_newbuffer hnb = { .heap = (obj_handle_t)heap,
                                                .info = { (void *)(uintptr_t)(WIN_OFF + 0x2000u) },
                                                .offset = ~UINT64_C(0), .ret = 0 };
      CHECK(CALL_WOW64(141, &hnb) == STATUS_SUCCESS && hnb.ret != 0);
      CHECK(bi->memory.ptr == (void *)(uintptr_t)(WIN_OFF + 0x3400u));
      [(id)hnb.ret release];

      inWinBuf->_contents = outside_mem;
      bi->memory.ptr = NULL;
      CHECK(CALL_WOW64(141, &hnb) == STATUS_SUCCESS && hnb.ret != 0);
      CHECK(bi->memory.ptr == NULL);
      [(id)hnb.ret release];

      /* 2c. PipelineState nested binary_archives_for_lookup (PE struct untouched!) */
      NSObject *fakeArchive = [[NSObject alloc] init];
      obj_handle_t *archArr = (obj_handle_t *)((char *)win_mem + 0x4000);
      archArr[0] = (obj_handle_t)fakeArchive;
      struct WMTRenderPipelineInfo *rpi = (struct WMTRenderPipelineInfo *)((char *)win_mem + 0x4100);
      memset(rpi, 0, sizeof(*rpi));
      rpi->raster_sample_count = 1;
      rpi->max_tessellation_factor = 1;
      rpi->num_binary_archives_for_lookup = 1;
      rpi->binary_archives_for_lookup.ptr = (void *)(uintptr_t)(WIN_OFF + 0x4000u);
      struct unixcall_mtldevice_newrenderpso nrpso = { .device = (obj_handle_t)dev,
                                                       .info = { (void *)(uintptr_t)(WIN_OFF + 0x4100u) },
                                                       .ret_error = 0, .ret_pso = 0 };
      CHECK(CALL_WOW64(34, &nrpso) == STATUS_SUCCESS && nrpso.ret_pso != 0);
      CHECK(dev->lastBinaryArchiveCount == 1 && dev->lastBinaryArchive0 == fakeArchive);
      CHECK(rpi->binary_archives_for_lookup.ptr == (void *)(uintptr_t)(WIN_OFF + 0x4000u)); /* NOT mutated! */
      [(id)nrpso.ret_pso release];
      [fakeArchive release];

      /* 2d. Blit / Compute / Render command encoder linked lists + nested pointers */
      MockMTLBlitEncoder *blitEnc = [[MockMTLBlitEncoder alloc] init];
      struct wmtcmd_blit_fillbuffer *bf1 = (struct wmtcmd_blit_fillbuffer *)((char *)win_mem + 0x5000);
      struct wmtcmd_blit_fillbuffer *bf2 = (struct wmtcmd_blit_fillbuffer *)((char *)win_mem + 0x5100);
      memset(bf1, 0, sizeof(*bf1)); memset(bf2, 0, sizeof(*bf2));
      bf1->type = WMTBlitCommandFillBuffer; bf1->value = 0x11; bf1->next.ptr = (void *)(uintptr_t)(WIN_OFF + 0x5100u);
      bf2->type = WMTBlitCommandFillBuffer; bf2->value = 0x22; bf2->next.ptr = NULL;
      struct unixcall_generic_obj_cmd_noret bcmd = { .encoder = (obj_handle_t)blitEnc,
                                                     .cmd_head = { (void *)(uintptr_t)(WIN_OFF + 0x5000u) } };
      CHECK(CALL_WOW64(36, &bcmd) == STATUS_SUCCESS && blitEnc->fillCalls == 2 && blitEnc->lastFillVal == 0x22);
      CHECK(bf1->next.ptr == (void *)(uintptr_t)(WIN_OFF + 0x5100u)); /* PE node untouched! */

      /* Unknown blit command -> STATUS_NOT_SUPPORTED */
      bf2->type = (enum WMTBlitCommandType)9999;
      CHECK(CALL_WOW64(36, &bcmd) == STATUS_NOT_SUPPORTED);

      /* Compute encoder: SetPSO -> SetBytes (nested ptr) -> Dispatch (threadgroup_size preserved!) */
      MockMTLComputeEncoder *compEnc = [[MockMTLComputeEncoder alloc] init];
      uint32_t *compData = (uint32_t *)((char *)win_mem + 0x5200);
      *compData = 0xAABBCCDDu;
      struct wmtcmd_compute_setpso *c1 = (struct wmtcmd_compute_setpso *)((char *)win_mem + 0x5300);
      struct wmtcmd_compute_setbytes *c2 = (struct wmtcmd_compute_setbytes *)((char *)win_mem + 0x5400);
      struct wmtcmd_compute_dispatch *c3 = (struct wmtcmd_compute_dispatch *)((char *)win_mem + 0x5500);
      memset(c1, 0, sizeof(*c1)); memset(c2, 0, sizeof(*c2)); memset(c3, 0, sizeof(*c3));
      c1->type = WMTComputeCommandSetPSO; c1->threadgroup_size = (struct WMTSize){8, 4, 1};
      c1->next.ptr = (void *)(uintptr_t)(WIN_OFF + 0x5400u);
      c2->type = WMTComputeCommandSetBytes; c2->bytes.ptr = (void *)(uintptr_t)(WIN_OFF + 0x5200u); c2->length = 4; c2->index = 1;
      c2->next.ptr = (void *)(uintptr_t)(WIN_OFF + 0x5500u);
      c3->type = WMTComputeCommandDispatch; c3->size = (struct WMTSize){2, 2, 1}; c3->next.ptr = NULL;
      struct unixcall_generic_obj_cmd_noret ccmd = { .encoder = (obj_handle_t)compEnc,
                                                     .cmd_head = { (void *)(uintptr_t)(WIN_OFF + 0x5300u) } };
      CHECK(CALL_WOW64(37, &ccmd) == STATUS_SUCCESS);
      CHECK(compEnc->dispatchCalls == 1 && compEnc->lastTgSize.width == 8 && compEnc->lastTgSize.height == 4);
      CHECK(compEnc->lastSetBytesPtr == compData && compEnc->lastSetBytesWord == 0xAABBCCDDu);

      /* Render encoder: SetFragmentBytes + SetViewports + SetScissorRects + Draw */
      MockMTLRenderEncoder *rendEnc = [[MockMTLRenderEncoder alloc] init];
      uint32_t *fragData = (uint32_t *)((char *)win_mem + 0x5600);
      *fragData = 0x13572468u;
      struct WMTViewport *vpArr = (struct WMTViewport *)((char *)win_mem + 0x5620);
      vpArr[0] = (struct WMTViewport){0, 0, 1920.0, 1080.0, 0.0, 1.0};
      struct WMTScissorRect *srArr = (struct WMTScissorRect *)((char *)win_mem + 0x5680);
      srArr[0] = (struct WMTScissorRect){0, 0, 640, 480};
      struct wmtcmd_render_setbytes *r1 = (struct wmtcmd_render_setbytes *)((char *)win_mem + 0x5700);
      struct wmtcmd_render_setviewports *r2 = (struct wmtcmd_render_setviewports *)((char *)win_mem + 0x5800);
      struct wmtcmd_render_setscissorrects *r3 = (struct wmtcmd_render_setscissorrects *)((char *)win_mem + 0x5900);
      struct wmtcmd_render_draw *r4 = (struct wmtcmd_render_draw *)((char *)win_mem + 0x5A00);
      memset(r1, 0, sizeof(*r1)); memset(r2, 0, sizeof(*r2)); memset(r3, 0, sizeof(*r3)); memset(r4, 0, sizeof(*r4));
      r1->type = WMTRenderCommandSetFragmentBytes; r1->bytes.ptr = (void *)(uintptr_t)(WIN_OFF + 0x5600u); r1->length = 4;
      r1->next.ptr = (void *)(uintptr_t)(WIN_OFF + 0x5800u);
      r2->type = WMTRenderCommandSetViewports; r2->viewports.ptr = (void *)(uintptr_t)(WIN_OFF + 0x5620u); r2->viewport_count = 1;
      r2->next.ptr = (void *)(uintptr_t)(WIN_OFF + 0x5900u);
      r3->type = WMTRenderCommandSetScissorRects; r3->scissor_rects.ptr = (void *)(uintptr_t)(WIN_OFF + 0x5680u); r3->rect_count = 1;
      r3->next.ptr = (void *)(uintptr_t)(WIN_OFF + 0x5A00u);
      r4->type = WMTRenderCommandDraw; r4->vertex_count = 3; r4->instance_count = 1; r4->next.ptr = NULL;
      struct unixcall_generic_obj_cmd_noret rcmd = { .encoder = (obj_handle_t)rendEnc,
                                                     .cmd_head = { (void *)(uintptr_t)(WIN_OFF + 0x5700u) } };
      CHECK(CALL_WOW64(38, &rcmd) == STATUS_SUCCESS);
      CHECK(rendEnc->lastFragBytesPtr == fragData && rendEnc->lastFragWord == 0x13572468u);
      CHECK(rendEnc->lastVpWidth == 1920.0 && rendEnc->lastScissorWidth == 640 && rendEnc->drawCalls == 1);

      /* 2e. MTLLibrary_newFunction & newFunctionWithConstants */
      MockMTLLibrary *lib = [[MockMTLLibrary alloc] init];
      strcpy((char *)win_mem + 0x6000, "vs_main");
      struct unixcall_generic_obj_uint64_obj_ret nf = { .handle = (obj_handle_t)lib, .arg = WIN_OFF + 0x6000u, .ret = 0 };
      CHECK(CALL_WOW64(26, &nf) == STATUS_SUCCESS && nf.ret != 0 && [lib->lastFuncName isEqualToString:@"vs_main"]);
      [(id)nf.ret release];

      uint32_t *constVal = (uint32_t *)((char *)win_mem + 0x6100);
      *constVal = 77;
      struct WMTFunctionConstant *fc = (struct WMTFunctionConstant *)((char *)win_mem + 0x6140);
      fc[0].data.ptr = (void *)(uintptr_t)(WIN_OFF + 0x6100u);
      fc[0].type = WMTDataTypeUInt;
      fc[0].index = 0;
      struct unixcall_mtllibrary_newfunction_with_constants nfc = {
          .library = (obj_handle_t)lib, .name = { (void *)(uintptr_t)(WIN_OFF + 0x6000u) },
          .constants = { (void *)(uintptr_t)(WIN_OFF + 0x6140u) }, .num_constants = 1, .ret = 0, .ret_error = 0
      };
      CHECK(CALL_WOW64(98, &nfc) == STATUS_SUCCESS && nfc.ret != 0 && lib->constFuncCalls == 1);
      CHECK(fc[0].data.ptr == (void *)(uintptr_t)(WIN_OFF + 0x6100u)); /* PE struct NOT mutated! */
      [(id)nfc.ret release];

      /* Unsupported WMTDataTypeStruct -> STATUS_NOT_SUPPORTED */
      fc[0].type = WMTDataTypeStruct;
      CHECK(CALL_WOW64(98, &nfc) == STATUS_NOT_SUPPORTED);

      /* 2f. MTLBuffer_updateContents, MTLTexture_replaceRegion/getBytes, newLibraryWithSource, ResidencySet */
      uint8_t hostBufBytes[32] = {0};
      MockMTLBuffer *updBuf = [[MockMTLBuffer alloc] init];
      updBuf->_contents = hostBufBytes;
      updBuf->_storageMode = MTLStorageModeShared;
      memcpy((char *)win_mem + 0x6200, "UPDATE_PAYLOAD!", 16);
      struct unixcall_mtlbuffer_updatecontents up = {
          .buffer = (obj_handle_t)updBuf, .offset = 4, .data = { (void *)(uintptr_t)(WIN_OFF + 0x6200u) }, .length = 16
      };
      CHECK(CALL_WOW64(107, &up) == STATUS_SUCCESS && memcmp(hostBufBytes + 4, "UPDATE_PAYLOAD!", 16) == 0);

      MockMTLTexture *tex = [[MockMTLTexture alloc] init];
      memcpy((char *)win_mem + 0x6300, "TEX_PIXEL_BYTES!", 16);
      struct unixcall_mtltexture_replaceregion rr = {
          .texture = (obj_handle_t)tex, .origin = {0,0,0}, .size = {4,1,1}, .level = 0, .slice = 0,
          .data = { (void *)(uintptr_t)(WIN_OFF + 0x6300u) }, .bytes_per_row = 16, .bytes_per_image = 0
      };
      CHECK(CALL_WOW64(45, &rr) == STATUS_SUCCESS && tex->lastReplacePtr == (char *)win_mem + 0x6300);
      rr.data.ptr = (void *)(uintptr_t)(WIN_OFF + 0x6340u);
      CHECK(CALL_WOW64(145, &rr) == STATUS_SUCCESS && memcmp((char *)win_mem + 0x6340, "TEX_PIXEL_BYTES!", 16) == 0);

      strcpy((char *)win_mem + 0x6400, "kernel void k(){}");
      struct unixcall_mtldevice_newlibrarywithsource nlws = {
          .device = (obj_handle_t)dev, .source = { (void *)(uintptr_t)(WIN_OFF + 0x6400u) }, .length = 17
      };
      CHECK(CALL_WOW64(144, &nlws) == STATUS_SUCCESS && [dev->lastSourceStr isEqualToString:@"kernel void k(){}"]);
      [(id)nlws.ret_library release];

      MockMTLResidencySet *rset = [[MockMTLResidencySet alloc] init];
      obj_handle_t *resArr = (obj_handle_t *)((char *)win_mem + 0x6500);
      resArr[0] = (obj_handle_t)updBuf;
      struct unixcall_mtlresidencyset_addallocations radd = {
          .set = (obj_handle_t)rset, .allocations = { (void *)(uintptr_t)(WIN_OFF + 0x6500u) }, .count = 1
      };
      CHECK(CALL_WOW64(133, &radd) == STATUS_SUCCESS && rset->lastAddCount == 1 && rset->lastAdd0 == updBuf);

      /* 2g. Raw Win32 HWND preserved in MetalClientSize */
      struct DxmtUmeshuWsiCallbacks wsi = { .struct_size = sizeof(wsi), .version = 1,
                                            .get_window_size = mock_wsi_get_window_size };
      dxmt_umeshu_wsi_set_callbacks(&wsi);
      struct unixcall_view_size vs = { .handle = 0x00030405u, .width = 0, .height = 0, .valid = 0 };
      CHECK(CALL_WOW64(153, &vs) == STATUS_SUCCESS && vs.valid == 1 && vs.width == 1280 && vs.height == 720);
      CHECK(g_air_rec.wsi_last_hwnd == 0x00030405u);
      dxmt_umeshu_wsi_set_callbacks(NULL);

      /* 2h. Real cache.c SQLite CacheWriter + CacheReader using guest32 path & key */
      NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:[[NSUUID UUID] UUIDString]];
      const char *cachePath = path.fileSystemRepresentation;
      CHECK(cachePath && strlen(cachePath) < 0x200);
      strcpy((char *)win_mem + 0x7000, cachePath);
      memcpy((char *)win_mem + 0x7200, "SHADER_KEY_01", 13);
      struct unixcall_cache_alloc_init cw_init = { .path = { (void *)(uintptr_t)(WIN_OFF + 0x7000u) }, .version = 1 };
      CHECK(CALL_WOW64(117, &cw_init) == STATUS_SUCCESS && cw_init.ret_cache != 0);
      dispatch_data_t valData = dispatch_data_create("CACHED_METALLIB", 15, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
      struct unixcall_cache_set cset = { .cache = cw_init.ret_cache,
                                         .key = { (void *)(uintptr_t)(WIN_OFF + 0x7200u) },
                                         .key_length = 13, .value_data = (obj_handle_t)valData };
      CHECK(CALL_WOW64(118, &cset) == STATUS_SUCCESS);
      [(id)cw_init.ret_cache release];
      dispatch_release(valData);

      struct unixcall_cache_alloc_init cr_init = { .path = { (void *)(uintptr_t)(WIN_OFF + 0x7000u) }, .version = 1 };
      CHECK(CALL_WOW64(115, &cr_init) == STATUS_SUCCESS && cr_init.ret_cache != 0);
      struct unixcall_cache_get cget = { .cache = cr_init.ret_cache,
                                         .key = { (void *)(uintptr_t)(WIN_OFF + 0x7200u) },
                                         .key_length = 13, .ret_data = 0 };
      CHECK(CALL_WOW64(116, &cget) == STATUS_SUCCESS && cget.ret_data != 0);
      const void *mapped_bytes = NULL; size_t mapped_len = 0;
      dispatch_data_t flat = dispatch_data_create_map((dispatch_data_t)cget.ret_data, &mapped_bytes, &mapped_len);
      CHECK(mapped_len == 15 && memcmp(mapped_bytes, "CACHED_METALLIB", 15) == 0);
      dispatch_release(flat);
      dispatch_release((dispatch_data_t)cget.ret_data);
      [(id)cr_init.ret_cache release];
      unlink(cachePath);

      /* 2i. SM50* + opaque bitcode token + DispatchData_alloc_init + DestroyBitcode! */
      memcpy((char *)win_mem + 0x8000, "DXBC_BYTES", 10);
      struct sm50_initialize_params32 sm_init = {
          .bytecode = WIN_OFF + 0x8000u, .bytecode_size = 10,
          .shader = WIN_OFF + 0x8100u, .reflection = WIN_OFF + 0x8120u, .error = WIN_OFF + 0x8200u, .ret = -1
      };
      CHECK(CALL_WOW64(unix_sm50_initialize, &sm_init) == STATUS_SUCCESS && sm_init.ret == 0);
      CHECK(g_air_rec.sm50_bc_ptr == (char *)win_mem + 0x8000);
      sm50_shader_t shader_h = *(sm50_shader_t *)((char *)win_mem + 0x8100);
      CHECK(shader_h == (sm50_shader_t)(uintptr_t)0xA1A10001ULL);

      /* SM50Compile with linked IA_INPUT_LAYOUT + ROOT_SIGNATURE */
      struct SM50_IA_INPUT_ELEMENT *ia_elems = (struct SM50_IA_INPUT_ELEMENT *)((char *)win_mem + 0x8300);
      ia_elems[0].reg = 1;
      memcpy((char *)win_mem + 0x8340, "RSIG", 4);
      struct { uint32_t next; enum SM50_SHADER_COMPILATION_ARGUMENT_TYPE type; enum SM50_INDEX_BUFFER_FORMAT fmt;
               uint32_t slot_mask; uint32_t num_elements; uint32_t elements; } *ia_arg = (void *)((char *)win_mem + 0x8400);
      struct { uint32_t next; enum SM50_SHADER_COMPILATION_ARGUMENT_TYPE type; uint32_t bytecode; uint32_t bytecode_length; } *rs_arg =
          (void *)((char *)win_mem + 0x8440);
      ia_arg->next = WIN_OFF + 0x8440u; ia_arg->type = SM50_SHADER_IA_INPUT_LAYOUT;
      ia_arg->num_elements = 1; ia_arg->elements = WIN_OFF + 0x8300u;
      rs_arg->next = 0; rs_arg->type = SM50_SHADER_ROOT_SIGNATURE;
      rs_arg->bytecode = WIN_OFF + 0x8340u; rs_arg->bytecode_length = 4;
      strcpy((char *)win_mem + 0x8480, "vs_entry");
      struct sm50_compile_params32 sm_comp = {
          .shader = shader_h, .args = WIN_OFF + 0x8400u, .func_name = WIN_OFF + 0x8480u,
          .bitcode = WIN_OFF + 0x8500u, .error = WIN_OFF + 0x8520u, .ret = -1
      };
      CHECK(CALL_WOW64(unix_sm50_compile, &sm_comp) == STATUS_SUCCESS && sm_comp.ret == 0);
      CHECK(strcmp(g_air_rec.sm50_func_name, "vs_entry") == 0);
      CHECK(g_air_rec.sm50_ia_elems == ia_elems && g_air_rec.sm50_rs_bc == (char *)win_mem + 0x8340);
      sm50_bitcode_t bc_h = *(sm50_bitcode_t *)((char *)win_mem + 0x8500);

      /* SM50GetCompiledBitcode -> returns opaque tagged token, NOT raw host VA! */
      struct SM50_COMPILED_BITCODE *bc_out = (struct SM50_COMPILED_BITCODE *)((char *)win_mem + 0x8600);
      memset(bc_out, 0, sizeof(*bc_out));
      struct sm50_get_compiled_bitcode_params32 sm_gb = { .bitcode = bc_h, .data_out = WIN_OFF + 0x8600u };
      CHECK(CALL_WOW64(unix_sm50_get_compiled_bitcode, &sm_gb) == STATUS_SUCCESS);
      uint64_t token = (uint64_t)(uintptr_t)bc_out->Data;
      CHECK((token & UINT64_C(0x8000000000000000)) != 0);
      CHECK(token != (uint64_t)(uintptr_t)kMockSm50Bitcode); /* NO host VA leak! */
      CHECK(bc_out->Size == sizeof(kMockSm50Bitcode));

      /* DispatchData_alloc_init with opaque token -> copies exact bitcode bytes! */
      struct unixcall_generic_obj_uint64_obj_ret dd = { .handle = token, .arg = bc_out->Size, .ret = 0 };
      CHECK(CALL_WOW64(114, &dd) == STATUS_SUCCESS && dd.ret != 0);
      flat = dispatch_data_create_map((dispatch_data_t)dd.ret, &mapped_bytes, &mapped_len);
      CHECK(mapped_len == sizeof(kMockSm50Bitcode) && memcmp(mapped_bytes, kMockSm50Bitcode, mapped_len) == 0);
      dispatch_release(flat);
      dispatch_release((dispatch_data_t)dd.ret);

      /* Oversize length on token -> rejected! */
      dd.arg = bc_out->Size + 1;
      CHECK(CALL_WOW64(114, &dd) == STATUS_ACCESS_VIOLATION);

      /* DispatchData_alloc_init with guest32 bytecode pointer -> decodes & copies! */
      memcpy((char *)win_mem + 0x8700, "GUEST32_METALLIB", 16);
      dd.handle = WIN_OFF + 0x8700u; dd.arg = 16; dd.ret = 0;
      CHECK(CALL_WOW64(114, &dd) == STATUS_SUCCESS && dd.ret != 0);
      flat = dispatch_data_create_map((dispatch_data_t)dd.ret, &mapped_bytes, &mapped_len);
      CHECK(mapped_len == 16 && memcmp(mapped_bytes, "GUEST32_METALLIB", 16) == 0);
      dispatch_release(flat);
      dispatch_release((dispatch_data_t)dd.ret);

      /* Forged token -> rejected! */
      dd.handle = UINT64_C(0x80000000DEADBEEF); dd.arg = 8;
      CHECK(CALL_WOW64(114, &dd) == STATUS_ACCESS_VIOLATION);

      /* Stale generation -> token rejected! */
      set_window_layout(2);
      dd.handle = token; dd.arg = bc_out->Size;
      CHECK(CALL_WOW64(114, &dd) == STATUS_ACCESS_VIOLATION);
      set_window_layout(1);

      /* DestroyBitcode invalidates token! */
      struct sm50_destroy_bitcode_params sm_db = { .bitcode = bc_h };
      CHECK(CALL_WOW64(unix_sm50_destroy_bitcode, &sm_db) == STATUS_SUCCESS && g_air_rec.sm50_destroy_bc_calls == 1);
      dd.handle = token; dd.arg = bc_out->Size;
      CHECK(CALL_WOW64(114, &dd) == STATUS_ACCESS_VIOLATION);

      /* 2j. DXSO* full lifecycle + unknown arg type rejection */
      memcpy((char *)win_mem + 0x9000, "DXSO_BC", 7);
      struct dxso_initialize_params32 dx_init = {
          .bytecode = WIN_OFF + 0x9000u, .bytecode_size = 7, .shader = WIN_OFF + 0x9040u, .ret = -1
      };
      CHECK(CALL_WOW64(unix_dxso_initialize, &dx_init) == STATUS_SUCCESS && dx_init.ret == 0);
      dxso_shader_t dx_sh = *(dxso_shader_t *)((char *)win_mem + 0x9040);

      struct { uint32_t next; enum DXSO_SHADER_COMPILATION_ARGUMENT_TYPE type; uint32_t kind; uint32_t pad[30]; } *ffp_arg =
          (void *)((char *)win_mem + 0x9100);
      memset(ffp_arg, 0, sizeof(*ffp_arg));
      ffp_arg->next = 0; ffp_arg->type = DXSO_SHADER_FFP_KEY; ffp_arg->kind = 1;
      strcpy((char *)win_mem + 0x9200, "ps_dxso");
      struct dxso_compile_params32 dx_comp = {
          .shader = dx_sh, .args = WIN_OFF + 0x9100u, .func_name = WIN_OFF + 0x9200u,
          .bitcode = WIN_OFF + 0x9240u, .ret = -1
      };
      CHECK(CALL_WOW64(unix_dxso_compile, &dx_comp) == STATUS_SUCCESS && dx_comp.ret == 0);
      CHECK(strcmp(g_air_rec.dxso_func_name, "ps_dxso") == 0 && g_air_rec.dxso_ffp_kind == 1);

      dxso_bitcode_t dx_bc = *(dxso_bitcode_t *)((char *)win_mem + 0x9240);
      struct dxso_get_compiled_bitcode_params32 dx_gb = { .bitcode = dx_bc, .data_out = WIN_OFF + 0x9300u };
      CHECK(CALL_WOW64(unix_dxso_get_compiled_bitcode, &dx_gb) == STATUS_SUCCESS);
      struct SM50_COMPILED_BITCODE *dx_bc_out = (struct SM50_COMPILED_BITCODE *)((char *)win_mem + 0x9300);
      uint64_t dx_tok = (uint64_t)(uintptr_t)dx_bc_out->Data;
      CHECK((dx_tok & UINT64_C(0x8000000000000000)) != 0);
      dd.handle = dx_tok; dd.arg = dx_bc_out->Size; dd.ret = 0;
      CHECK(CALL_WOW64(114, &dd) == STATUS_SUCCESS && dd.ret != 0);
      dispatch_release((dispatch_data_t)dd.ret);
      struct dxso_destroy_bitcode_params dx_db = { .bitcode = dx_bc };
      CHECK(CALL_WOW64(unix_dxso_destroy_bitcode, &dx_db) == STATUS_SUCCESS && g_air_rec.dxso_destroy_bc_calls == 1);
      CHECK(CALL_WOW64(114, &dd) == STATUS_ACCESS_VIOLATION);

      /* Unknown DXSO arg enum -> STATUS_NOT_SUPPORTED */
      ffp_arg->type = (enum DXSO_SHADER_COMPILATION_ARGUMENT_TYPE)12345;
      CHECK(CALL_WOW64(unix_dxso_compile, &dx_comp) == STATUS_NOT_SUPPORTED);

      /* 2k. ABI / invalid layout rejection */
      g_layout_status = STATUS_REVISION_MISMATCH;
      CHECK(CALL_WOW64(60, &sp) == STATUS_REVISION_MISMATCH);
      CHECK(CALL_WOW64(0, &sp) == STATUS_REVISION_MISMATCH); /* scalar wrapper checks layout too! */
      g_layout_status = STATUS_SUCCESS;
      g_layout.guest_bits = 64;
      CHECK(CALL_WOW64(60, &sp) == STATUS_INVALID_PARAMETER);

      [dev release]; [inWinBuf release]; [heap release]; [lib release]; [updBuf release];
      [tex release]; [blitEnc release]; [compEnc release]; [rendEnc release]; [rset release];
    }
    printf("[winemetal] window mode + buffers + cmdlists + cache + SM50/DXSO tokens + ABI tests PASSED\n");
  }
  return 0;
}
