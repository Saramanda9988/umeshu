#include "umeshu_macos_popup.hpp"
#include "frame_policy.hpp"
#include "../../../../crates/umeshu-display/cpp/damage_regions.hpp"
#include "umeshu_macos_cpu.hpp"
#include "adaptive_passthrough.hpp"
#import <IOSurface/IOSurface.h>
#import <IOKit/hidsystem/IOLLEvent.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits.h>
#include <unistd.h>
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
                          device atomic_uint *mask [[buffer(0)]],
                          constant uint2 &origin [[buffer(1)]],
                          uint2 localPos [[thread_position_in_grid]]) {
    uint2 t = origin + localPos;
    uint2 size(src.get_width(), src.get_height());
    uint2 end = min(size, (t+1u)*8u);
    bool dirty = false;
    for (uint y=t.y*8; y<end.y && !dirty; y++)
        for (uint x=t.x*8; x<end.x; x++)
            if (any(src.read(uint2(x,y)) != prev.read(uint2(x,y)))) { dirty=true; break; }
    uint bit = t.y*((size.x+7)/8)+t.x;
    if (dirty) atomic_fetch_or_explicit(mask + bit/32, 1u << (bit%32), memory_order_relaxed);
}

// Each disjoint damage rectangle owns its destination tiles. Gather from
// the immutable bitmap so neighbouring changes never append duplicates.
kernel void expand_tiles(device const uint *mask [[buffer(0)]],
                         device uint *tiles [[buffer(1)]],
                         device atomic_uint *groups [[buffer(2)]],
                         constant uint4 &grid [[buffer(3)]],
                         constant uint &radius [[buffer(4)]],
                         uint2 localPos [[thread_position_in_grid]]) {
    uint2 t = grid.xy + localPos;
    uint2 start = t - min(t, uint2(radius));
    uint2 end = min(t + radius + 1u, grid.zw);
    for (uint y = start.y; y < end.y; ++y)
        for (uint x = start.x; x < end.x; ++x) {
            uint bit = y * grid.z + x;
            if (mask[bit/32] & (1u << (bit%32))) {
                uint index = atomic_fetch_add_explicit(groups, 1u, memory_order_relaxed);
                tiles[index] = t.y * grid.z + t.x;
                return;
            }
        }
}

using Source = texture2d<float, access::read>;

float4 readEdge(Source src, int2 p) {
    int2 last = int2(src.get_width(), src.get_height()) - 1;
    return src.read(uint2(clamp(p, int2(0), last)));
}

// A full dispatch uses a 2D grid. Sparse dispatches share one compact
// list of expanded input tiles across all passes.
uint2 tileOrigin(uint2 group, device const uint *tiles, uint cols) {
    if (!cols) return group;
    uint index = tiles[group.x];
    return uint2(index % cols, index / cols);
}

float4 reflected(Source src, int2 p) {
    int2 last = int2(src.get_width(), src.get_height()) - 1;
    return src.read(uint2(last - int2(abs(last - int2(abs(p))))));
}

float peak(float4 v) {
    return max(max(v.x, v.y), max(v.z, v.w));
}

float4 resolveDither(Source src, int2 p) {
    float4 c = src.read(uint2(p));
    if (src.get_width() < 2u || src.get_height() < 2u) return c;
    float4 n = reflected(src, p + int2(0,-1));
    float4 s = reflected(src, p + int2(0,1));
    float4 w = reflected(src, p + int2(-1,0));
    float4 e = reflected(src, p + int2(1,0));
    float4 other = (n + s + w + e) * 0.25f;
    float contrast = peak(float4(abs(c.rgb - other.rgb), 0.0f));
    if (contrast <= 1.0f/255.0f || abs(other.a - c.a) > 0.5f/255.0f) return c;
    float error = peak(max(max(abs(n - other), abs(s - other)), max(abs(w - other), abs(e - other))));
    if (error >= 0.25f * contrast) return c;
    float4 nw = reflected(src, p + int2(-1,-1));
    float4 ne = reflected(src, p + int2(1,-1));
    float4 sw = reflected(src, p + int2(-1,1));
    float4 se = reflected(src, p + int2(1,1));
    error = max(error, peak(max(max(abs(nw - c), abs(ne - c)), max(abs(sw - c), abs(se - c)))));
    if (error >= 0.25f * contrast) return c;
    // Confirm repetition beyond the diagonals to reject thin X strokes.
    if (p.x >= 2) error = max(error, peak(abs(reflected(src, p + int2(-2,0)) - c)));
    if (p.y >= 2) error = max(error, peak(abs(reflected(src, p + int2(0,-2)) - c)));
    if (p.x+2 < int(src.get_width())) error = max(error, peak(abs(reflected(src, p + int2(2,0)) - c)));
    if (p.y+2 < int(src.get_height())) error = max(error, peak(abs(reflected(src, p + int2(0,2)) - c)));
    float confidence = 1.0f - smoothstep(0.05f, 0.25f, error / contrast);
    confidence *= smoothstep(1.0f/255.0f, 5.0f/255.0f, contrast);
    return float4(mix(c.rgb, other.rgb, float3(0.5f * confidence)), c.a);
}

kernel void dedither_tiles(Source src [[texture(0)]],
        texture2d<float, access::write> dst [[texture(1)]],
        device const uint *tiles [[buffer(0)]], constant uint &cols [[buffer(1)]],
        uint2 group [[threadgroup_position_in_grid]], uint2 tid [[thread_position_in_threadgroup]]) {
    uint2 q = tileOrigin(group, tiles, cols) * 8u + tid;
    if (q.x < dst.get_width() && q.y < dst.get_height()) dst.write(resolveDither(src, int2(q)), q);
}

float3 treatment(float3 rgb, uint2 p, uint style) {
    if (style == 1u) {
        float3 grille(0.955f);
        grille[p.x % 3u] = 1.07f;
        float scan = (p.y & 1u) == 0u ? 1.035f : 0.935f;
        return rgb * grille * scan * float3(1.025f, 1.0f, 0.965f);
    }
    if (style == 2u) {
        float3 backlight = rgb * float3(0.935f, 0.95f, 0.965f) + float3(0.034f, 0.038f, 0.045f);
        float3 subpixel(1.0f);
        subpixel[p.x % 3u] = 0.972f;
        return backlight * subpixel * (p.y % 3u == 2u ? 0.976f : 1.0f);
    }
    if (style == 3u) {
        float3 paper(0.955f, 0.902f, 0.807f), ink(0.047f, 0.039f, 0.032f);
        return mix(ink, paper, rgb + 0.12f * rgb * (1.0f - rgb) * (2.0f * rgb - 1.0f));
    }
    return rgb;
}

