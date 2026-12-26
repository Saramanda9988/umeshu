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

using Source = texture2d<float, access::read>;

float4 readEdge(Source src, int2 p) {
    int2 last = int2(src.get_width(), src.get_height()) - 1;
    return src.read(uint2(clamp(p, int2(0), last)));
}

// A full dispatch uses a 2D grid. Sparse dispatches share one compact
// list of expanded input tiles across both passes.
uint2 tileOrigin(uint2 group, device const uint *tiles, uint cols) {
    if (!cols) return group;
    uint index = tiles[group.x];
    return uint2(index % cols, index / cols);
}

// FidelityFX FSR 1.0 EASU uses twice the green-weighted luma.
float luma(float4 c) {
    return dot(c.rgb, float3(0.5f, 1.0f, 0.5f));
}

// Estimate the gradient and its consistency on each axis. Opposing slopes
// cancel at the center of a thin line, reducing the filter's anisotropy.
float3 edge(float center, float2 left_top, float2 right_bottom) {
    float2 gradient = right_bottom - left_top;
    float2 slope = max(abs(center - left_top), abs(right_bottom - center));
    float2 strength = min(abs(gradient) / max(slope, float2(1e-6f)), float2(1.0f));
    return float3(gradient, dot(strength, strength));
}

struct Kernel {
    float2x2 transform;
    float lobe;
    float max_radius_sq;
};

Kernel makeKernel(float3 estimate) {
    float norm_sq = dot(estimate.xy, estimate.xy);
    float2 normal = norm_sq < 1.0f / 32768.0f ? float2(1.0f, 0.0f) : estimate.xy * rsqrt(norm_sq);
    float2 tangent = float2(-normal.y, normal.x);
    float strength = 0.25f * estimate.z * estimate.z;
    float stretch = 1.0f / max(abs(normal.x), abs(normal.y));
    float2 scale = mix(float2(1.0f), float2(stretch, 0.5f), float2(strength));
    float2x2 transform = transpose(float2x2(normal * scale.x, tangent * scale.y));
    float lobe = mix(0.5f, 0.21f, strength);
    return {transform, lobe, 1.0f / lobe};
}

void tap(thread float4 &sum, thread float &total, Kernel filter, float2 offset, float4 color) {
    float2 v = filter.transform * offset;
    float r2 = min(dot(v, v), filter.max_radius_sq);
    // Polynomial Lanczos2 approximation with an edge-dependent window.
    float base = 1.0f - 0.4f * r2;
    float window = 1.0f - filter.lobe * r2;
    float weight = (1.5625f * base * base - 0.5625f) * window * window;
    sum += weight * color;
    total += weight;
}

float4 easu(Source src, int2 dst) {
    float2 pos = float2(dst) * 0.5f - 0.25f;
    int2 p = int2(floor(pos));
    float2 t = fract(pos);

    // Twelve samples around the central f, g, j, k quad.
    //   b c
    // e f g h
    // i j k l
    //   n o
    float4 b = readEdge(src, p + int2( 0, -1));
    float4 c = readEdge(src, p + int2( 1, -1));
    float4 e = readEdge(src, p + int2(-1,  0));
    float4 f = readEdge(src, p);
    float4 g = readEdge(src, p + int2( 1,  0));
    float4 h = readEdge(src, p + int2( 2,  0));
    float4 i = readEdge(src, p + int2(-1,  1));
    float4 j = readEdge(src, p + int2( 0,  1));
    float4 k = readEdge(src, p + int2( 1,  1));
    float4 l = readEdge(src, p + int2( 2,  1));
    float4 n = readEdge(src, p + int2( 0,  2));
    float4 o = readEdge(src, p + int2( 1,  2));

    float lf = luma(f), lg = luma(g), lj = luma(j), lk = luma(k);
    float3 ef = edge(lf, float2(luma(e), luma(b)), float2(lg, lj));
    float3 eg = edge(lg, float2(lf, luma(c)), float2(luma(h), lk));
    float3 ej = edge(lj, float2(luma(i), lf), float2(lk, luma(n)));
    float3 ek = edge(lk, float2(lj, lg), float2(luma(l), luma(o)));
    Kernel filter = makeKernel(mix(mix(ef, eg, float3(t.x)), mix(ej, ek, float3(t.x)), float3(t.y)));

    float4 sum = float4(0.0f);
    float total = 0.0f;
    tap(sum, total, filter, float2( 0, -1) - t, b);
    tap(sum, total, filter, float2( 1, -1) - t, c);
    tap(sum, total, filter, float2(-1,  0) - t, e);
    tap(sum, total, filter, float2( 0,  0) - t, f);
    tap(sum, total, filter, float2( 1,  0) - t, g);
    tap(sum, total, filter, float2( 2,  0) - t, h);
    tap(sum, total, filter, float2(-1,  1) - t, i);
    tap(sum, total, filter, float2( 0,  1) - t, j);
    tap(sum, total, filter, float2( 1,  1) - t, k);
    tap(sum, total, filter, float2( 2,  1) - t, l);
    tap(sum, total, filter, float2( 0,  2) - t, n);
    tap(sum, total, filter, float2( 1,  2) - t, o);

    float4 lo = min(min(f, g), min(j, k));
    float4 hi = max(max(f, g), max(j, k));
    return clamp(sum / max(total, 1e-6f), lo, hi);
}

