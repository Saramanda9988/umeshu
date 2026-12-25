#include "umeshu_macos.h"
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

@interface UmeshuMetalView ()
@property(nonatomic, assign) UmeshuMacHost *host;
@end

namespace {
constexpr unsigned slots = 4, tile = UMESHU_DISPLAY_TILE_SIZE;
static_assert(tile == 8);
bool validSize(uint32_t w, uint32_t h) {
    return w && h && w <= 16384 && h <= 16384 && uint64_t(w) * h <= 8192 * 8192;
}

// Both texture formats read as logical RGBA. Store an unmodified snapshot
// separately from the rotating presentation surfaces, including when IDs recur.
constexpr char shaders[] = R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void tile_diff_8x8(texture2d<float, access::read> src [[texture(0)]],
                          texture2d<float, access::read> prev [[texture(1)]],
                          device uchar *mask [[buffer(0)]],
                          uint2 t [[thread_position_in_grid]]) {
    uint2 size(src.get_width(), src.get_height());
    uint2 end = min(size, (t+1u)*8u);
    bool dirty = false;
    for (uint y=t.y*8; y<end.y && !dirty; y++)
        for (uint x=t.x*8; x<end.x; x++)
            if (any(src.read(uint2(x,y)) != prev.read(uint2(x,y)))) { dirty=true; break; }
    mask[t.y*((size.x+7)/8)+t.x] = uchar(dirty);
}

kernel void damage_overlay_8x8(texture2d<float, access::read> src [[texture(0)]],
                               texture2d<float, access::write> prev [[texture(1)]],
                               texture2d<float, access::write> dst [[texture(2)]],
                               device const uchar *mask [[buffer(0)]],
                               constant uint3 &args [[buffer(1)]],
                               uint2 localPos [[thread_position_in_grid]]) {
    uint2 p = localPos + args.xy;
    float4 c = src.read(p);
    prev.write(c,p);
    uint2 edge = p % 8u;
    if (args.z && mask[(p.y/8)*((src.get_width()+7)/8)+p.x/8] &&
        (any(edge == 0u) || any(edge == 7u) || p.x+1 == src.get_width() || p.y+1 == src.get_height()))
        c = float4(1,0,0,1);
    dst.write(c,p);
}
)MSL";

struct Surface {
    IOSurface *image = nil;
    id<MTLTexture> texture = nil;
    IOSurfaceRef ref() const { return (__bridge IOSurfaceRef)image; }
    bool allocate(uint32_t w, uint32_t h) {
        NSDictionary *props = @{
            (__bridge id)kIOSurfaceWidth : @(w),
            (__bridge id)kIOSurfaceHeight : @(h),
            (__bridge id)kIOSurfaceBytesPerElement : @4,
            (__bridge id)kIOSurfaceBytesPerRow : @((w * 4 + 63) & ~63u),
            (__bridge id)kIOSurfacePixelFormat : @(uint32_t('BGRA'))
        };
        image = (__bridge_transfer IOSurface *)IOSurfaceCreate((__bridge CFDictionaryRef)props);
        texture = nil;
        return image != nil;
    }
};

struct Metal {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> diff = nil, copy = nil;
    id<MTLTexture> prev_input_texture = nil, upload = nil;
    id<MTLBuffer> mask = nil;