kernel void display_style_tiles(Source src [[texture(0)]],
        texture2d<float, access::read_write> dst [[texture(1)]],
        device const uint *tiles [[buffer(0)]], constant uint &cols [[buffer(1)]],
        constant uint &style [[buffer(2)]], uint2 group [[threadgroup_position_in_grid]],
        uint2 tid [[thread_position_in_threadgroup]], uint2 side [[threads_per_threadgroup]]) {
    uint2 p = tileOrigin(group, tiles, cols) * side + tid;
    if (p.x >= dst.get_width() || p.y >= dst.get_height()) return;
    // Only 2x has freshly upscaled pixels in the destination.
    float4 c = side.x == 8u ? src.read(p) : dst.read(p);
    dst.write(float4(treatment(c.rgb, p, style), c.a), p);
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

kernel void snapshot_tiles(Source src [[texture(0)]],
        texture2d<float, access::write> dst [[texture(1)]],
        device const uint *tiles [[buffer(0)]], constant uint &cols [[buffer(1)]],
        uint2 group [[threadgroup_position_in_grid]], uint2 tid [[thread_position_in_threadgroup]]) {
    uint2 q = tileOrigin(group, tiles, cols) * 8u + tid;
    if (q.x < dst.get_width() && q.y < dst.get_height()) dst.write(src.read(q), q);
}

kernel void bilinear_2x(Source src [[texture(0)]],
        texture2d<float, access::write> dst [[texture(1)]],
        device const uint *tiles [[buffer(0)]], constant uint &cols [[buffer(1)]],
        uint2 group [[threadgroup_position_in_grid]], uint2 tid [[thread_position_in_threadgroup]]) {
    uint2 q = tileOrigin(group, tiles, cols) * 16u + tid;
    if (q.x >= dst.get_width() || q.y >= dst.get_height()) return;
    // Pixel centres lie a quarter texel from the nearest input. Round
    // once, in byte space, including half-way cases and alpha.
    int2 p = int2(q / 2u);
    int2 d = int2(q % 2u) * 2 - 1;
    float4 sum = 9.0f * readEdge(src, p) + 3.0f * (readEdge(src, p + int2(d.x, 0)) +
                 readEdge(src, p + int2(0, d.y))) + readEdge(src, p + d);
    dst.write(floor(round(sum * 255.0f) / 16.0f + 0.5f) / 255.0f, q);
}

kernel void present_copy(Source src [[texture(0)]],
        texture2d<float, access::write> dst [[texture(1)]],
        constant uint2 &origin [[buffer(0)]], uint2 localPos [[thread_position_in_grid]]) {
    uint2 p = localPos + origin;
    dst.write(src.read(p), p);
}

kernel void overlay_tiles(texture2d<float, access::write> dst [[texture(1)]],
        device const uint *tiles [[buffer(0)]], constant uint &cols [[buffer(1)]],
        uint2 group [[threadgroup_position_in_grid]], uint2 tid [[thread_position_in_threadgroup]],
        uint2 side [[threads_per_threadgroup]]) {
    uint2 q = tileOrigin(group, tiles, cols) * side + tid;
    uint2 size(dst.get_width(), dst.get_height());
    if (all(q < size) && (any(tid == 0u) || any(tid+1u == side) || any(q+1u == size)))
        dst.write(float4(1, 0, 0, 1), q);
}
)MSL";

using Rect = umeshu_display_rect;
using umeshu_display::DamageRegions;

struct Regions {
    std::array<Rect, UMESHU_DISPLAY_MAX_DAMAGE_RECTS> rects{};
    size_t count = 0;

    Regions() = default;
    Regions(UmeshuDisplayDamageTracker *tracker, bool copies) {
        count = umeshu_display_plan_output_damage_rects(tracker, copies, rects.data(), rects.size());
    }
    void full(uint32_t w, uint32_t h) {
        count = 1;
        rects[0] = {0, 0, w, h};
    }
    const Rect *begin() const { return rects.data(); }
    const Rect *end() const { return begin() + count; }
};

struct Surface {
    Regions borders;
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

struct Effects {
    bool dedither = false;
    uint32_t style = UMESHU_DISPLAY_STYLE_NONE;
    bool active() const { return dedither || style != UMESHU_DISPLAY_STYLE_NONE; }
};

struct Metal {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> diff = nil, copy = nil, expand = nil, snapshot = nil;
    id<MTLComputePipelineState> bilinear = nil, overlay = nil;
    id<MTLComputePipelineState> dedither = nil, displayStyle = nil;
    id<MTLTexture> filtered = nil;
    id<MTLTexture> prev_input_texture = nil, upload = nil;
    id<MTLTexture> retained_upscaled = nil, intermediate = nil;
    id<MTLComputePipelineState> easu = nil, rcas = nil, luma = nil, anime = nil;
    id<MTLBuffer> mask = nil, active = nil, indirect = nil;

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
        copy = pipeline(@"present_copy");
        expand = pipeline(@"expand_tiles");
        snapshot = pipeline(@"snapshot_tiles");
        dedither = pipeline(@"dedither_tiles");
        displayStyle = pipeline(@"display_style_tiles");
        bilinear = pipeline(@"bilinear_2x");
        overlay = pipeline(@"overlay_tiles");
        easu = pipeline(@"fsr1_easu_2x");
        rcas = pipeline(@"fsr1_rcas_2x");
        luma = pipeline(@"anime4k_fast_luma");
        anime = pipeline(@"anime4k_fast_upscale_2x");
        queue = [device newCommandQueue];
        if (error) NSLog(@"Umeshu Metal: %@", error);
        return diff && copy && expand && snapshot && dedither && displayStyle && bilinear && overlay &&
               easu && rcas && luma && anime && queue;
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

    bool prepare(uint32_t w, uint32_t h, uint32_t ow, uint32_t oh, uint32_t mode, Effects fx, size_t count) {
        constexpr auto rw = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        if (!prev_input_texture) {
            prev_input_texture = texture(w, h, MTLPixelFormatRGBA8Unorm, rw);
            mask = [device newBufferWithLength:((count + 31) / 32) * sizeof(uint32_t)
                                       options:MTLResourceStorageModeShared];
            indirect = [device newBufferWithLength:sizeof(MTLDispatchThreadgroupsIndirectArguments)
                                           options:MTLResourceStorageModeShared];
            active = [device newBufferWithLength:count * sizeof(uint32_t) options:MTLResourceStorageModePrivate];
        }
        if (!prev_input_texture || !mask || !active || !indirect) return false;
        if (!retained_upscaled) {
            filtered = fx.dedither ? texture(w, h, MTLPixelFormatRGBA8Unorm, rw) : prev_input_texture;
            retained_upscaled = (mode || fx.style) ? texture(ow, oh, MTLPixelFormatRGBA8Unorm, rw) : filtered;
            if (mode == UMESHU_DISPLAY_UPSCALER_FSR1)
                intermediate = texture(ow, oh, MTLPixelFormatRGBA8Unorm, rw);
            else if (mode == UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST)
                intermediate = texture(w, h, MTLPixelFormatRGBA16Float, rw);
        }
        return filtered && retained_upscaled && (!mode || intermediate);
    }

    bool finish(id<MTLCommandBuffer> cmd) {
        [cmd commit];
        [cmd waitUntilCompleted];
        return cmd.status == MTLCommandBufferStatusCompleted;
    }