kernel void fsr1_easu_2x(Source src [[texture(0)]],
        texture2d<float, access::write> dst [[texture(1)]],
        device const uint *tiles [[buffer(0)]], constant uint &cols [[buffer(1)]],
        uint2 group [[threadgroup_position_in_grid]], uint2 tid [[thread_position_in_threadgroup]]) {
    uint2 q = tileOrigin(group, tiles, cols) * 16u + tid;
    if (q.x >= dst.get_width() || q.y >= dst.get_height()) return;
    dst.write(easu(src, int2(q)), q);
}

float4 rcas(Source src, int2 p) {
    float4 center = readEdge(src, p);
    float3 top = readEdge(src, p + int2(0, -1)).rgb;
    float3 left = readEdge(src, p + int2(-1, 0)).rgb;
    float3 right = readEdge(src, p + int2(1, 0)).rgb;
    float3 bottom = readEdge(src, p + int2(0, 1)).rgb;

    // Bound the negative lobe against both black and white for each channel.
    float3 lo = min(min(top, bottom), min(left, right));
    float3 hi = max(max(top, bottom), max(left, right));
    float3 black = min(lo, center.rgb) / max(4.0f * hi, float3(1e-6f));
    float3 white = (1.0f - max(hi, center.rgb)) / max(4.0f * (1.0f - lo), float3(1e-6f));
    float3 limit = min(black, white);

    // FidelityFX RCAS uses the most restrictive channel for all three.
    // Zero stops selects maximum sharpening. The host default is 0.2 stops.
    const float stops = 0.2f;
    float lobe = -clamp(min(limit.r, min(limit.g, limit.b)), 0.0f, 0.1875f) * exp2(-stops);
    float3 rgb = (center.rgb + lobe * (top + bottom + left + right)) / (1.0f + 4.0f * lobe);
    return float4(clamp(rgb, float3(0.0f), float3(1.0f)), center.a);
}

kernel void fsr1_rcas_2x(Source src [[texture(0)]],
        texture2d<float, access::write> dst [[texture(1)]],
        device const uint *tiles [[buffer(0)]], constant uint &cols [[buffer(1)]],
        uint2 group [[threadgroup_position_in_grid]], uint2 tid [[thread_position_in_threadgroup]]) {
    uint2 q = tileOrigin(group, tiles, cols) * 16u + tid;
    if (q.x >= dst.get_width() || q.y >= dst.get_height()) return;
    dst.write(rcas(src, int2(q)), q);
}

float luminance(Source src, int2 p) {
    return dot(readEdge(src, p).rgb, float3(0.2126f, 0.7152f, 0.0722f));
}

kernel void anime4k_fast_luma(Source src [[texture(0)]],
        texture2d<float, access::write> dst [[texture(1)]],
        device const uint *tiles [[buffer(0)]], constant uint &cols [[buffer(1)]],
        uint2 group [[threadgroup_position_in_grid]], uint2 tid [[thread_position_in_threadgroup]]) {
    uint2 q = tileOrigin(group, tiles, cols) * 8u + tid;
    if (q.x >= dst.get_width() || q.y >= dst.get_height()) return;
    int2 p = int2(q);
    float tl = luminance(src, p + int2(-1, -1));
    float tc = luminance(src, p + int2( 0, -1));
    float tr = luminance(src, p + int2( 1, -1));
    float ml = luminance(src, p + int2(-1,  0));
    float mr = luminance(src, p + int2( 1,  0));
    float bl = luminance(src, p + int2(-1,  1));
    float bc = luminance(src, p + int2( 0,  1));
    float br = luminance(src, p + int2( 1,  1));

    float gx = (tr - tl) + 2.0f * (mr - ml) + (br - bl);
    float gy = (bl - tl) + 2.0f * (bc - tc) + (br - tr);
    dst.write(float4(luminance(src, p), gx, gy, length(float2(gx, gy))), q);
}