    bool init() {
        device = MTLCreateSystemDefaultDevice();
        if (!device) return false;
        NSError *error = nil;
        id<MTLLibrary> lib = [device newLibraryWithSource:@(shaders) options:nil error:&error];
        if (lib) {
            diff = [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"tile_diff_8x8"]
                                                         error:&error];
            copy = [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"damage_overlay_8x8"]
                                                         error:&error];
            queue = [device newCommandQueue];
        }
        if (error) NSLog(@"Umeshu Metal: %@", error);
        return diff && copy && queue;
    }

    id<MTLTexture> texture(uint32_t w, uint32_t h, MTLPixelFormat format, MTLTextureUsage usage,
                           IOSurfaceRef surface = nullptr) {
        auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                       width:w
                                                                      height:h
                                                                   mipmapped:NO];
        desc.usage = usage;
        desc.storageMode =
            surface || format == MTLPixelFormatRGBA8Unorm ? MTLStorageModeShared : MTLStorageModePrivate;
        if (surface) return [device newTextureWithDescriptor:desc iosurface:surface plane:0];
        return [device newTextureWithDescriptor:desc];
    }

    bool run(id<MTLComputePipelineState> pipeline, id<MTLTexture> input, id<MTLTexture> output, uint32_t w,
             uint32_t h, uint32_t x = 0, uint32_t y = 0, bool hud = false) {
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        if (!enc) return false;
        [enc setComputePipelineState:pipeline];
        [enc setTexture:input atIndex:0];
        [enc setTexture:prev_input_texture atIndex:1];
        [enc setBuffer:mask offset:0 atIndex:0];
        if (output) {
            uint32_t args[] = {x, y, hud, 0};
            [enc setTexture:output atIndex:2];
            [enc setBytes:args length:sizeof(args) atIndex:1];
        }
        [enc dispatchThreads:MTLSizeMake(w, h, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        [enc endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];
        return cmd.status == MTLCommandBufferStatusCompleted;
    }
};

struct Input {
    const uint8_t *bytes;
    size_t pitch;
    IOSurfaceRef surface;
    bool rgba;
};
} // namespace

struct Compositor {
    std::mutex mutex;
    UmeshuHostSession *session;
    UmeshuDisplayDamageTracker *tracker = umeshu_display_damage_tracker_new(slots);
    umeshu_macos_stats stats{};
    uint32_t viewW, viewH, scaling = 0, mode = 0;
    int32_t rect[4]{};
    double scale = 1;
    bool hud = false, dedup = true, valid = false, bitmap = false;
    CALayer *layer = nil;
    __weak UmeshuMetalView *view = nil;
    std::array<Surface, slots> pool;
    Metal gpu;
    std::vector<uint32_t> previous;
    std::vector<uint8_t> cpuMask;

    Compositor(uint32_t w, uint32_t h) : session(umeshu_host_session_new(w, h)), viewW(w), viewH(h) {
        stats.metal_active = gpu.init();
        resize(w, h);
    }

    ~Compositor() {
        view.host = nullptr;
        umeshu_display_damage_tracker_free(tracker);
        umeshu_host_session_free(session);
    }

    void invalidate() {
        valid = false;
        umeshu_display_damage_tracker_invalidate(tracker);
    }

    void resize(uint32_t w, uint32_t h) {
        if (w == stats.content_width && h == stats.content_height) return;
        stats.content_width = w;
        stats.content_height = h;
        umeshu_host_session_set_content_size(session, w, h);
        umeshu_host_session_set_view_size(session, viewW, viewH, rect);
        umeshu_display_damage_tracker_reconfigure(tracker, w, h, mode, dedup);
        pool = {};
        gpu.prev_input_texture = gpu.upload = nil;
        valid = false;
    }

    void commit(id image = nil) {
        if (!layer) return;
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        layer.contentsScale = scale;
        layer.frame = CGRectMake(rect[0] / scale, rect[1] / scale, rect[2] / scale, rect[3] / scale);
        layer.magnificationFilter = scaling == 1 ? kCAFilterNearest : kCAFilterLinear;
        if (image) layer.contents = image;
        [CATransaction commit];
    }