    bool compare(id<MTLTexture> input, const DamageRegions &regions) {
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        if (!enc) return false;
        memset(mask.contents, 0, mask.length);
        [enc setComputePipelineState:diff];
        [enc setTexture:input atIndex:0];
        [enc setTexture:prev_input_texture atIndex:1];
        [enc setBuffer:mask offset:0 atIndex:0];
        for (auto r : regions) {
            uint32_t origin[] = {r.x / tile, r.y / tile};
            [enc setBytes:origin length:sizeof(origin) atIndex:1];
            [enc dispatchThreads:MTLSizeMake((r.width + tile - 1) / tile, (r.height + tile - 1) / tile, 1)
                   threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        }
        [enc endEncoding];
        return finish(cmd);
    }

    bool expandTiles(id<MTLCommandBuffer> cmd, const Regions &damage, uint32_t cols, uint32_t rows,
                     uint32_t side, uint32_t radius) {
        // finish() fences the last use before either shared buffer is reset.
        MTLDispatchThreadgroupsIndirectArguments groups{{0, 1, 1}};
        memcpy(indirect.contents, &groups, sizeof(groups));
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        if (!enc) return false;
        [enc setComputePipelineState:expand];
        [enc setBuffer:mask offset:0 atIndex:0];
        [enc setBuffer:active offset:0 atIndex:1];
        [enc setBuffer:indirect offset:0 atIndex:2];
        [enc setBytes:&radius length:sizeof(radius) atIndex:4];
        for (auto r : damage) {
            uint32_t grid[] = {r.x / side, r.y / side, cols, rows};
            [enc setBytes:grid length:sizeof(grid) atIndex:3];
            [enc dispatchThreads:MTLSizeMake((r.width + side - 1) / side, (r.height + side - 1) / side, 1)
                   threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        }
        [enc endEncoding];
        return true;
    }

    bool copyDirect(id<MTLTexture> input, id<MTLTexture> dst, uint32_t w, uint32_t h) {
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        if (!enc) return false;
        uint32_t origin[] = {0, 0};
        [enc setComputePipelineState:copy];
        [enc setTexture:input atIndex:0];
        [enc setTexture:dst atIndex:1];
        [enc setBytes:origin length:sizeof(origin) atIndex:0];
        [enc dispatchThreads:MTLSizeMake(w, h, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
        [enc endEncoding];
        return finish(cmd);
    }

    bool render(id<MTLTexture> input, const Surface &slot, const umeshu_display_decision &plan,
                uint32_t cols, uint32_t rows, uint32_t mode, Effects fx, bool hud,
                const Regions &copies, const Regions &damage) {
        const bool full = plan.action == UMESHU_DISPLAY_ACTION_FULL_FRAME;
        const uint32_t side = tile * plan.scale_factor;
        // Dedup may be disabled on an unchanged frame. A current slot with
        // no previous overlay can be presented without a second GPU wait.
        if (!full && !damage.count && !copies.count && !slot.borders.count) return true;
        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        if (!full && damage.count && !expandTiles(cmd, damage, cols, rows, side, plan.expand_radius_tiles))
            return false;

        // Serial encoders with tracked resources order the argument/list writes,
        // snapshot, filter passes and presentation without intermediate waits.
        auto pass = [&](id<MTLComputePipelineState> pipeline, id<MTLTexture> src,
                        id<MTLTexture> dst, uint32_t groupSide) {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            if (!enc) return false;
            uint32_t sparseCols = full ? 0 : cols;
            [enc setComputePipelineState:pipeline];
            if (src) [enc setTexture:src atIndex:0];
            [enc setTexture:dst atIndex:1];
            if (pipeline == anime) [enc setTexture:intermediate atIndex:2];
            if (pipeline == displayStyle) [enc setBytes:&fx.style length:sizeof(fx.style) atIndex:2];
            [enc setBuffer:active offset:0 atIndex:0];
            [enc setBytes:&sparseCols length:sizeof(sparseCols) atIndex:1];
            auto threads = MTLSizeMake(groupSide, groupSide, 1);
            if (full) [enc dispatchThreadgroups:MTLSizeMake(cols, rows, 1) threadsPerThreadgroup:threads];
            else [enc dispatchThreadgroupsWithIndirectBuffer:indirect indirectBufferOffset:0
                                    threadsPerThreadgroup:threads];
            [enc endEncoding];
            return true;
        };
        if (full || damage.count) {
            if (input && !pass(snapshot, input, prev_input_texture, tile)) return false;
            if (fx.dedither && !pass(dedither, prev_input_texture, filtered, tile)) return false;
            if (mode == UMESHU_DISPLAY_UPSCALER_BILINEAR) {
                if (!pass(bilinear, filtered, retained_upscaled, side)) return false;
            } else if (mode == UMESHU_DISPLAY_UPSCALER_FSR1) {
                if (!pass(easu, filtered, intermediate, side) ||
                    !pass(rcas, intermediate, retained_upscaled, side)) return false;
            } else if (mode == UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST) {
                if (!pass(luma, filtered, intermediate, tile) ||
                    !pass(anime, filtered, retained_upscaled, side)) return false;
            }
            if (fx.style && !pass(displayStyle, filtered, retained_upscaled, side)) return false;
        }

        // The retained image is clean. Only slot debt and this slot's previous
        // overlay need restoring, even when the current damage is empty.
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        if (!enc) return false;
        [enc setComputePipelineState:copy];
        [enc setTexture:retained_upscaled atIndex:0];
        [enc setTexture:slot.texture atIndex:1];
        for (const Regions *regions : {&copies, &slot.borders}) {
            for (auto r : *regions) {
                uint32_t origin[] = {r.x, r.y};
                [enc setBytes:origin length:sizeof(origin) atIndex:0];
                [enc dispatchThreads:MTLSizeMake(r.width, r.height, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
            }
        }
        [enc endEncoding];
        if (hud && (full || damage.count) && !pass(overlay, nil, slot.texture, side)) return false;
        return finish(cmd);
    }
};

struct Input {
    const uint8_t *bytes;
    size_t pitch;
    IOSurfaceRef surface;
    bool rgba;
    DamageRegions hints{};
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
    Effects effects;
    umeshu_display::AdaptivePassthrough passthrough;
    uint32_t passthrough_slot = 0;
    CALayer *layer = nil;
    __weak UmeshuMetalView *view = nil;
    // Retained reference to the most recently presented output (IOSurface or
    // CGImage) for zero-overhead on-demand frame capture without extra draws.
    id last_image = nil;
    uint32_t last_w = 0, last_h = 0;
    std::array<Surface, slots> pool;
    Metal gpu;
    CpuUpscaler cpu;
    std::vector<uint32_t> previous;
    std::vector<uint32_t> cpuMask;
    struct Popup {
        uint32_t pid;
        umeshu_window_geometry_payload geometry;
        std::unique_ptr<Compositor> canvas;
    };
    std::vector<Popup> popups;
    bool child = false;
    auto popup(uint32_t pid, uint64_t window) {
        return std::find_if(popups.begin(), popups.end(), [&](const Popup &p) {
            return p.pid == pid && p.geometry.window_id == window;
        });
    }

    Compositor(uint32_t w, uint32_t h, bool popup = false)
        : session(umeshu_host_session_new(w, h)), viewW(w), viewH(h), child(popup) {
        // Small overlay canvases share the CPU presenter. Avoid a Metal library
        // and a four-surface pool per dialog. The bitmap is immutable after commit.
        bitmap = child;
        stats.metal_active = !child && gpu.init();
        resize(w, h);
    }

    ~Compositor() {
        view.host = nullptr;
        umeshu_display_damage_tracker_free(tracker);
        umeshu_host_session_free(session);
    }

    void discardInput() {
        valid = false;
        umeshu_display_damage_tracker_invalidate(tracker);
    }

    void invalidate() {
        passthrough.reset();
        discardInput();
    }

    void resetOutputs() {
        pool = {};
        gpu.retained_upscaled = gpu.intermediate = gpu.filtered = nil;
        cpu = {};
    }

    bool refreshOutputs() {
        passthrough.reset();
        resetOutputs();
        if (!valid) return true;
        @autoreleasepool {
            try {
                return present({}, stats.content_width, stats.content_height, true) == 1;
            } catch (const std::bad_alloc &) {
                invalidate();
                return false;
            }
        }
    }

    bool setEffects(Effects next) {
        if (next.dedither == effects.dedither && next.style == effects.style) return true;
        if (!umeshu_display_damage_tracker_set_effects(tracker, next.dedither, next.style)) return false;
        effects = next;
        return refreshOutputs();
    }

    void resize(uint32_t w, uint32_t h) {
        if (w == stats.content_width && h == stats.content_height) return;
        stats.content_width = w;
        stats.content_height = h;
        umeshu_host_session_set_content_size(session, w, h);
        umeshu_host_session_set_view_size(session, viewW, viewH, rect);
        umeshu_display_damage_tracker_reconfigure(tracker, w, h, mode, dedup);
        resetOutputs();
        gpu.prev_input_texture = gpu.upload = nil;
        valid = false;
        passthrough.reset();
    }

    void commit(id image = nil) {
        if (!layer) return;
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        if (child) {
            if (image) layer.contents = image;
            [CATransaction commit];
            return;
        }
        layer.contentsScale = scale;
        // The session always measures from the top. A standalone layer uses
        // the API's top-left coordinates until attached to a parent.
        CALayer *parent = layer.superlayer;
        if (scaling == 3 && parent && !parent.masksToBounds) parent.masksToBounds = YES;
        const double y = parent && !parent.geometryFlipped ? double(viewH) - rect[1] - rect[3] : rect[1];
        layer.frame = CGRectMake(rect[0] / scale, y / scale, rect[2] / scale, rect[3] / scale);
        layer.magnificationFilter = scaling == 1 ? kCAFilterNearest : kCAFilterLinear;
        if (image) layer.contents = image;
        const double sx = layer.bounds.size.width / stats.content_width;
        const double sy = layer.bounds.size.height / stats.content_height;
        for (auto &popup : popups) {
            const auto &g = popup.geometry;
            CALayer *overlay = popup.canvas->layer;
            if (overlay.superlayer != layer) [layer addSublayer:overlay];
            overlay.contentsScale = scale;
            overlay.magnificationFilter = layer.magnificationFilter;
            const double top = layer.geometryFlipped ? g.client_y :
                double(stats.content_height) - g.client_y - g.height;
            overlay.frame = CGRectMake(g.client_x * sx, top * sy, g.width * sx, g.height * sy);
        }
        [CATransaction commit];
    }

    id<MTLTexture> importMetal(Input in, uint32_t w, uint32_t h) {
        if (in.surface) {
            // The next CPU upload cannot borrow pixels from an older source.
            gpu.upload = nil;
            return gpu.texture(w, h, in.rgba ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatBGRA8Unorm,
                               MTLTextureUsageShaderRead, in.surface);
        }
        if (!gpu.upload) in.hints = DamageRegions({0, 0, w, h});
        if (!gpu.upload) gpu.upload = gpu.texture(w, h, MTLPixelFormatRGBA8Unorm, MTLTextureUsageShaderRead);
        for (auto r : in.hints)
            [gpu.upload replaceRegion:MTLRegionMake2D(r.x, r.y, r.width, r.height)
                          mipmapLevel:0
                            withBytes:in.bytes + in.pitch * r.y + r.x * 4
                          bytesPerRow:in.pitch];
        return gpu.upload;
    }

    bool cpuDiff(Input in, uint32_t w, uint32_t h, uint32_t cols) {
        previous.resize(size_t(w) * h);
        cpuMask.assign((cols * ((h + 7) / 8) + 31) / 32, 0);
        if (in.surface) {
            if (IOSurfaceLock(in.surface, kIOSurfaceLockReadOnly, nullptr)) return false;
            in.bytes = static_cast<const uint8_t *>(IOSurfaceGetBaseAddress(in.surface));
        }
        for (auto r : in.hints) {
            for (unsigned y = r.y; y < r.y + r.height; ++y) {
                for (unsigned x = r.x; x < r.x + r.width; ++x) {
                    const auto p = in.bytes + in.pitch * y + x * 4;
                    uint32_t pixel;
                    memcpy(&pixel, p, 4);
                    if (in.rgba) pixel = (pixel & 0xff00ff00u) | (pixel & 255u) << 16 | ((pixel >> 16) & 255u);
                    auto &last = previous[y * w + x];
                    if (valid && pixel != last) {
                        const uint32_t bit = (y / tile) * cols + x / tile;
                        cpuMask[bit / 32] |= 1u << (bit % 32);
                    }
                    last = pixel;
                }
            }
        }
        if (in.surface) IOSurfaceUnlock(in.surface, kIOSurfaceLockReadOnly, nullptr);
        return true;
    }

    uint32_t bilinearPixel(const uint32_t *source, uint32_t x, uint32_t y) const {
        uint32_t w = stats.content_width, h = stats.content_height;
        uint32_t i = x / 2, j = y / 2;
        uint32_t u = x % 2 ? std::min(i + 1, w - 1) : i - (i > 0);
        uint32_t v = y % 2 ? std::min(j + 1, h - 1) : j - (j > 0);
        uint32_t a = source[j * w + i], b = source[j * w + u];
        uint32_t c = source[v * w + i], d = source[v * w + u];
        // Two independent 16-bit lanes per operation, including alpha.
        auto blend = [&](unsigned shift) {
            constexpr uint32_t lanes = 0x00ff00ff;
            uint32_t sum = 9 * ((a >> shift) & lanes) + 3 * (((b >> shift) & lanes) +
                           ((c >> shift) & lanes)) + ((d >> shift) & lanes);
            return ((sum + 0x00080008) >> 4) & lanes;
        };
        return blend(0) | (blend(8) << 8);
    }

    bool touchesChange(unsigned x, unsigned y, unsigned radius) const {
        const unsigned cols = (stats.content_width + tile - 1) / tile;
        const unsigned rows = (stats.content_height + tile - 1) / tile;
        for (unsigned j = y - std::min(y, radius); j < std::min(rows, y + radius + 1); ++j)
            for (unsigned i = x - std::min(x, radius); i < std::min(cols, x + radius + 1); ++i) {
                auto bit = j * cols + i;
                if (cpuMask[bit / 32] & (1u << (bit % 32))) return true;
            }
        return false;
    }

    id cpuCopy(Surface &slot, Regions copies, const Regions &damage, uint32_t w, uint32_t h,
               uint32_t effective, const umeshu_display_decision &plan) {
        const bool full = plan.action == UMESHU_DISPLAY_ACTION_FULL_FRAME;
        const uint32_t *source = previous.data();
        Regions updates = damage;
        if (full) updates.full(w, h);
        if (effects.dedither)
            source = cpu.dedither(source, stats.content_width, stats.content_height, plan.scale_factor, updates);
        if (effective == UMESHU_DISPLAY_UPSCALER_FSR1 || effective == UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST) {
            source = cpu.render(source, stats.content_width, stats.content_height,
                                effective == UMESHU_DISPLAY_UPSCALER_FSR1, updates);
        }
        auto dst = slot.ref();
        CGContextRef ctx = nullptr;
        if (dst) {
            if (IOSurfaceLock(dst, 0, nullptr)) return nil;
        } else {
            // No IOSurface service. A fresh bitmap has no slot history.
            auto color = CGColorSpaceCreateDeviceRGB();
            ctx = CGBitmapContextCreate(nullptr, w, h, 8, 0, color,
                                        uint32_t(kCGBitmapByteOrder32Little) | kCGImageAlphaPremultipliedFirst);
            CGColorSpaceRelease(color);
            if (!ctx) return nil;
            copies.full(w, h);
        }
        auto base = static_cast<uint8_t *>(dst ? IOSurfaceGetBaseAddress(dst) : CGBitmapContextGetData(ctx));
        size_t pitch = dst ? IOSurfaceGetBytesPerRow(dst) : CGBitmapContextGetBytesPerRow(ctx);
        auto row = [&](unsigned y) { return reinterpret_cast<uint32_t *>(base + y * pitch); };
        auto restore = [&](umeshu_display_rect r) {
            for (unsigned y = r.y; y < r.y + r.height; ++y) {
                uint32_t *out = row(y);
                if (effective == UMESHU_DISPLAY_UPSCALER_BILINEAR) {
                    for (unsigned x = r.x; x < r.x + r.width; ++x) out[x] = bilinearPixel(source, x, y);
                } else {
                    memcpy(out + r.x, source + y * w + r.x, r.width * 4);
                }
                if (effects.style)
                    for (unsigned x = r.x; x < r.x + r.width; ++x)
                        out[x] = cpu.displayStyle(out[x], x, y, effects.style);
            }
        };
        if (dst) {
            for (auto r : slot.borders) restore(r);
        }
        for (auto r : copies) restore(r);
        if (hud) {
            const uint32_t side = tile * plan.scale_factor;
            Regions borders = damage;
            if (full) borders.full(w, h);
            // Bounded covers can include clean gaps after merging. Draw
            // only the same expanded tiles as the indirect Metal pass.
            for (auto r : borders) {
                for (unsigned y = r.y; y < r.y + r.height; y += side) {
                    for (unsigned x = r.x; x < r.x + r.width; x += side) {
                        if (!full && !touchesChange(x / side, y / side, plan.expand_radius_tiles)) continue;
                        auto right = std::min(w, x + side), bottom = std::min(h, y + side);
                        for (unsigned j = y; j < bottom; ++j) {
                            if (j == y || j + 1 == bottom) std::fill(row(j) + x, row(j) + right, 0xffff0000);
                            else row(j)[x] = row(j)[right - 1] = 0xffff0000;
                        }
                    }
                }
            }
        }
        if (dst) {
            if (IOSurfaceUnlock(dst, 0, nullptr)) return nil;
            return (__bridge id)dst;
        }
        auto image = CGBitmapContextCreateImage(ctx);
        CGContextRelease(ctx);
        return (__bridge_transfer id)image;
    }

    int fallback(Input in, uint32_t w, uint32_t h, bool retained) {
        invalidate();
        resetOutputs();
        stats.metal_active = 0;
        gpu = {};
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
        using Mode = umeshu_display::AdaptivePassthrough::Mode;
        // Metal keeps a snapshot for paused redraws even with dedup disabled.
        const bool eligible = stats.metal_active && !retained && !mode && !effects.active() && !hud &&
                              !in.hints.size();
        const bool bypass = passthrough.begin(eligible ? Mode::Adaptive : Mode::Disabled,
                                               [this] { discardInput(); });
        if (!valid || bypass || !in.hints.size()) in.hints = DamageRegions({0, 0, w, h});
        id<MTLTexture> input = nil;
        if (stats.metal_active) {
            if (!gpu.prepare(w, h, ow, oh, mode, effects, cols * rows)) return fallback(in, w, h, retained);
            if (!retained) {
                input = importMetal(in, w, h);
                if (!input) return fallback(in, w, h, false);
                if (bypass) {
                    auto &slot = pool[passthrough_slot];
                    if (IOSurfaceIsInUse(slot.ref()) && !slot.allocate(ow, oh))
                        return fallback(in, w, h, false);
                    if (!slot.texture)
                        slot.texture = gpu.texture(ow, oh, MTLPixelFormatBGRA8Unorm,
                                                   MTLTextureUsageShaderWrite, slot.ref());
                    if (!slot.texture || !gpu.copyDirect(input, slot.texture, ow, oh))
                        return fallback(in, w, h, false);
                    passthrough_slot = (passthrough_slot + 1) % slots;
                    slot.borders = Regions{};
                    last_image = slot.image;
                    last_w = ow;
                    last_h = oh;
                    commit(slot.image);
                    stats.last_dirty_tiles = cols * rows;
                    stats.last_total_tiles = cols * rows;
                    ++stats.presented_frames;
                    ++stats.full_frames;
                    return 1;
                }
                if (valid && !gpu.compare(input, in.hints)) return fallback(in, w, h, false);
            }
        } else if (!retained && !cpuDiff(in, w, h, cols)) {
            invalidate();
            return -EIO;
        }

        // First frames and paused redraws have no measured coverage. Do not
        // count either towards the HD video detector's high-coverage streak.
        auto words = stats.metal_active ? static_cast<const uint32_t *>(gpu.mask.contents) : cpuMask.data();
        umeshu_display_decision plan{};
        const bool planned = (!valid || retained)
            ? umeshu_display_damage_tracker_plan_full(tracker, &plan)
            : umeshu_display_damage_tracker_plan_bitmap(tracker, words, (cols * rows + 31) / 32, &plan);
        if (!planned) {
            invalidate();
            return -EINVAL;
        }
        stats.last_dirty_tiles = plan.dirty_tiles;
        stats.last_total_tiles = plan.total_tiles;
        passthrough.observe(plan, valid && !retained);
        if (plan.action == UMESHU_DISPLAY_ACTION_SKIP) {
            ++stats.deduplicated_frames;
            return 0;
        }

        auto &slot = pool[plan.output_slot];
        // Planning itself can change the effective filter and invalidate every slot.
        const uint32_t effective = umeshu_display_effective_upscaler(tracker);
        const bool full = plan.action == UMESHU_DISPLAY_ACTION_FULL_FRAME;
        Regions damage(tracker, false), copies(tracker, true);
        if (!bitmap && IOSurfaceIsInUse(slot.ref())) {
            if (!slot.allocate(ow, oh)) {
                if (stats.metal_active) return fallback(in, w, h, retained);
                invalidate();
                return -ENOMEM;
            }
            copies.full(ow, oh);
        }
        if (stats.metal_active) {
            if (!slot.texture)
                slot.texture = gpu.texture(ow, oh, MTLPixelFormatBGRA8Unorm, MTLTextureUsageShaderWrite,
                                           slot.ref());
            if (!slot.texture || !gpu.render(input, slot, plan, cols, rows, effective, effects, hud, copies, damage))
                return fallback(in, w, h, retained);
        }
        id image = stats.metal_active ? slot.image : cpuCopy(slot, copies, damage, ow, oh, effective, plan);
        slot.borders = hud ? damage : Regions{};
        if (hud && full) slot.borders.full(ow, oh);
        if (!image) {
            invalidate();
            return -EIO;
        }
        valid = true;
        passthrough_slot = (plan.output_slot + 1) % slots;
        last_image = image;
        last_w = ow;
        last_h = oh;
        commit(image);
        ++stats.presented_frames;
        if (plan.action == UMESHU_DISPLAY_ACTION_INCREMENTAL) ++stats.incremental_frames;
        else ++stats.full_frames;
        return 1;
    }
};

#ifdef UMESHU_MACOS_TEST
// Inspect the same plan and completed indirect buffer that produced the surface.
size_t testDamage(UmeshuMacHost *host, bool copies, umeshu_display_rect *out, uint32_t *groups) {
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    if (groups && c.stats.metal_active) memcpy(groups, c.gpu.indirect.contents, sizeof(*groups));
    return umeshu_display_plan_output_damage_rects(c.tracker, copies, out, UMESHU_DISPLAY_MAX_DAMAGE_RECTS);
}

void testForceCpu(UmeshuMacHost *host) {
    host->display->stats.metal_active = 0;
}
#endif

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
    umeshu_macos_host_release_held_inputs(host);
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
    if (c.viewW != w || c.viewH != h || c.scale != scale) c.invalidate();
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
    if (c.scaling != mode) c.invalidate();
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
    return c.refreshOutputs();
}

int32_t umeshu_macos_host_set_dedither_enabled(UmeshuMacHost *host, int32_t enabled) {
    if (!host || enabled < 0 || enabled > 1) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    return c.setEffects({bool(enabled), c.effects.style});
}

int32_t umeshu_macos_host_set_display_style(UmeshuMacHost *host, uint32_t style) {
    if (!host) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    return c.setEffects({c.effects.dedither, style});
}

int32_t umeshu_macos_host_set_video_hint(UmeshuMacHost *host, int32_t active) {
    if (!host) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    c.passthrough.reset();
    return umeshu_display_set_video_hint(c.tracker, active);
}

uint32_t umeshu_macos_host_get_effective_upscaler(const UmeshuMacHost *host) {
    if (!host) return UMESHU_DISPLAY_UPSCALER_OFF;
    std::lock_guard lock(host->display->mutex);
    return umeshu_display_effective_upscaler(host->display->tracker);
}

int32_t umeshu_macos_host_set_damage_overlay(UmeshuMacHost *host, int32_t enabled) {
    if (!host) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    if (c.hud != bool(enabled)) {
        c.hud = enabled;
        c.passthrough.reset();
        return umeshu_display_damage_tracker_set_retained_output(c.tracker, c.hud);
    }
    return 1;
}

int32_t umeshu_macos_host_set_dedup_enabled(UmeshuMacHost *host, int32_t enabled) {
    if (!host) return 0;
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    if (c.dedup != bool(enabled)) {
        c.dedup = enabled;
        c.passthrough.reset();
    }
    return umeshu_display_damage_tracker_set_dedup(c.tracker, enabled);
}

int32_t umeshu_macos_host_get_stats(const UmeshuMacHost *host, umeshu_macos_stats *out) {
    if (!host || !out) return 0;
    std::lock_guard lock(host->display->mutex);
    *out = host->display->stats;
    return 1;
}

static bool copyPresentedBgraToRgba(id image, uint32_t width, uint32_t height, uint8_t *dst) {
    if (!image || !width || !height || !dst) return false;
    CFTypeRef ref = (__bridge CFTypeRef)image;
    const auto copyRow = [](uint8_t *out, const uint8_t *in, uint32_t w) {
        for (uint32_t x = 0; x < w; ++x) {
            out[x * 4 + 0] = in[x * 4 + 2];
            out[x * 4 + 1] = in[x * 4 + 1];
            out[x * 4 + 2] = in[x * 4 + 0];
            out[x * 4 + 3] = in[x * 4 + 3];
        }
    };
    if (CFGetTypeID(ref) == IOSurfaceGetTypeID()) {
        IOSurfaceRef surface = (__bridge IOSurfaceRef)image;
        if (IOSurfaceGetWidth(surface) != width || IOSurfaceGetHeight(surface) != height ||
            IOSurfaceGetPixelFormat(surface) != 'BGRA')
            return false;
        const size_t pitch = IOSurfaceGetBytesPerRow(surface);
        if (pitch < size_t(width) * 4 || pitch > IOSurfaceGetAllocSize(surface) / height) return false;
        if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, nullptr)) return false;
        const auto *base = static_cast<const uint8_t *>(IOSurfaceGetBaseAddress(surface));
        for (uint32_t y = 0; y < height; ++y)
            copyRow(dst + size_t(y) * width * 4, base + size_t(y) * pitch, width);
        IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, nullptr);
        return true;
    }
    if (CFGetTypeID(ref) == CGImageGetTypeID()) {
        CGImageRef bitmap = (__bridge CGImageRef)image;
        if (CGImageGetWidth(bitmap) != width || CGImageGetHeight(bitmap) != height ||
            CGImageGetBitsPerPixel(bitmap) != 32)
            return false;
        CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(bitmap));
        if (!data) return false;
        const size_t pitch = CGImageGetBytesPerRow(bitmap);
        const size_t length = size_t(CFDataGetLength(data));
        const uint8_t *base = CFDataGetBytePtr(data);
        bool ok = base && pitch >= size_t(width) * 4 && pitch <= length / height;
        if (ok) {
            for (uint32_t y = 0; y < height; ++y)
                copyRow(dst + size_t(y) * width * 4, base + size_t(y) * pitch, width);
        }
        CFRelease(data);
        return ok;
    }
    return false;
}

static void compositePopupRgba(uint8_t *dst, uint32_t dst_w, uint32_t dst_h, uint32_t content_w,
                               uint32_t content_h, const Compositor::Popup &popup) {
    if (!content_w || !content_h || !popup.canvas || !popup.canvas->last_image ||
        !popup.canvas->last_w || !popup.canvas->last_h)
        return;
    const uint32_t pw = popup.canvas->last_w, ph = popup.canvas->last_h;
    std::vector<uint8_t> src(size_t(pw) * ph * 4);
    if (!copyPresentedBgraToRgba(popup.canvas->last_image, pw, ph, src.data())) return;
    const auto &g = popup.geometry;
    const double sx = double(dst_w) / double(content_w);
    const double sy = double(dst_h) / double(content_h);
    const int64_t x0 = std::llround(double(g.client_x) * sx);
    const int64_t y0 = std::llround(double(g.client_y) * sy);
    const int64_t x1 = std::llround((double(g.client_x) + double(g.width)) * sx);
    const int64_t y1 = std::llround((double(g.client_y) + double(g.height)) * sy);
    const int64_t rw = x1 - x0, rh = y1 - y0;
    if (rw <= 0 || rh <= 0) return;
    const int64_t cx0 = std::max<int64_t>(0, x0), cy0 = std::max<int64_t>(0, y0);
    const int64_t cx1 = std::min<int64_t>(dst_w, x1), cy1 = std::min<int64_t>(dst_h, y1);
    for (int64_t y = cy0; y < cy1; ++y) {
        const uint32_t sy_idx = uint32_t(std::min<int64_t>(ph - 1, ((y - y0) * int64_t(ph)) / rh));
        uint8_t *out_row = dst + size_t(y) * dst_w * 4;
        const uint8_t *in_row = src.data() + size_t(sy_idx) * pw * 4;
        for (int64_t x = cx0; x < cx1; ++x) {
            const uint32_t sx_idx = uint32_t(std::min<int64_t>(pw - 1, ((x - x0) * int64_t(pw)) / rw));
            const uint8_t *sp = in_row + size_t(sx_idx) * 4;
            uint8_t *dp = out_row + size_t(x) * 4;
            const uint8_t sa = sp[3];
            if (sa == 255 || (sa == 0 && (sp[0] || sp[1] || sp[2]))) {
                dp[0] = sp[0];
                dp[1] = sp[1];
                dp[2] = sp[2];
                dp[3] = 255;
            } else if (sa > 0) {
                const uint32_t inv = 255 - sa;
                dp[0] = uint8_t((uint32_t(sp[0]) * sa + uint32_t(dp[0]) * inv + 127) / 255);
                dp[1] = uint8_t((uint32_t(sp[1]) * sa + uint32_t(dp[1]) * inv + 127) / 255);
                dp[2] = uint8_t((uint32_t(sp[2]) * sa + uint32_t(dp[2]) * inv + 127) / 255);
                dp[3] = 255;
            }
        }
    }
}

static int32_t captureSnapshotLocked(const UmeshuMacHost *host, const Compositor &main,
                                     uint8_t *out_rgba, size_t capacity,
                                     umeshu_macos_capture_info *out_info) {
    if (!main.last_image || !main.last_w || !main.last_h || !main.stats.presented_frames) return -ENOENT;
    umeshu_macos_capture_info info{
        main.stats.presented_frames,
        main.last_w,
        main.last_h,
        host->generation.load(std::memory_order_acquire),
    };
    if (out_info) *out_info = info;
    if (!out_rgba) return 0;
    const size_t needed = size_t(info.width) * info.height * 4;
    if (capacity < needed) return -ENOSPC;
    if (!copyPresentedBgraToRgba(main.last_image, info.width, info.height, out_rgba)) return -EIO;
    for (const auto &popup : main.popups)
        compositePopupRgba(out_rgba, info.width, info.height, main.stats.content_width,
                           main.stats.content_height, popup);
    return 0;
}

int32_t umeshu_macos_host_capture_rgba(const UmeshuMacHost *host, uint8_t *out_rgba, size_t capacity,
                                       umeshu_macos_capture_info *out_info) {
    if (!host) return -EINVAL;
    try {
        std::lock_guard lock(host->display->mutex);
        return captureSnapshotLocked(host, *host->display, out_rgba, capacity, out_info);
    } catch (const std::bad_alloc &) {
        return -ENOMEM;
    }
}

int32_t umeshu_macos_host_capture_png(const UmeshuMacHost *host, const char *path,
                                      umeshu_macos_capture_info *out_info) {
    if (!host || !path || !*path) return -EINVAL;
    umeshu_macos_capture_info info{};
    std::vector<uint8_t> rgba;
    try {
        std::lock_guard lock(host->display->mutex);
        const auto &main = *host->display;
        if (!main.last_image || !main.last_w || !main.last_h || !main.stats.presented_frames) return -ENOENT;
        rgba.resize(size_t(main.last_w) * main.last_h * 4);
        int32_t rc = captureSnapshotLocked(host, main, rgba.data(), rgba.size(), &info);
        if (rc) return rc;
    } catch (const std::bad_alloc &) {
        return -ENOMEM;
    }
    @autoreleasepool {
        // Encode opaque 24-bit RGB so GDI RGBX frames with alpha=0 remain visible.
        std::vector<uint8_t> rgb;
        try {
            rgb.resize(size_t(info.width) * info.height * 3);
        } catch (const std::bad_alloc &) {
            return -ENOMEM;
        }
        const size_t pixels = size_t(info.width) * info.height;
        for (size_t i = 0; i < pixels; ++i) {
            rgb[i * 3 + 0] = rgba[i * 4 + 0];
            rgb[i * 3 + 1] = rgba[i * 4 + 1];
            rgb[i * 3 + 2] = rgba[i * 4 + 2];
        }
        unsigned char *planes[1] = {rgb.data()};
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:planes
                                                                        pixelsWide:info.width
                                                                        pixelsHigh:info.height
                                                                     bitsPerSample:8
                                                                   samplesPerPixel:3
                                                                          hasAlpha:NO
                                                                          isPlanar:NO
                                                                    colorSpaceName:NSDeviceRGBColorSpace
                                                                       bytesPerRow:NSInteger(info.width) * 3
                                                                      bitsPerPixel:24];
        NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        if (!png || !png.length) return -EIO;
        char tmp[PATH_MAX];
        if (snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path) >= int(sizeof(tmp))) return -ENAMETOOLONG;
        int fd = mkstemp(tmp);
        if (fd < 0) return -errno;
        int rc = 0;
        const auto *bytes = static_cast<const uint8_t *>(png.bytes);
        size_t left = png.length;
        while (left) {
            ssize_t n = write(fd, bytes, left);
            if (n < 0) {
                if (errno == EINTR) continue;
                rc = -errno;
                break;
            }
            bytes += n;
            left -= size_t(n);
        }
        if (close(fd) && !rc) rc = -errno;
        if (!rc && rename(tmp, path)) rc = -errno;
        if (rc) unlink(tmp);
        if (!rc && out_info) *out_info = info;
        return rc;
    }
}

