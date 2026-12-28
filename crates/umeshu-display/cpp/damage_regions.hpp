#pragma once

#include "umeshu_display.h"

#include <algorithm>
#include <array>
#include <numeric>

namespace umeshu_display {

// All inputs are clipped image coordinates. Match regions.rs for WSI images
// acquired in arbitrary order and for builds without the Rust tracker.
class DamageRegions {
    using Rect = umeshu_display_rect;
    std::array<Rect, UMESHU_DISPLAY_MAX_DAMAGE_RECTS> rects_{};
    size_t count_ = 0;

    static uint64_t area(Rect r) { return uint64_t(r.width) * r.height; }
    static uint32_t right(Rect r) { return r.x + r.width; }
    static uint32_t bottom(Rect r) { return r.y + r.height; }
    static bool overlaps(Rect a, Rect b) {
        return a.x < right(b) && b.x < right(a) && a.y < bottom(b) && b.y < bottom(a);
    }
    static Rect unite(Rect a, Rect b) {
        const auto x = std::min(a.x, b.x), y = std::min(a.y, b.y);
        return {x, y, std::max(right(a), right(b)) - x, std::max(bottom(a), bottom(b)) - y};
    }
    Rect remove(size_t i) {
        const auto r = rects_[i];
        rects_[i] = rects_[--count_];
        return r;
    }

    void add(Rect r) {
        for (;;) {
            size_t i = 0;
            for (; i < count_; ++i) {
                const auto a = rects_[i];
                if (overlaps(a, r) || area(unite(a, r)) == area(a) + area(r)) break;
            }
            if (i < count_) {
                r = unite(remove(i), r);
                continue;
            }
            if (count_ < rects_.size()) {
                rects_[count_++] = r;
                return;
            }
            // Only a ninth disjoint piece permits overdraw. Minimize added
            // area over all pairs, then absorb any new intersections.
            uint64_t best = UINT64_MAX;
            size_t first = 0, second = count_;
            for (size_t a = 0; a < count_; ++a) {
                for (size_t b = a + 1; b <= count_; ++b) {
                    const auto other = b == count_ ? r : rects_[b];
                    const auto cost = area(unite(rects_[a], other)) - area(rects_[a]) - area(other);
                    if (cost < best) {
                        best = cost;
                        first = a;
                        second = b;
                    }
                }
            }
            if (second < count_) std::swap(r, rects_[second]);
            r = unite(remove(first), r);
        }
    }

public:
    DamageRegions() = default;
    explicit DamageRegions(Rect r) { include(r); }
    const Rect *begin() const { return rects_.data(); }
    const Rect *end() const { return begin() + count_; }
    size_t size() const { return count_; }
    Rect bounds() const {
        Rect result{};
        for (auto r : *this) result = result.width ? unite(result, r) : r;
        return result;
    }

    void include(Rect r) {
        if (!area(r)) return;
        for (auto a : *this) {
            if (!overlaps(a, r)) continue;
            // Keep L-shaped unions exact by inserting only uncovered strips.
            const auto top = std::max(r.y, a.y), base = std::min(bottom(r), bottom(a));
            if (r.y < top) include({r.x, r.y, r.width, top - r.y});
            if (base < bottom(r)) include({r.x, base, r.width, bottom(r) - base});
            if (r.x < a.x) include({r.x, top, a.x - r.x, base - top});
            if (right(a) < right(r)) include({right(a), top, right(r) - right(a), base - top});
            return;
        }
        add(r);
    }
    void include(const DamageRegions &other) {
        for (auto r : other) include(r);
    }

    // Combine a device's per-axis render granularity with the compute tile.
    // Clipping the last tile also handles non-power-of-two and tiny images.
    DamageRegions aligned(uint32_t width, uint32_t height, uint32_t gx, uint32_t gy) const {
        auto step = [](uint32_t g) {
            return std::lcm<uint64_t>(UMESHU_DISPLAY_TILE_SIZE, std::max(1u, g));
        };
        const auto dx = step(gx), dy = step(gy);
        DamageRegions result;
        for (auto r : *this) {
            const uint32_t x = r.x / dx * dx, y = r.y / dy * dy;
            const uint32_t x1 = std::min<uint64_t>(width, (right(r) + dx - 1) / dx * dx);
            const uint32_t y1 = std::min<uint64_t>(height, (bottom(r) + dy - 1) / dy * dy);
            if (x1 > x && y1 > y) result.include({x, y, x1 - x, y1 - y});
        }
        return result;
    }
};

} // namespace umeshu_display
