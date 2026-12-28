#pragma once

#include "umeshu_display.h"
#include <simd/simd.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// Retain intermediate pixels across frames for filters sampling beyond damage.
class CpuUpscaler {
    using Vec2 = simd_float2;
    using Vec3 = simd_float3;
    using Color = simd_float4;
    std::vector<uint32_t> filtered, easu;
    std::vector<simd_half4> gradients;
    std::vector<uint32_t> output;
    int w = 0, h = 0;

    size_t index(int x, int y, int scale = 1) const {
        return std::clamp(y, 0, scale * h - 1) * (scale * w) + std::clamp(x, 0, scale * w - 1);
    }

    static Color unpack(uint32_t p) {
        return Color{float((p >> 16) & 255), float((p >> 8) & 255), float(p & 255), float(p >> 24)} / 255.f;
    }

    static uint32_t pack(Color c) {
        auto bytes = __builtin_convertvector(simd_clamp(c, 0.f, 1.f) * 255.f + 0.5f, simd_uint4);
        return (bytes.w << 24) | (bytes.x << 16) | (bytes.y << 8) | bytes.z;
    }

    uint32_t resolve(const uint32_t *src, int x, int y) const {
        uint32_t pixel = src[y*w + x];
        if (w < 2 || h < 2) return pixel;
        auto sample = [&](int dx, int dy) {
            // Mirror the outer tap to preserve checkerboard phase.
            int i = w - 1 - std::abs(w - 1 - std::abs(x + dx));
            int j = h - 1 - std::abs(h - 1 - std::abs(y + dy));
            return unpack(src[j*w + i]);
        };
        Color c = unpack(pixel);
        Color n = sample(0,-1), s = sample(0,1), l = sample(-1,0), r = sample(1,0);
        Color other = (n + s + l + r) * 0.25f;
        float contrast = simd_reduce_max(simd_abs(c.xyz - other.xyz));
        if (contrast <= 1.f/255 || std::abs(other.w - c.w) > 0.5f/255) return pixel;
        auto difference = [](Color a, Color b) { return simd_reduce_max(simd_abs(a - b)); };
        float error = std::max({difference(n, other), difference(s, other),
                                difference(l, other), difference(r, other)});
        if (error >= 0.25f * contrast) return pixel;
        for (int dy : {-1, 1})
            for (int dx : {-1, 1})
                error = std::max(error, difference(sample(dx, dy), c));
        if (error >= 0.25f * contrast) return pixel;
        if (x >= 2) error = std::max(error, difference(sample(-2,0), c));
        if (y >= 2) error = std::max(error, difference(sample(0,-2), c));
        if (x+2 < w) error = std::max(error, difference(sample(2,0), c));
        if (y+2 < h) error = std::max(error, difference(sample(0,2), c));
        float confidence = 1.f - simd_smoothstep(0.05f, 0.25f, error / contrast);
        confidence *= simd_smoothstep(1.f/255, 5.f/255, contrast);
        c.xyz = simd_mix(c.xyz, other.xyz, 0.5f * confidence);
        return pack(c);
    }

    static Vec2 fraction(int x, int y) {
        return {x % 2 ? 0.25f : 0.75f, y % 2 ? 0.25f : 0.75f};
    }