static int submit(UmeshuMacHost *host, Input in, uint32_t w, uint32_t h, const umeshu_dirty_rect *rects,
                  uint32_t count, uint32_t pid = 0, uint64_t window = 0) {
    if (!host || !validSize(w, h) || in.pitch < w * 4) return -EINVAL;
    if (umeshu_host::valid_damage(rects, count, w, h)) {
        for (uint32_t i = 0; i < count; ++i) {
            const auto &r = rects[i];
            in.hints.include({r.x, r.y, r.width, r.height});
        }
        in.hints = in.hints.aligned(w, h, tile, tile);
    }
    auto &main = *host->display;
    std::lock_guard lock(main.mutex);
    Compositor *target = &main;
    if (pid) {
        auto it = main.popup(pid, window);
        if (it == main.popups.end()) return -ENOENT;
        target = it->canvas.get();
    }
    @autoreleasepool {
        try {
            const auto full = target->stats.full_frames;
            const int result = target->present(in, w, h);
            if (pid && result > 0) {
                ++main.stats.presented_frames;
                if (target->stats.full_frames != full) ++main.stats.full_frames;
                else ++main.stats.incremental_frames;
            } else if (pid && !result) ++main.stats.deduplicated_frames;
            return result;
        } catch (const std::bad_alloc &) {
            target->invalidate();
            return -ENOMEM;
        }
    }
}