float2 restoreLine(Source grad, int2 p, float2 t) {
    float4 a = readEdge(grad, p);
    float4 b = readEdge(grad, p + int2(1, 0));
    float4 c = readEdge(grad, p + int2(0, 1));
    float4 d = readEdge(grad, p + int2(1, 1));
    float4 g = mix(mix(a, b, float4(t.x)), mix(c, d, float4(t.x)), float4(t.y));

    // Opposing Sobel vectors cancel at corners and stroke centers. Divide by
    // the interpolated magnitude to attenuate the shift at those points.
    float2 normal = g.yz / max(g.w, 1e-5f);
    float strength = smoothstep(0.08f, 1.5f, g.w);
    float low = min(min(a.x, b.x), min(c.x, d.x));
    float high = max(max(a.x, b.x), max(c.x, d.x));
    float contrast = (g.x - low) / max(high - low, 1e-5f) - 0.5f;

    // A dark stroke has a weaker gradient at its core than on its flanks.
    // Bias the sampling position toward the bright side there, then steepen
    // the transition on both sides without crossing the enclosing texels.
    float2 slope = float2(mix(b.w - a.w, d.w - c.w, t.y),
                          mix(c.w - a.w, d.w - b.w, t.x));
    float thinning = smoothstep(0.0f, 2.0f, dot(slope, normal));
    float shift = (0.32f * contrast + 0.06f * thinning) * strength;
    return clamp(t + normal * shift, float2(0.0f), float2(1.0f));
}

float4 catmullRom(float t) {
    float t2 = t * t;
    float t3 = t2 * t;
    return 0.5f * float4(-t + 2.0f * t2 - t3,
                         2.0f - 5.0f * t2 + 3.0f * t3,
                         t + 4.0f * t2 - 3.0f * t3,
                         t3 - t2);
}

float4 upscale(Source src, Source grad, int2 dst) {
    float2 pos = float2(dst) * 0.5f - 0.25f;
    int2 p = int2(floor(pos));
    float2 t = restoreLine(grad, p, fract(pos));
    float4 wx = catmullRom(t.x);
    float4 wy = catmullRom(t.y);

    float4 sum = float4(0.0f);
    float4 lo = float4(1.0f);
    float4 hi = float4(0.0f);
    for (int y = 0; y < 4; ++y) {
        float4 row = float4(0.0f);
        for (int x = 0; x < 4; ++x) {
            float4 color = readEdge(src, p + int2(x - 1, y - 1));
            row += color * wx[x];
            if (x >= 1 && x <= 2 && y >= 1 && y <= 2) {
                lo = min(lo, color);
                hi = max(hi, color);
            }
        }
        sum += row * wy[y];
    }
    return clamp(sum, lo, hi);
}

kernel void anime4k_fast_upscale_2x(Source src [[texture(0)]],
        texture2d<float, access::write> dst [[texture(1)]],
        Source grad [[texture(2)]],
        device const uint *tiles [[buffer(0)]], constant uint &cols [[buffer(1)]],
        uint2 group [[threadgroup_position_in_grid]], uint2 tid [[thread_position_in_threadgroup]]) {
    uint2 q = tileOrigin(group, tiles, cols) * 16u + tid;
    if (q.x >= dst.get_width() || q.y >= dst.get_height()) return;
    dst.write(upscale(src, grad, int2(q)), q);
}

kernel void present_copy_overlay(Source src [[texture(0)]],
        texture2d<float, access::write> dst [[texture(1)]],
        device const uchar *mask [[buffer(0)]], constant uint4 &args [[buffer(1)]],
        uint2 localPos [[thread_position_in_grid]]) {
    uint2 p = localPos + args.xy;
    float4 c = src.read(p);
    uint side = args.z;
    if (side) {
        uint2 edge = p % side;
        if (mask[(p.y / side) * args.w + p.x / side] &&
            (any(edge == 0u) || any(edge == side - 1) || p.x + 1 == src.get_width() ||
             p.y + 1 == src.get_height()))
            c = float4(1, 0, 0, 1);
    }
    dst.write(c, p);
}
)MSL";