    id<MTLTexture> prepareMetal(Input in, uint32_t w, uint32_t h, size_t count) {
        if (!gpu.prev_input_texture) {
            gpu.prev_input_texture = gpu.texture(w, h, MTLPixelFormatBGRA8Unorm,
                                                 MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
            gpu.mask = [gpu.device newBufferWithLength:count options:MTLResourceStorageModeShared];
            if (!gpu.prev_input_texture || !gpu.mask) return nil;
        }
        for (auto &slot : pool) {
            if (!slot.texture)
                slot.texture =
                    gpu.texture(w, h, MTLPixelFormatBGRA8Unorm, MTLTextureUsageShaderWrite, slot.ref());
            if (!slot.texture) return nil;
        }
        if (in.surface)
            return gpu.texture(w, h, in.rgba ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatBGRA8Unorm,
                               MTLTextureUsageShaderRead, in.surface);
        if (!gpu.upload) gpu.upload = gpu.texture(w, h, MTLPixelFormatRGBA8Unorm, MTLTextureUsageShaderRead);
        [gpu.upload replaceRegion:MTLRegionMake2D(0, 0, w, h)
                      mipmapLevel:0
                        withBytes:in.bytes
                      bytesPerRow:in.pitch];
        return gpu.upload;
    }

    bool cpuDiff(Input in, uint32_t w, uint32_t h, uint32_t cols) {
        previous.resize(size_t(w) * h);
        cpuMask.assign(cols * ((h + 7) / 8), 0);
        if (in.surface) {
            if (IOSurfaceLock(in.surface, kIOSurfaceLockReadOnly, nullptr)) return false;
            in.bytes = static_cast<const uint8_t *>(IOSurfaceGetBaseAddress(in.surface));
        }
        for (unsigned y = 0; y < h; ++y) {
            for (unsigned x = 0; x < w; ++x) {
                const auto p = in.bytes + in.pitch * y + x * 4;
                uint32_t pixel;
                memcpy(&pixel, p, 4);
                if (in.rgba) pixel = (pixel & 0xff00ff00u) | (pixel & 255u) << 16 | ((pixel >> 16) & 255u);
                auto &last = previous[y * w + x];
                if (!valid || pixel != last) cpuMask[(y / tile) * cols + x / tile] = 1;
                last = pixel;
            }
        }
        if (in.surface) IOSurfaceUnlock(in.surface, kIOSurfaceLockReadOnly, nullptr);
        return true;
    }

    void cpuRows(uint8_t *base, size_t pitch, umeshu_display_rect r, uint32_t w, uint32_t h, uint32_t cols) {
        for (unsigned y = r.y; y < r.y + r.height; ++y) {
            auto row = reinterpret_cast<uint32_t *>(base + y * pitch);
            memcpy(row + r.x, previous.data() + y * w + r.x, r.width * 4);
            if (hud)
                for (unsigned x = r.x; x < r.x + r.width; ++x) {
                    if (cpuMask[(y / tile) * cols + x / tile] && (!(x % tile) || !(y % tile) || x % tile == 7 ||
                                                                  y % tile == 7 || x + 1 == w || y + 1 == h))
                        row[x] = 0xffff0000;
                }
        }
    }

    // Some process sandboxes deny access to the IOSurface service as well
    // as the GPU. Keep offscreen callers functional with a CPU snapshot.
    id cpuCopy(IOSurfaceRef dst, umeshu_display_rect r, uint32_t w, uint32_t h, uint32_t cols) {
        if (dst) {
            if (IOSurfaceLock(dst, 0, nullptr)) return nil;
            cpuRows(static_cast<uint8_t *>(IOSurfaceGetBaseAddress(dst)), IOSurfaceGetBytesPerRow(dst), r, w, h,
                    cols);
            if (IOSurfaceUnlock(dst, 0, nullptr)) return nil;
            return (__bridge id)dst;
        }
        auto color = CGColorSpaceCreateDeviceRGB();
        auto ctx = CGBitmapContextCreate(
            nullptr, w, h, 8, 0, color, uint32_t(kCGBitmapByteOrder32Little) | kCGImageAlphaPremultipliedFirst);
        CGColorSpaceRelease(color);
        if (!ctx) return nil;
        cpuRows(static_cast<uint8_t *>(CGBitmapContextGetData(ctx)), CGBitmapContextGetBytesPerRow(ctx),
                {0, 0, w, h}, w, h, cols);
        auto image = CGBitmapContextCreateImage(ctx);
        CGContextRelease(ctx);
        return (__bridge_transfer id)image;
    }

    int present(Input in, uint32_t w, uint32_t h) {
        resize(w, h);
        if (!bitmap) {
            for (auto &slot : pool) {
                if (slot.image || slot.allocate(w, h)) continue;
                if (stats.metal_active || pool[0].image) return -ENOMEM;
                bitmap = true;
                break;
            }
        }
        const uint32_t cols = (w + 7) / 8, rows = (h + 7) / 8;
        id<MTLTexture> input = nil;
        if (stats.metal_active) {
            input = prepareMetal(in, w, h, cols * rows);
            if (!input || (valid && !gpu.run(gpu.diff, input, nil, cols, rows))) {
                stats.metal_active = 0;
                invalidate();
            } else if (!valid) {
                memset(gpu.mask.contents, 1, cols * rows);
            }
        }
        if (!stats.metal_active && !cpuDiff(in, w, h, cols)) return -EIO;

        // Producers can rotate through slots with different histories. Compare
        // the complete frame even if the producer supplied a smaller hint.
        auto mask = stats.metal_active ? static_cast<const uint8_t *>(gpu.mask.contents) : cpuMask.data();
        uint32_t dirty = 0, x0 = cols, y0 = rows, x1 = 0, y1 = 0;
        for (unsigned y = 0; y < rows; ++y)
            for (unsigned x = 0; x < cols; ++x) {
                if (!mask[y * cols + x]) continue;
                ++dirty;
                x0 = std::min(x0, x);
                y0 = std::min(y0, y);
                x1 = std::max(x1, x);
                y1 = std::max(y1, y);
            }
        umeshu_display_decision plan{};
        if (!umeshu_display_damage_tracker_plan_frame(tracker, dirty, x0, y0, x1, y1, &plan)) {
            invalidate();
            return -EINVAL;
        }
        stats.last_dirty_tiles = dirty;
        stats.last_total_tiles = plan.total_tiles;
        if (plan.action == UMESHU_DISPLAY_ACTION_SKIP) {
            ++stats.deduplicated_frames;
            return 0;
        }

        auto &slot = pool[plan.output_slot];
        // The Vulkan layer performs FSR/Anime4K. Convert the tracker's copy
        // region (including slot history) back to the received pixel grid.
        auto r = plan.output_copy_rect;
        auto s = plan.scale_factor;
        r = {r.x / s, r.y / s, r.width / s, r.height / s};
        if (hud || !r.width || !r.height) r = {0, 0, w, h};
        if (!bitmap && IOSurfaceIsInUse(slot.ref())) {
            if (!slot.allocate(w, h)) {
                invalidate();
                return -ENOMEM;
            }
            r = {0, 0, w, h};
            if (stats.metal_active)
                slot.texture =
                    gpu.texture(w, h, MTLPixelFormatBGRA8Unorm, MTLTextureUsageShaderWrite, slot.ref());
        }
        if (stats.metal_active &&
            (!slot.texture || !gpu.run(gpu.copy, input, slot.texture, r.width, r.height, r.x, r.y, hud))) {
            stats.metal_active = 0;
            invalidate();
            return present(in, w, h);
        }
        id image = stats.metal_active ? slot.image : cpuCopy(slot.ref(), r, w, h, cols);
        if (!image) {
            invalidate();
            return -EIO;
        }
        valid = true;
        commit(image);
        ++stats.presented_frames;
        if (plan.action == UMESHU_DISPLAY_ACTION_INCREMENTAL) ++stats.incremental_frames;
        else ++stats.full_frames;
        return 1;
    }
};

UmeshuMacHost *umeshu_macos_host_new(uint32_t w, uint32_t h) {
    if (!validSize(w, h)) return nullptr;
    @autoreleasepool {
        try {
            auto host = std::make_unique<UmeshuMacHost>();
            host->display = std::make_unique<Compositor>(w, h);
            return host.release();
        } catch (const std::bad_alloc &) {
            return nullptr;
        }
    }
}

void umeshu_macos_host_free(UmeshuMacHost *host) {
    umeshu_macos_host_stop_socket(host);
    delete host;
}

void UmeshuMacHost::resize_content(uint32_t w, uint32_t h) {
    if (!validSize(w, h)) return;
    std::lock_guard lock(display->mutex);
    if (display->stats.content_width == w && display->stats.content_height == h) return;
    display->resize(w, h);
    display->commit();
}

int32_t umeshu_macos_host_attach_layer(UmeshuMacHost *host, void *layer) {
    if (!host || !layer || ![(__bridge id)layer isKindOfClass:CALayer.class]) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    c.view.host = nullptr;
    c.view = nil;
    c.layer = (__bridge CALayer *)layer;
    c.invalidate();
    c.commit();
    return 1;
}

int32_t umeshu_macos_host_set_view_size(UmeshuMacHost *host, uint32_t w, uint32_t h, double scale,
                                        int32_t *out) {
    if (!host || !w || !h || w > INT_MAX || h > INT_MAX || !std::isfinite(scale) || scale <= 0) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    if (!umeshu_host_session_set_view_size(c.session, w, h, c.rect)) return 0;
    c.viewW = w;
    c.viewH = h;
    c.scale = scale;
    if (out) memcpy(out, c.rect, sizeof(c.rect));
    c.commit();
    return 1;
}

int32_t umeshu_macos_host_set_scaling_mode(UmeshuMacHost *host, uint32_t mode, int32_t *out) {
    if (!host) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    if (umeshu_host_session_set_scaling_mode(c.session, mode, c.rect) != 1) return 0;
    c.scaling = mode;
    if (out) memcpy(out, c.rect, sizeof(c.rect));
    c.commit();
    return 1;
}

int32_t umeshu_macos_host_map_pointer(const UmeshuMacHost *host, float x, float y, int32_t *cx, int32_t *cy) {
    if (!host || !cx || !cy || cx == cy || !std::isfinite(x) || !std::isfinite(y)) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    int32_t index;
    return umeshu_host_session_map_touch(c.session, x, y, cx, cy, &index);
}

int32_t umeshu_macos_host_set_upscaler_mode(UmeshuMacHost *host, uint32_t mode) {
    if (!host) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    if (!umeshu_display_damage_tracker_set_upscaler(c.tracker, mode)) return 0;
    c.mode = mode;
    return 1;
}

int32_t umeshu_macos_host_set_damage_overlay(UmeshuMacHost *host, int32_t enabled) {
    if (!host) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    if (c.hud != bool(enabled)) {
        c.hud = enabled;
        umeshu_display_damage_tracker_invalidate(c.tracker);
    }
    return 1;
}

int32_t umeshu_macos_host_set_dedup_enabled(UmeshuMacHost *host, int32_t enabled) {
    if (!host) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    c.dedup = enabled;
    return umeshu_display_damage_tracker_set_dedup(c.tracker, enabled);
}

int32_t umeshu_macos_host_get_stats(const UmeshuMacHost *host, umeshu_macos_stats *out) {
    if (!host || !out) return 0;
    std::lock_guard lock(host->display->mutex);
    *out = host->display->stats;
    return 1;
}

static int submit(UmeshuMacHost *host, Input in, uint32_t w, uint32_t h, const umeshu_dirty_rect *rects,
                  uint32_t count) {
    if (!host || !validSize(w, h) || in.pitch < w * 4 || (count && !rects) || count > UMESHU_MAX_DIRTY_RECTS)
        return -EINVAL;
    std::lock_guard lock(host->display->mutex);
    @autoreleasepool {
        try {
            return host->display->present(in, w, h);
        } catch (const std::bad_alloc &) {
            host->display->invalidate();
            return -ENOMEM;
        }
    }
}

int32_t umeshu_macos_host_present_rgba(UmeshuMacHost *host, const uint8_t *pixels, uint32_t w, uint32_t h,
                                       uint32_t stride, const umeshu_dirty_rect *rects, uint32_t count) {
    if (!pixels || stride < w || stride > INT_MAX / 4) return -EINVAL;
    return submit(host, {pixels, size_t(stride) * 4, nullptr, true}, w, h, rects, count);
}

int32_t umeshu_macos_host_present_iosurface(UmeshuMacHost *host, uint32_t sid, uint32_t w, uint32_t h,
                                            const umeshu_dirty_rect *rects, uint32_t count) {
    if (!host || !sid || !validSize(w, h)) return -EINVAL;
    IOSurfaceRef surface = IOSurfaceLookup(sid);
    if (!surface) return -ENOENT;
    int result = -EINVAL;
    auto fmt = IOSurfaceGetPixelFormat(surface);
    auto pitch = IOSurfaceGetBytesPerRow(surface);
    if ((fmt == 'BGRA' || fmt == 'RGBA') && IOSurfaceGetBytesPerElement(surface) == 4 &&
        IOSurfaceGetPlaneCount(surface) == 0 && IOSurfaceGetWidth(surface) == w &&
        IOSurfaceGetHeight(surface) == h && pitch <= IOSurfaceGetAllocSize(surface) / h)
        result = submit(host, {nullptr, pitch, surface, fmt == 'RGBA'}, w, h, rects, count);
    CFRelease(surface);
    return result;
}

@implementation UmeshuMetalView
- (BOOL)isFlipped {
    return YES;
}
- (BOOL)acceptsFirstResponder {
    return YES;
}

- (void)syncSize {
    CGFloat scale = self.window.backingScaleFactor ?: 1;
    NSSize size = self.bounds.size;
    umeshu_macos_host_set_view_size(_host, lround(size.width * scale), lround(size.height * scale), scale,
                                    nullptr);
}

- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    self.window.acceptsMouseMovedEvents = YES;
    [self syncSize];
}
- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    [self syncSize];
}
- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    [self syncSize];
}
- (void)setBoundsSize:(NSSize)size {
    [super setBoundsSize:size];
    [self syncSize];
}