int32_t umeshu_macos_host_present_rgba(UmeshuMacHost *host, const uint8_t *pixels, uint32_t w, uint32_t h,
                                       uint32_t stride, const umeshu_dirty_rect *rects, uint32_t count) {
    if (!pixels || stride < w || stride > INT_MAX / 4) return -EINVAL;
    return submit(host, {pixels, size_t(stride) * 4, nullptr, true}, w, h, rects, count);
}

static int submitSurface(uint32_t pid, uint64_t window, UmeshuMacHost *host, uint32_t sid,
                         uint32_t w, uint32_t h, const umeshu_dirty_rect *rects, uint32_t count) {
    if (!host || !sid || !validSize(w, h)) return -EINVAL;
    IOSurfaceRef surface = IOSurfaceLookup(sid);
    if (!surface) return -ENOENT;
    int result = -EINVAL;
    auto fmt = IOSurfaceGetPixelFormat(surface);
    auto pitch = IOSurfaceGetBytesPerRow(surface);
    if ((fmt == 'BGRA' || fmt == 'RGBA') && IOSurfaceGetBytesPerElement(surface) == 4 &&
        IOSurfaceGetPlaneCount(surface) == 0 && IOSurfaceGetWidth(surface) == w &&
        IOSurfaceGetHeight(surface) == h && pitch <= IOSurfaceGetAllocSize(surface) / h)
        result = submit(host, {nullptr, pitch, surface, fmt == 'RGBA'}, w, h, rects, count, pid, window);
    CFRelease(surface);
    return result;
}