using Rect = umeshu_display_rect;

Rect unite(Rect a, Rect b) {
    if (!a.width || !a.height) return b;
    if (!b.width || !b.height) return a;
    auto x = std::min(a.x, b.x), y = std::min(a.y, b.y);
    return {x, y, std::max(a.x + a.width, b.x + b.width) - x,
            std::max(a.y + a.height, b.y + b.height) - y};
}

struct Surface {
    Rect borders{};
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
    id<MTLTexture> retained_upscaled = nil, intermediate = nil;
    id<MTLComputePipelineState> easu = nil, rcas = nil, luma = nil, anime = nil;
    id<MTLBuffer> mask = nil, active = nil;

    bool init() {
        device = MTLCreateSystemDefaultDevice();
        if (!device) return false;
        NSError *error = nil;
        id<MTLLibrary> lib = [device newLibraryWithSource:@(shaders) options:nil error:&error];
        auto pipeline = [&](NSString *name) -> id<MTLComputePipelineState> {
            id<MTLFunction> fn = [lib newFunctionWithName:name];
            return fn ? [device newComputePipelineStateWithFunction:fn error:&error] : nil;
        };
        diff = pipeline(@"tile_diff_8x8");
        copy = pipeline(@"present_copy_overlay");
        easu = pipeline(@"fsr1_easu_2x");
        rcas = pipeline(@"fsr1_rcas_2x");
        luma = pipeline(@"anime4k_fast_luma");
        anime = pipeline(@"anime4k_fast_upscale_2x");
        queue = [device newCommandQueue];
        if (error) NSLog(@"Umeshu Metal: %@", error);
        return diff && copy && easu && rcas && luma && anime && queue;
    }