- (void)pointer:(NSEvent *)event kind:(uint8_t)kind {
    NSPoint p = [self convertPointToBacking:[self convertPoint:event.locationInWindow fromView:nil]];
    int32_t x, y;
    if (!umeshu_macos_host_map_pointer(_host, p.x, p.y, &x, &y)) return;
    uint32_t code = 0;
    int value = 0;
    if (kind == UMESHU_INPUT_MOUSE_UP || kind == UMESHU_INPUT_MOUSE_DOWN) {
        code = event.buttonNumber == 0   ? UMESHU_MOUSE_LEFT
               : event.buttonNumber == 1 ? UMESHU_MOUSE_RIGHT
                                         : UMESHU_MOUSE_MIDDLE;
    } else if (kind == UMESHU_INPUT_MOUSE_WHEEL) {
        if (!event.scrollingDeltaY) return;
        value = event.scrollingDeltaY > 0 ? 120 : -120;
    }
    umeshu_macos_host_send_input(_host, kind, x, y, code, value);
}
- (void)mouseMoved:(NSEvent *)e {
    [self pointer:e kind:UMESHU_INPUT_POINTER_MOVE];
}
- (void)mouseDragged:(NSEvent *)e {
    [self mouseMoved:e];
}
- (void)rightMouseDragged:(NSEvent *)e {
    [self mouseMoved:e];
}
- (void)otherMouseDragged:(NSEvent *)e {
    [self mouseMoved:e];
}
- (void)mouseDown:(NSEvent *)e {
    [self.window makeFirstResponder:self];
    [self pointer:e kind:UMESHU_INPUT_MOUSE_DOWN];
}
- (void)rightMouseDown:(NSEvent *)e {
    [self mouseDown:e];
}
- (void)otherMouseDown:(NSEvent *)e {
    [self mouseDown:e];
}
- (void)mouseUp:(NSEvent *)e {
    [self pointer:e kind:UMESHU_INPUT_MOUSE_UP];
}
- (void)rightMouseUp:(NSEvent *)e {
    [self mouseUp:e];
}
- (void)otherMouseUp:(NSEvent *)e {
    [self mouseUp:e];
}
- (void)scrollWheel:(NSEvent *)e {
    [self pointer:e kind:UMESHU_INPUT_MOUSE_WHEEL];
}