int32_t umeshu_macos_host_present_iosurface(UmeshuMacHost *host, uint32_t sid, uint32_t w, uint32_t h,
                                             const umeshu_dirty_rect *rects, uint32_t count) {
    return submitSurface(0, 0, host, sid, w, h, rects, count);
}

void updatePopup(UmeshuMacHost *host, uint32_t pid, const umeshu_window_geometry_payload &g) {
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    auto it = c.popup(pid, g.window_id);
    if (it == c.popups.end()) {
        auto canvas = std::make_unique<Compositor>(g.width, g.height, true);
        canvas->layer = [CALayer layer];
        c.popups.push_back({pid, g, std::move(canvas)});
    } else {
        it->geometry = g;
        std::rotate(it, it + 1, c.popups.end());
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    CALayer *overlay = c.popups.back().canvas->layer;
    [overlay removeFromSuperlayer];
    c.commit();
    [CATransaction commit];
}

void removePopup(UmeshuMacHost *host, uint32_t pid, uint64_t window) {
    auto &c = *host->display;
    std::lock_guard lock(c.mutex);
    auto it = c.popup(pid, window);
    if (it == c.popups.end()) return;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    [it->canvas->layer removeFromSuperlayer];
    [CATransaction commit];
    c.popups.erase(it);
}

int presentPopup(UmeshuMacHost *host, uint32_t pid, uint64_t window, const uint8_t *rgba,
                 uint32_t surface, uint32_t w, uint32_t h, uint32_t stride,
                 const umeshu_dirty_rect *rects, uint32_t count) {
    if (surface) return submitSurface(pid, window, host, surface, w, h, rects, count);
    if (!rgba) return -EINVAL;
    return submit(host, {rgba, size_t(stride) * 4, nullptr, true}, w, h, rects, count, pid, window);
}

@implementation UmeshuMetalView
- (void)setHost:(UmeshuMacHost *)host {
    if (_host) {
        std::lock_guard lock(_host->callback_mutex);
        _host->fast_forward_view = nil;
    }
    _host = host;
    if (!host) return;
    __weak UmeshuMetalView *weakView = self;
    std::lock_guard lock(host->callback_mutex);
    host->fast_forward_view = ^(BOOL held) {
        // Resolve the weak reference only on main, including for a queued
        // release that might outlive the view or its attachment.
        void (^deliver)(void) = ^{
            UmeshuMetalView *view = weakView;
            if (view.host != host) return;
            void (^changed)(BOOL) = view.onFastForwardChanged;
            if (changed) changed(held);
        };
        if (NSThread.isMainThread) deliver();
        else dispatch_async(dispatch_get_main_queue(), deliver);
    };
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self)
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(focusLost:)
            name:NSApplicationWillResignActiveNotification object:nil];
    return self;
}
- (void)dealloc {
    [NSNotificationCenter.defaultCenter removeObserver:self];
    UmeshuMacHost *host = _host;
    self.host = nullptr;
    umeshu_macos_host_release_held_inputs(host);
}
- (void)releaseHeldInputs {
    umeshu_macos_host_release_held_inputs(_host);
}
- (BOOL)fastForwardHeld {
    return _host && _host->fastForwardHeld();
}
- (void)setFastForwardHeld:(BOOL)held {
    if (_host) _host->key(UmeshuMacHost::fastButton, 0x11, held);
}
- (void)focusLost:(NSNotification *)notification {
    [self releaseHeldInputs];
}
- (BOOL)resignFirstResponder {
    [self releaseHeldInputs];
    return [super resignFirstResponder];
}
- (void)viewWillMoveToWindow:(NSWindow *)window {
    if (!window || window != self.window) {
        [self releaseHeldInputs];
        NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
        [center removeObserver:self name:NSWindowDidResignKeyNotification object:nil];
        if (window)
            [center addObserver:self selector:@selector(focusLost:) name:NSWindowDidResignKeyNotification
                         object:window];
    }
    [super viewWillMoveToWindow:window];
}
- (BOOL)isFlipped {
    return YES;
}
- (BOOL)acceptsFirstResponder {
    return YES;
}
- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    // The click that activates the game also belongs to its client area.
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
    [self syncReleasedModifiers:event.modifierFlags];
    // This view is flipped. AppKit backing coordinates can have a negative
    // y-axis, while the host expects pixels measured from the top left.
    // Use the same local bounds and pixel scale as syncSize.
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    NSRect bounds = self.bounds;
    CGFloat scale = self.window.backingScaleFactor ?: 1;
    int32_t x, y;
    if (!umeshu_macos_host_map_pointer(_host, (p.x - NSMinX(bounds)) * scale,
                                       (p.y - NSMinY(bounds)) * scale, &x, &y)) return;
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
    if (umeshu_macos_host_send_input_checked(_host, kind, x, y, code, value) == 0)
        _host->notifyInput(kind, x, y, code, value);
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