    id<MTLTexture> texture(uint32_t w, uint32_t h, MTLPixelFormat format, MTLTextureUsage usage,
                           IOSurfaceRef surface = nullptr) {
        auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                       width:w
                                                                      height:h
                                                                   mipmapped:NO];
        desc.usage = usage;
        desc.storageMode =
            surface || (format == MTLPixelFormatRGBA8Unorm && usage == MTLTextureUsageShaderRead)
                ? MTLStorageModeShared : MTLStorageModePrivate;
        if (surface) return [device newTextureWithDescriptor:desc iosurface:surface plane:0];
        return [device newTextureWithDescriptor:desc];
    }

    bool prepare(uint32_t w, uint32_t h, uint32_t ow, uint32_t oh, uint32_t mode, size_t count) {
        constexpr auto rw = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        if (!prev_input_texture) {
            prev_input_texture = texture(w, h, MTLPixelFormatRGBA8Unorm, rw);
            mask = [device newBufferWithLength:count options:MTLResourceStorageModeShared];
            active = [device newBufferWithLength:count * sizeof(uint32_t) options:MTLResourceStorageModeShared];
        }
        if (!prev_input_texture || !mask || !active) return false;
        if (!retained_upscaled) {
            // At 1x the clean snapshot is already the presentation source.
            retained_upscaled = mode ? texture(ow, oh, MTLPixelFormatRGBA8Unorm, rw) : prev_input_texture;
            if (mode == UMESHU_DISPLAY_UPSCALER_FSR1)
                intermediate = texture(ow, oh, MTLPixelFormatRGBA8Unorm, rw);
            else if (mode == UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST)
                intermediate = texture(w, h, MTLPixelFormatRGBA16Float, rw);
        }
        return retained_upscaled && (!mode || intermediate);
    }

    bool finish(id<MTLCommandBuffer> cmd) {
        [cmd commit];
        [cmd waitUntilCompleted];
        return cmd.status == MTLCommandBufferStatusCompleted;
    }

    bool compare(id<MTLTexture> input, uint32_t cols, uint32_t rows) {
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        if (!enc) return false;
        [enc setComputePipelineState:diff];
        [enc setTexture:input atIndex:0];
        [enc setTexture:prev_input_texture atIndex:1];
        [enc setBuffer:mask offset:0 atIndex:0];
        [enc dispatchThreads:MTLSizeMake(cols, rows, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        [enc endEncoding];
        return finish(cmd);
    }

    // Bit 0 marks original damage. Bit 1 marks tiles in the dispatch list
    // so only original changes propagate and every tile is dispatched once.
    uint32_t expandTiles(uint32_t cols, uint32_t rows, uint32_t radius) {
        auto bits = static_cast<uint8_t *>(mask.contents);
        auto indices = static_cast<uint32_t *>(active.contents);
        uint32_t count = 0;
        for (uint32_t y = 0; y < rows; ++y) {
            for (uint32_t x = 0; x < cols; ++x) {
                if (!(bits[y * cols + x] & 1)) continue;
                for (auto j = y - std::min(y, radius); j <= std::min(y + radius, rows - 1); ++j) {
                    for (auto i = x - std::min(x, radius); i <= std::min(x + radius, cols - 1); ++i) {
                        auto index = j * cols + i;
                        if (bits[index] & 2) continue;
                        bits[index] |= 2;
                        indices[count++] = index;
                    }
                }
            }
        }
        return count;
    }

    bool copyRegion(id<MTLCommandBuffer> cmd, id<MTLTexture> src, id<MTLTexture> dst, Rect r,
                    uint32_t side = 0, uint32_t cols = 0) {
        if (!r.width || !r.height) return true;
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        if (!enc) return false;
        uint32_t args[] = {r.x, r.y, side, cols};
        [enc setComputePipelineState:copy];
        [enc setTexture:src atIndex:0];
        [enc setTexture:dst atIndex:1];
        [enc setBuffer:mask offset:0 atIndex:0];
        [enc setBytes:args length:sizeof(args) atIndex:1];
        [enc dispatchThreads:MTLSizeMake(r.width, r.height, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        [enc endEncoding];
        return true;
    }

    bool render(id<MTLTexture> input, Surface &slot, const umeshu_display_decision &plan,
                uint32_t cols, uint32_t rows, uint32_t mode, bool hud, Rect r) {
        const bool full = plan.action == UMESHU_DISPLAY_ACTION_FULL_FRAME;
        uint32_t count = 0;
        if (full && hud) memset(mask.contents, 1, cols * rows);
        if (!full && mode) count = expandTiles(cols, rows, plan.expand_radius_tiles);
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        if (input && !copyRegion(cmd, input, prev_input_texture, plan.input_damage)) return false;

        // Separate serial encoders keep tracked texture writes visible to the
        // following pass without additional CPU waits.
        if (mode && (full || count)) {
            auto groups = full ? MTLSizeMake(cols, rows, 1) : MTLSizeMake(count, 1, 1);
            uint32_t sparseCols = full ? 0 : cols;
            auto pass = [&](id<MTLComputePipelineState> pipeline, id<MTLTexture> src, id<MTLTexture> dst,
                            uint32_t side) {
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                if (!enc) return false;
                [enc setComputePipelineState:pipeline];
                [enc setTexture:src atIndex:0];
                [enc setTexture:dst atIndex:1];
                if (pipeline == anime) [enc setTexture:intermediate atIndex:2];
                [enc setBuffer:active offset:0 atIndex:0];
                [enc setBytes:&sparseCols length:sizeof(sparseCols) atIndex:1];
                [enc dispatchThreadgroups:groups threadsPerThreadgroup:MTLSizeMake(side, side, 1)];
                [enc endEncoding];
                return true;
            };
            if (mode == UMESHU_DISPLAY_UPSCALER_FSR1) {
                if (!pass(easu, prev_input_texture, intermediate, 16) ||
                    !pass(rcas, intermediate, retained_upscaled, 16)) return false;
            } else if (!pass(luma, prev_input_texture, intermediate, 8) ||
                       !pass(anime, prev_input_texture, retained_upscaled, 16)) return false;
        }

        // The tracker accounts for clean pixel history. Restore any old HUD
        // in this slot and include borders beyond the filter's pixel radius.
        r = unite(r, slot.borders);
        slot.borders = {};
        const uint32_t side = tile * plan.scale_factor;
        if (hud) {
            if (full) {
                slot.borders = {0, 0, uint32_t(slot.texture.width), uint32_t(slot.texture.height)};
            } else {
                const auto bits = static_cast<const uint8_t *>(mask.contents);
                for (uint32_t i = 0; i < cols * rows; ++i) {
                    if (bits[i]) slot.borders = unite(slot.borders, {i % cols * side, i / cols * side, side, side});
                }
                slot.borders.width = std::min(slot.borders.width, uint32_t(slot.texture.width) - slot.borders.x);
                slot.borders.height = std::min(slot.borders.height, uint32_t(slot.texture.height) - slot.borders.y);
            }
            r = unite(r, slot.borders);
        }
        return copyRegion(cmd, retained_upscaled, slot.texture, r, hud ? side : 0, cols) && finish(cmd);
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

    void resetOutputs() {
        pool = {};
        gpu.retained_upscaled = gpu.intermediate = nil;
    }

    void resize(uint32_t w, uint32_t h) {
        if (w == stats.content_width && h == stats.content_height) return;
        stats.content_width = w;
        stats.content_height = h;
        umeshu_host_session_set_content_size(session, w, h);
        umeshu_host_session_set_view_size(session, viewW, viewH, rect);
        umeshu_display_damage_tracker_reconfigure(tracker, w, h, stats.metal_active ? mode : 0, dedup);
        resetOutputs();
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

    id<MTLTexture> importMetal(Input in, uint32_t w, uint32_t h) {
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

    int fallback(Input in, uint32_t w, uint32_t h, bool retained) {
        invalidate();
        resetOutputs();
        stats.metal_active = 0;
        gpu = {};
        umeshu_display_damage_tracker_set_upscaler(tracker, UMESHU_DISPLAY_UPSCALER_OFF);
        // Keep the current layer contents if a paused refresh fails. The next
        // complete producer frame can seed the CPU snapshot.
        return retained ? -EIO : present(in, w, h);
    }

    int present(Input in, uint32_t w, uint32_t h, bool retained = false) {
        resize(w, h);
        uint32_t ow, oh;
        if (!umeshu_display_damage_tracker_output_size(tracker, &ow, &oh)) return -EINVAL;
        if (stats.metal_active && (ow > 16384 || oh > 16384)) return fallback(in, w, h, retained);
        if (!bitmap) {
            for (auto &slot : pool) {
                if (slot.image || slot.allocate(ow, oh)) continue;
                if (stats.metal_active) return fallback(in, w, h, retained);
                pool = {};
                bitmap = true;
                break;
            }
        }
        const uint32_t cols = (w + 7) / 8, rows = (h + 7) / 8;
        id<MTLTexture> input = nil;
        if (stats.metal_active) {
            if (!gpu.prepare(w, h, ow, oh, mode, cols * rows)) return fallback(in, w, h, retained);
            if (!retained) {
                input = importMetal(in, w, h);
                if (!input || (valid && !gpu.compare(input, cols, rows))) return fallback(in, w, h, false);
            }
            if (!valid || retained) memset(gpu.mask.contents, 1, cols * rows);
        } else if (!cpuDiff(in, w, h, cols)) {
            invalidate();
            return -EIO;
        }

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
        auto r = plan.output_copy_rect;
        if (!bitmap && IOSurfaceIsInUse(slot.ref())) {
            if (!slot.allocate(ow, oh)) {
                if (stats.metal_active) return fallback(in, w, h, retained);
                invalidate();
                return -ENOMEM;
            }
            r = {0, 0, ow, oh};
        }
        if (stats.metal_active) {
            if (!slot.texture)
                slot.texture = gpu.texture(ow, oh, MTLPixelFormatBGRA8Unorm, MTLTextureUsageShaderWrite,
                                           slot.ref());
            if (!slot.texture || !gpu.render(input, slot, plan, cols, rows, mode, hud, r))
                return fallback(in, w, h, retained);
        } else if (hud) {
            r = {0, 0, w, h};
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
    if (c.mode == mode) return 1;
    if (!umeshu_display_damage_tracker_set_upscaler(c.tracker, mode)) return 0;
    c.mode = mode;
    if (!c.stats.metal_active) {
        // The CPU fallback always presents the original resolution.
        umeshu_display_damage_tracker_set_upscaler(c.tracker, UMESHU_DISPLAY_UPSCALER_OFF);
        return 1;
    }
    c.resetOutputs();
    if (c.valid) {
        @autoreleasepool {
            return c.present({}, c.stats.content_width, c.stats.content_height, true) == 1;
        }
    }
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