    uint32_t reconstruct(const uint32_t *src, int x, int y) const {
        const Vec2 t = fraction(x, y);
        const int left = (x + 1) / 2 - 1, top = (y + 1) / 2 - 1;
        Color samples[4][4];
        float luma[4][4];
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i) {
                auto c = unpack(src[index(left + i - 1, top + j - 1)]);
                samples[j][i] = c;
                luma[j][i] = simd_dot(c.xyz, Vec3{0.5f, 1, 0.5f});
            }
        Color lo = 1, hi = 0;
        Vec2 gradient = 0;
        float strength = 0;
        for (int j = 1; j <= 2; ++j)
            for (int i = 1; i <= 2; ++i) {
                lo = simd_min(lo, samples[j][i]);
                hi = simd_max(hi, samples[j][i]);
                Vec2 a = {luma[j][i-1], luma[j-1][i]}, b = {luma[j][i+1], luma[j+1][i]};
                auto slope = simd_max(simd_abs(luma[j][i] - a), simd_abs(b - luma[j][i]));
                auto ratio = simd_min(simd_abs(b - a) / simd_max(slope, Vec2(1e-6f)), Vec2(1));
                float weight = (i == 1 ? 1-t.x : t.x) * (j == 1 ? 1-t.y : t.y);
                gradient += weight * (b - a);
                strength += weight * simd_dot(ratio, ratio);
            }
        Vec2 n = simd_length_squared(gradient) < 1.f / 32768 ? Vec2{1, 0} : simd_normalize(gradient);
        strength *= 0.25f * strength;
        float stretch = 1 / simd_reduce_max(simd_abs(n));
        Vec2 scale = 1.f + strength * (Vec2{stretch, 0.5f} - 1.f);
        float lobe = 0.5f - 0.29f * strength;
        Color sum = 0;
        float total = 0;
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i) {
                if ((i == 0 || i == 3) && (j == 0 || j == 3)) continue;
                auto d = Vec2{float(i - 1), float(j - 1)} - t;
                Vec2 v = Vec2{simd_dot(d, n), simd_dot(d, Vec2{-n.y, n.x})} * scale;
                float r = std::min(simd_dot(v, v), 1.f / lobe);
                float a = 1 - 0.4f * r, b = 1 - lobe * r;
                float weight = (1.5625f * a * a - 0.5625f) * b * b;
                sum += weight * samples[j][i];
                total += weight;
            }
        return pack(simd_clamp(sum / std::max(total, 1e-6f), lo, hi));
    }

    uint32_t sharpen(int x, int y) const {
        auto read = [&](int i, int j) { return unpack(easu[index(i, j, 2)]); };
        auto c = read(x, y);
        auto a = read(x-1, y).xyz, b = read(x+1, y).xyz, d = read(x, y-1).xyz, e = read(x, y+1).xyz;
        auto lo = simd_min(simd_min(a, b), simd_min(d, e));
        auto hi = simd_max(simd_max(a, b), simd_max(d, e));
        auto black = simd_min(lo, c.xyz) / simd_max(4.f * hi, Vec3(1e-6f));
        auto white = (1.f - simd_max(hi, c.xyz)) / simd_max(4.f * (1.f - lo), Vec3(1e-6f));
        float lobe = -std::clamp(simd_reduce_min(simd_min(black, white)), 0.f, 0.1875f) * std::exp2(-0.2f);
        c.xyz = (c.xyz + lobe * (a + b + d + e)) / (1 + 4 * lobe);
        return pack(c);
    }

    simd_half4 sobel(const uint32_t *src, int x, int y) const {
        auto luma = [&](int i, int j) {
            return simd_dot(unpack(src[index(i, j)]).xyz, Vec3{0.2126f, 0.7152f, 0.0722f});
        };
        float tl = luma(x-1, y-1), tr = luma(x+1, y-1), bl = luma(x-1, y+1), br = luma(x+1, y+1);
        float gx = tr - tl + 2 * (luma(x+1, y) - luma(x-1, y)) + br - bl;
        float gy = bl - tl + 2 * (luma(x, y+1) - luma(x, y-1)) + br - tr;
        Color g{luma(x, y), gx, gy, std::sqrt(gx * gx + gy * gy)};
        return __builtin_convertvector(g, simd_half4);
    }

    static Color cubic(float t) {
        float t2 = t*t, t3 = t*t2;
        return 0.5f * Color{-t + 2*t2 - t3, 2 - 5*t2 + 3*t3, t + 4*t2 - 3*t3, t3 - t2};
    }

    uint32_t anime(const uint32_t *src, int x, int y) const {
        auto grad = [&](int i, int j) { return __builtin_convertvector(gradients[index(i, j)], Color); };
        const int i = (x + 1) / 2 - 1, j = (y + 1) / 2 - 1;
        Vec2 t = fraction(x, y);
        auto a = grad(i,j), b = grad(i+1,j), c = grad(i,j+1), d = grad(i+1,j+1);
        auto g = simd_mix(simd_mix(a, b, t.x), simd_mix(c, d, t.x), t.y);
        Vec2 normal = g.yz / std::max(g.w, 1e-5f);
        Color values{a.x, b.x, c.x, d.x};
        float low = simd_reduce_min(values), high = simd_reduce_max(values);
        float contrast = (g.x - low) / std::max(high - low, 1e-5f) - 0.5f;
        Vec2 slope{simd_mix(b.w - a.w, d.w - c.w, t.y), simd_mix(c.w - a.w, d.w - b.w, t.x)};
        float thinning = simd_smoothstep(0.f, 2.f, simd_dot(slope, normal));
        float shift = (0.32f * contrast + 0.06f * thinning) * simd_smoothstep(0.08f, 1.5f, g.w);
        t = simd_clamp(t + normal * shift, 0.f, 1.f);
        Color wx = cubic(t.x), wy = cubic(t.y), sum = 0, lo = 1, hi = 0;
        for (int v = 0; v < 4; ++v)
            for (int u = 0; u < 4; ++u) {
                Color sample = unpack(src[index(i+u-1, j+v-1)]);
                sum += sample * (wx[u] * wy[v]);
                if (u >= 1 && u <= 2 && v >= 1 && v <= 2) {
                    lo = simd_min(lo, sample);
                    hi = simd_max(hi, sample);
                }
            }
        return pack(simd_clamp(sum, lo, hi));
    }