- (void)key:(NSEvent *)e down:(BOOL)down toggle:(BOOL)toggle {
    // macOS hardware key positions to Windows virtual-key codes.
    static const uint8_t vk[] = {
        'A', 'S',  'D', 'F',  'H',  'G',  'Z',  'X', 'C',  'V',  0,   'B',  'Q',  'W', 'E',  'R', 'Y', 'T', '1',
        '2', '3',  '4', '6',  '5',  0xbb, '9',  '7', 0xbd, '8',  '0', 0xdd, 'O',  'U', 0xdb, 'I', 'P', 13,  'L',
        'J', 0xde, 'K', 0xba, 0xdc, 0xbc, 0xbf, 'N', 'M',  0xbe, 9,   32,   0xc0, 8,   0,    27,  0,   0,   16,
        20,  18,   17,  16,   18,   17,   0,    0,   110,  0,    106, 0,    107,  0,   12,   0,   0,   0,   111,
        13,  0,    109, 0,    0,    0,    96,   97,  98,   99,   100, 101,  102,  103, 0,    104, 105, 0,   0,
        0,   116,  117, 118,  114,  119,  120,  0,   122,  0,    0,   0,    0,    0,   121,  0,   123, 0,   0,
        45,  36,   33,  46,   115,  35,   113,  34,  112,  37,   39,  40,   38};
    if (_host && e.keyCode < sizeof(vk) && vk[e.keyCode])
        _host->key(e.keyCode, vk[e.keyCode], down, e.type == NSEventTypeKeyDown && e.isARepeat, toggle);
}
- (void)syncReleasedModifiers:(NSEventModifierFlags)flags {
    if (!_host) return;
    static const struct {
        uint16_t left, right;
        NSEventModifierFlags mask, leftMask, rightMask;
    } pairs[] = {
        {56, 60, NSEventModifierFlagShift, NX_DEVICELSHIFTKEYMASK, NX_DEVICERSHIFTKEYMASK},
        {58, 61, NSEventModifierFlagOption, NX_DEVICELALTKEYMASK, NX_DEVICERALTKEYMASK},
        {59, 62, NSEventModifierFlagControl, NX_DEVICELCTLKEYMASK, NX_DEVICERCTLKEYMASK},
    };
    for (auto pair : pairs) {
        if (!(flags & pair.mask)) {
            _host->key(pair.left, 0, false);
            _host->key(pair.right, 0, false);
        } else if (flags & (pair.leftMask | pair.rightMask)) {
            if (!(flags & pair.leftMask)) _host->key(pair.left, 0, false);
            if (!(flags & pair.rightMask)) _host->key(pair.right, 0, false);
        }
    }
}
- (void)keyDown:(NSEvent *)e {
    [self syncReleasedModifiers:e.modifierFlags];
    if (e.modifierFlags & NSEventModifierFlagCommand) return;
    [self key:e down:YES toggle:NO];
}
- (void)keyUp:(NSEvent *)e {
    [self syncReleasedModifiers:e.modifierFlags];
    [self key:e down:NO toggle:NO];
}
- (void)flagsChanged:(NSEvent *)e {
    static const struct {
        uint16_t left, right;
        NSEventModifierFlags mask, leftMask, rightMask;
    } pairs[] = {
        {56, 60, NSEventModifierFlagShift, NX_DEVICELSHIFTKEYMASK, NX_DEVICERSHIFTKEYMASK},
        {58, 61, NSEventModifierFlagOption, NX_DEVICELALTKEYMASK, NX_DEVICERALTKEYMASK},
        {59, 62, NSEventModifierFlagControl, NX_DEVICELCTLKEYMASK, NX_DEVICERCTLKEYMASK},
    };
    for (auto pair : pairs) {
        if (e.keyCode != pair.left && e.keyCode != pair.right) continue;
        // Some keyboards supply only the aggregate flag. In that case the
        // event toggles this side while the other side can remain pressed.
        auto flags = e.modifierFlags;
        bool sided = flags & (pair.leftMask | pair.rightMask);
        auto side = e.keyCode == pair.left ? pair.leftMask : pair.rightMask;
        if (!sided && !(flags & pair.mask)) {
            // An aggregate release also clears a missed transition on the
            // opposite side (for example while a menu owned the keyboard).
            if (_host) {
                _host->key(pair.left, 0, false);
                _host->key(pair.right, 0, false);
            }
            [self syncReleasedModifiers:flags];
            return;
        }
        [self key:e down:(flags & (sided ? side : pair.mask)) != 0 toggle:!sided];
        [self syncReleasedModifiers:flags];
        return;
    }
    [self syncReleasedModifiers:e.modifierFlags];
}
@end

void *umeshu_macos_host_create_view(UmeshuMacHost *host, double w, double h) {
    if (!host || ![NSThread isMainThread] || !(w > 0 && h > 0 && w <= INT_MAX && h <= INT_MAX)) return nullptr;
    UmeshuMetalView *v = [[UmeshuMetalView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
    v.wantsLayer = YES;
    v.layer.masksToBounds = YES;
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