- (void)key:(NSEvent *)e down:(BOOL)down {
    // macOS hardware key positions to Windows virtual-key codes.
    static const uint8_t vk[] = {
        'A', 'S',  'D', 'F',  'H',  'G',  'Z',  'X', 'C',  'V',  0,   'B',  'Q',  'W', 'E',  'R', 'Y', 'T', '1',
        '2', '3',  '4', '6',  '5',  0xbb, '9',  '7', 0xbd, '8',  '0', 0xdd, 'O',  'U', 0xdb, 'I', 'P', 13,  'L',
        'J', 0xde, 'K', 0xba, 0xdc, 0xbc, 0xbf, 'N', 'M',  0xbe, 9,   32,   0xc0, 8,   0,    27,  0,   0,   16,
        20,  18,   17,  16,   18,   17,   0,    0,   110,  0,    106, 0,    107,  0,   12,   0,   0,   0,   111,
        13,  0,    109, 0,    0,    0,    96,   97,  98,   99,   100, 101,  102,  103, 0,    104, 105, 0,   0,
        0,   116,  117, 118,  114,  119,  120,  0,   122,  0,    0,   0,    0,    0,   121,  0,   123, 0,   0,
        45,  36,   33,  46,   115,  35,   113,  34,  112,  37,   39,  40,   38};
    if (e.keyCode < sizeof(vk) && vk[e.keyCode])
        umeshu_macos_host_send_input(_host, down ? UMESHU_INPUT_KEY_DOWN : UMESHU_INPUT_KEY_UP, 0, 0,
                                     vk[e.keyCode], 0);
}
- (void)keyDown:(NSEvent *)e {
    [self key:e down:YES];
}
- (void)keyUp:(NSEvent *)e {
    [self key:e down:NO];
}
- (void)flagsChanged:(NSEvent *)e {
    NSEventModifierFlags mask;
    switch (e.keyCode) {
    case 56:
    case 60:
        mask = NSEventModifierFlagShift;
        break;
    case 58:
    case 61:
        mask = NSEventModifierFlagOption;
        break;
    case 59:
    case 62:
        mask = NSEventModifierFlagControl;
        break;
    default:
        return;
    }
    [self key:e down:(e.modifierFlags & mask) != 0];
}
@end

void *umeshu_macos_host_create_view(UmeshuMacHost *host, double w, double h) {
    if (!host || ![NSThread isMainThread] || !(w > 0 && h > 0 && w <= INT_MAX && h <= INT_MAX)) return nullptr;
    UmeshuMetalView *v = [[UmeshuMetalView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
    v.wantsLayer = YES;
    v.layer.backgroundColor = NSColor.blackColor.CGColor;
    CALayer *content = [CALayer layer];
    [v.layer addSublayer:content];
    umeshu_macos_host_attach_layer(host, (__bridge void *)content);
    {
        std::lock_guard lock(host->display->mutex);
        host->display->view = v;
    }
    v.host = host;
    [v syncSize];
    return (__bridge_retained void *)v;
}