public:
    template <class Regions>
    const uint32_t *dedither(const uint32_t *src, int width, int height, unsigned scale, const Regions &damage) {
        w = width;
        h = height;
        filtered.resize(w * h);
        for (auto r : damage)
            for (unsigned y = r.y / scale; y < (r.y + r.height) / scale; ++y)
                for (unsigned x = r.x / scale; x < (r.x + r.width) / scale; ++x)
                    filtered[y*w + x] = resolve(src, x, y);
        return filtered.data();
    }

    static uint32_t displayStyle(uint32_t pixel, unsigned x, unsigned y, uint32_t style) {
        Color c = unpack(pixel);
        Vec3 rgb = c.xyz;
        if (style == UMESHU_DISPLAY_STYLE_CRT) {
            Vec3 grille = 0.955f;
            grille[x % 3] = 1.07f;
            float scan = y % 2 ? 0.935f : 1.035f;
            c.xyz = rgb * grille * scan * Vec3{1.025f, 1.f, 0.965f};
        } else if (style == UMESHU_DISPLAY_STYLE_LCD) {
            Vec3 backlight = rgb * Vec3{0.935f, 0.95f, 0.965f} + Vec3{0.034f, 0.038f, 0.045f};
            Vec3 subpixel = 1.f;
            subpixel[x % 3] = 0.972f;
            c.xyz = backlight * subpixel * (y % 3 == 2 ? 0.976f : 1.f);
        } else if (style == UMESHU_DISPLAY_STYLE_WARM_PAPER) {
            Vec3 paper{0.955f, 0.902f, 0.807f}, ink{0.047f, 0.039f, 0.032f};
            c.xyz = simd_mix(ink, paper, rgb + 0.12f * rgb * (1.f - rgb) * (2.f * rgb - 1.f));
        }
        return pack(c);
    }

    template <class Regions>
    const uint32_t *render(const uint32_t *src, int width, int height, bool fsr, const Regions &damage) {
        w = width;
        h = height;
        output.resize(4 * w * h);
        if (fsr) easu.resize(output.size());
        else gradients.resize(w * h);
        for (auto r : damage) {
            unsigned divisor = fsr ? 1 : 2;
            for (unsigned y = r.y / divisor; y < (r.y + r.height) / divisor; ++y)
                for (unsigned x = r.x / divisor; x < (r.x + r.width) / divisor; ++x) {
                    if (fsr) easu[y * 2 * w + x] = reconstruct(src, x, y);
                    else gradients[y * w + x] = sobel(src, x, y);
                }
        }
        for (auto r : damage)
            for (unsigned y = r.y; y < r.y + r.height; ++y)
                for (unsigned x = r.x; x < r.x + r.width; ++x)
                    output[y * 2 * w + x] = fsr ? sharpen(x, y) : anime(src, x, y);
        return output.data();
    }
};
