#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace umeshu_host {

struct SurfaceRect {
    int32_t left = 0;
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;
};

// Clip a target viewport rectangle [vp_x, vp_y, vp_w, vp_h] (which may have negative
// origins or exceed [0..view_w, 0..view_h], e.g. in ScalingMode::Fill or overhanging
// popups) against the physical view bounds, and map the visible sub-rectangle back onto
// the source buffer [0..src_w, 0..src_h].
//
// Passing strictly non-negative, in-bounds (source, destination) rectangles to
// ASurfaceTransaction_setGeometry avoids SurfaceFlinger / HWC clipping quirks across
// Android OEMs and keeps visual rendering aligned with HostSession::map_touch().
inline bool clip_surface_geometry(int32_t src_w, int32_t src_h,
                                  const int32_t (&vp)[4],
                                  int32_t view_w, int32_t view_h,
                                  SurfaceRect &out_src, SurfaceRect &out_dst) {
    if (src_w <= 0 || src_h <= 0 || vp[2] <= 0 || vp[3] <= 0 || view_w <= 0 || view_h <= 0) {
        return false;
    }

    const int64_t vp_l = vp[0];
    const int64_t vp_t = vp[1];
    const int64_t vp_r = vp_l + vp[2];
    const int64_t vp_b = vp_t + vp[3];

    const int32_t dl = int32_t(std::clamp<int64_t>(vp_l, 0, view_w));
    const int32_t dt = int32_t(std::clamp<int64_t>(vp_t, 0, view_h));
    const int32_t dr = int32_t(std::clamp<int64_t>(vp_r, dl, view_w));
    const int32_t db = int32_t(std::clamp<int64_t>(vp_b, dt, view_h));
    if (dr <= dl || db <= dt) {
        return false;
    }

    auto map_axis = [](int64_t dst_pos, int64_t origin, int64_t extent, int32_t src_extent) -> int32_t {
        if (dst_pos <= origin) return 0;
        if (dst_pos >= origin + extent) return src_extent;
        const double ratio = double(dst_pos - origin) / double(extent);
        const auto mapped = std::llround(ratio * double(src_extent));
        return int32_t(std::clamp<long long>(mapped, 0LL, static_cast<long long>(src_extent)));
    };

    int32_t sl = map_axis(dl, vp_l, vp[2], src_w);
    int32_t st = map_axis(dt, vp_t, vp[3], src_h);
    int32_t sr = map_axis(dr, vp_l, vp[2], src_w);
    int32_t sb = map_axis(db, vp_t, vp[3], src_h);

    if (sr <= sl) {
        if (sl >= src_w) sl = src_w - 1;
        sr = sl + 1;
    }
    if (sb <= st) {
        if (st >= src_h) st = src_h - 1;
        sb = st + 1;
    }

    out_src = {sl, st, sr, sb};
    out_dst = {dl, dt, dr, db};
    return true;
}

} // namespace umeshu_host
