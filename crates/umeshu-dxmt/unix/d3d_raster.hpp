#pragma once

#include <chrono>
#include <thread>

namespace umeshu::dxmt_native {

// DXMT's headless WSI has no physical scanout. Model the final 5% of
// each refresh interval as blanking, using the same phase for both APIs.
template<typename Raster>
inline HRESULT rasterStatus(Raster& p, uint32_t height, uint32_t hz, bool wait) {
    using namespace std::chrono;
    if (!height) return UMESHU_D3DERR_INVALIDCALL;
    if (!hz || hz > 1000) hz = 60;
    const auto period = nanoseconds(1000000000 / hz);
    const auto active = period * 95 / 100;
    const auto now = steady_clock::now();
    const auto phase = duration_cast<nanoseconds>(now.time_since_epoch()) % period;
    if (wait) {
        std::this_thread::sleep_until(now + (active - phase) + (phase >= active ? period : nanoseconds(0)));
    } else {
        p.in_vblank = phase >= active;
        p.scan_line = p.in_vblank ? 0 : uint32_t(phase.count() * height / active.count());
    }
    return UMESHU_D3D_OK;
}

} // namespace umeshu::dxmt_native
