#import "umeshu_macos.h"
#include <array>
#include <algorithm>
#import <QuartzCore/QuartzCore.h>
#import <IOSurface/IOSurface.h>
#import <IOKit/hidsystem/IOLLEvent.h>
#import <Metal/Metal.h>
#include "umeshu_socket.h"
#include "frame_policy.hpp"
#include <cassert>
#include <thread>
#include <vector>

static umeshu_macos_stats stats(UmeshuMacHost *host) {
    umeshu_macos_stats s{};
    assert(umeshu_macos_host_get_stats(host, &s));
    return s;
}

static uint32_t pixel(CALayer *layer, unsigned x, unsigned y) {
    if (CFGetTypeID((__bridge CFTypeRef)layer.contents) == CGImageGetTypeID()) {
        CGImageRef bitmap = (__bridge CGImageRef)layer.contents;
        CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(bitmap));
        uint32_t pixel;
        memcpy(&pixel, CFDataGetBytePtr(data) + y * CGImageGetBytesPerRow(bitmap) + x * 4, 4);
        CFRelease(data);
        return pixel;
    }
    IOSurfaceRef image = (__bridge IOSurfaceRef)layer.contents;
    assert(image && IOSurfaceGetPixelFormat(image) == 'BGRA' && IOSurfaceGetBytesPerRow(image) % 64 == 0);
    assert(!IOSurfaceLock(image, kIOSurfaceLockReadOnly, nullptr));
    auto bytes = static_cast<const uint8_t *>(IOSurfaceGetBaseAddress(image));
    uint32_t value;
    memcpy(&value, bytes + y * IOSurfaceGetBytesPerRow(image) + x * 4, 4);
    assert(!IOSurfaceUnlock(image, kIOSurfaceLockReadOnly, nullptr));
    return value;
}

static std::vector<uint32_t> snapshot(CALayer *layer, unsigned w, unsigned h) {
    if (CFGetTypeID((__bridge CFTypeRef)layer.contents) == CGImageGetTypeID()) {
        CGImageRef bitmap = (__bridge CGImageRef)layer.contents;
        assert(CGImageGetWidth(bitmap) == w && CGImageGetHeight(bitmap) == h);
        CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(bitmap));
        std::vector<uint32_t> result(w * h);
        for (unsigned y = 0; y < h; ++y)
            memcpy(result.data() + y * w, CFDataGetBytePtr(data) + y * CGImageGetBytesPerRow(bitmap), w * 4);
        CFRelease(data);
        return result;
    }
    assert(CFGetTypeID((__bridge CFTypeRef)layer.contents) == IOSurfaceGetTypeID());
    IOSurfaceRef image = (__bridge IOSurfaceRef)layer.contents;
    assert(IOSurfaceGetWidth(image) == w && IOSurfaceGetHeight(image) == h);
    assert(IOSurfaceGetPixelFormat(image) == 'BGRA');
    assert(!IOSurfaceLock(image, kIOSurfaceLockReadOnly, nullptr));
    auto base = static_cast<const uint8_t *>(IOSurfaceGetBaseAddress(image));
    std::vector<uint32_t> result(w * h);
    for (unsigned y = 0; y < h; ++y)
        memcpy(result.data() + y * w, base + y * IOSurfaceGetBytesPerRow(image), w * 4);
    assert(!IOSurfaceUnlock(image, kIOSurfaceLockReadOnly, nullptr));
    return result;
}

static void assertNear(uint32_t actual, uint32_t expected) {
    // Allow for rounding of the intermediate texture and fused operations.
    for (unsigned shift = 0; shift < 32; shift += 8)
        assert(std::abs(int((actual >> shift) & 255) - int((expected >> shift) & 255)) <= 2);
}

static void fillTest() {
    auto host = umeshu_macos_host_new(19, 13);
    auto session = umeshu_host_session_new(19, 13);
    auto view = (__bridge_transfer UmeshuMetalView *)umeshu_macos_host_create_view(host, 100, 51);
    assert(view.isFlipped && view.layer.masksToBounds);
    CALayer *child = view.layer.sublayers.firstObject;
    assert(child);
    int32_t r[4], ref[4];
    assert(umeshu_macos_host_set_scaling_mode(host, 3, r));
    assert(umeshu_host_session_set_scaling_mode(session, 3, nullptr) == 0);
    for (NSSize size : {NSMakeSize(100, 51), NSMakeSize(51, 100)}) {
        view.frameSize = size;
        assert(umeshu_macos_host_set_view_size(host, size.width, size.height, 1, r));
        assert(umeshu_host_session_set_view_size(session, size.width, size.height, ref));
        assert(!memcmp(r, ref, sizeof(r)) && (r[0] < 0 || r[1] < 0));
        CGFloat y = view.layer.geometryFlipped ? ref[1] : size.height - ref[1] - ref[3];
        assert(CGRectEqualToRect(child.frame, CGRectMake(ref[0], y, ref[2], ref[3])));
        for (float x : {-1.f, 0.f, 25.5f, 50.f, 99.f, 100.f})
            for (float py : {-1.f, 0.f, 25.5f, 50.f, 99.f, 100.f}) {
                int32_t a, b, cx, cy, tile;
                int mapped = umeshu_host_session_map_touch(session, x, py, &cx, &cy, &tile);
                assert(umeshu_macos_host_map_pointer(host, x, py, &a, &b) == mapped);
                if (mapped) assert(a == cx && b == cy);
            }
    }
    CALayer *container = [CALayer layer], *content = [CALayer layer];
    container.frame = CGRectMake(0, 0, 50, 25.5);
    [container addSublayer:content];
    assert(umeshu_macos_host_attach_layer(host, (__bridge void *)content));
    assert(umeshu_macos_host_set_view_size(host, 100, 51, 2, r));
    assert(container.masksToBounds && CGRectEqualToRect(content.frame, CGRectMake(0, -4, 50, 34)));
    container.geometryFlipped = YES;
    assert(umeshu_macos_host_set_view_size(host, 100, 51, 2, r));
    assert(CGRectEqualToRect(content.frame, CGRectMake(0, -4.5, 50, 34)));
    umeshu_host_session_free(session);
    umeshu_macos_host_free(host);
}

extern size_t testDamage(UmeshuMacHost *, bool, umeshu_display_rect *, uint32_t *);
extern void testForceCpu(UmeshuMacHost *);

static void configTest() {
    char directory[] = "/tmp/umeshu-display.XXXXXX";
    assert(mkdtemp(directory));
    NSString *file = [@(directory) stringByAppendingPathComponent:@"display.conf"];
    const char *path = file.fileSystemRepresentation;
    auto contents = [&] {
        return [NSString stringWithContentsOfFile:file encoding:NSUTF8StringEncoding error:nil];
    };
    assert(!umeshu_macos_write_display_config(path, 1, 1, 0));
    assert([contents() isEqual:@"upscaler=fsr1\ndedup=1\ndamage_overlay=0\n"]);
    NSArray *names = @[@"none", @"crt", @"lcd", @"warm_paper"];
    for (uint32_t i = 0; i < names.count; ++i) {
        assert(!umeshu_macos_write_display_config_ex(path, 2, 0, 1, i % 2, i));
        NSString *expected = [NSString stringWithFormat:
            @"upscaler=anime4k_fast\ndedup=0\ndamage_overlay=1\ndedither=%u\nstyle=%@\n", i % 2, names[i]];
        assert([contents() isEqual:expected]);
    }
    NSString *last = contents();
    assert(umeshu_macos_write_display_config_ex(path, 3, 1, 0, 0, 0) == -EINVAL);
    assert(umeshu_macos_write_display_config_ex(path, 0, 1, 0, 1, 4) == -EINVAL);
    assert(umeshu_macos_write_display_config_ex(nullptr, 0, 1, 0, 0, 0) == -EINVAL);
    assert([contents() isEqual:last]);
    assert(!unlink(path) && !rmdir(directory));
    puts("legacy and extended display.conf passed");
}

static void effectsTest(bool cpu) {
    constexpr unsigned w = 83, h = 45;
    auto host = umeshu_macos_host_new(w, h);
    if (cpu) testForceCpu(host);
    CALayer *layer = [CALayer layer];
    assert(umeshu_macos_host_attach_layer(host, (__bridge void *)layer));
    assert(!umeshu_macos_host_set_display_style(host, 4));
    assert(!umeshu_macos_host_set_dedither_enabled(host, 2));
    auto present = [&](const uint32_t *p, unsigned width, unsigned height) {
        return umeshu_macos_host_present_rgba(host, reinterpret_cast<const uint8_t *>(p),
                                              width, height, width, nullptr, 0);
    };
    uint32_t tiny[] = {0xff0000ff, 0xffff0000, 0xffff0000, 0xff0000ff};
    assert(present(tiny, 2, 2) == 1);
    assert(umeshu_macos_host_set_dedither_enabled(host, 1));
    for (auto p : snapshot(layer, 2, 2)) assertNear(p, 0xff800080);
    assert(!present(tiny, 2, 2));
    tiny[0] = 0x7f0000ff;
    assert(present(tiny, 2, 2) == 1 && pixel(layer, 0, 0) == 0x7fff0000);

    std::vector<uint32_t> pixels(w*h, 0xffc08040);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 32; x < w; ++x)
            pixels[y*w+x] = x < 48 ? 0xff101010 : (x+y)%2 ? 0xff404040 : 0xffc0c0c0;
    auto submit = [&] { return present(pixels.data(), w, h); };
    assert(submit() == 1 && !submit());
    assert(pixel(layer, 31, 22) == 0xff4080c0 && pixel(layer, 32, 22) == 0xff101010);
    // RGB reference values at (0,0), (1,1), (2,2), after unorm conversion.
    constexpr uint32_t samples[][3] = {
        {0xff4080c0, 0xff4080c0, 0xff4080c0},
        {0xff497fb7, 0xff3b80a5, 0xff417fcd},
        {0xff4383c5, 0xff4580c5, 0xff4380bb},
        {0xff43789f, 0xff43789f, 0xff43789f},
    };
    for (auto mode : {UMESHU_DISPLAY_UPSCALER_OFF, UMESHU_DISPLAY_UPSCALER_FSR1,
                      UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST}) {
        assert(umeshu_macos_host_set_upscaler_mode(host, mode));
        unsigned scale = mode ? 2 : 1;
        auto image = [&] { return snapshot(layer, w*scale, h*scale); };
        auto clean = image();
        assertNear(clean.back(), 0xff808080);
        for (uint32_t style : {UMESHU_DISPLAY_STYLE_CRT, UMESHU_DISPLAY_STYLE_LCD,
                               UMESHU_DISPLAY_STYLE_WARM_PAPER, UMESHU_DISPLAY_STYLE_NONE}) {
            auto frames = stats(host).full_frames;
            assert(umeshu_macos_host_set_display_style(host, style));
            assert(umeshu_macos_host_set_display_style(host, style));
            assert(stats(host).full_frames == frames + 1 && !submit());
            auto styled = image();
            for (unsigned i = 0; i < 3; ++i) assertNear(styled[i*w*scale+i], samples[style][i]);
            if (!style) assert(styled == clean);

            // Cross a tile boundary. The neighbouring checker phase must be
            // recomputed from raw pixels, including after all slots rotate.
            for (int i = 0; i < 6; ++i) {
                pixels[16*w+64] ^= 0xffffff;
                auto incremental = stats(host).incremental_frames;
                assert(submit() == 1 && stats(host).incremental_frames == incremental + 1);
                assert(stats(host).last_dirty_tiles == 1);
                umeshu_display_rect damage[UMESHU_DISPLAY_MAX_DAMAGE_RECTS];
                uint32_t groups = 0;
                assert(testDamage(host, false, damage, &groups) == 1);
                assert(damage[0].x == 56*scale && damage[0].width == 24*scale);
                if (stats(host).metal_active) assert(groups == 9);
                if (i == 0) {
                    auto partial = image();
                    assert(partial[16*scale*w*scale+63*scale] != styled[16*scale*w*scale+63*scale]);
                    assert(umeshu_macos_host_set_dedither_enabled(host, 0));
                    assert(umeshu_macos_host_set_dedither_enabled(host, 1));
                    assert(image() == partial);
                }
                assert(!submit());
            }
            assert(image() == styled);
        }
    }

    assert(umeshu_macos_host_set_upscaler_mode(host, 0));
    // A sustained full-screen animation normally enters Metal passthrough.
    // Each effect alone must keep the raw comparison active.
    auto animate = [&] {
        for (int i = 0; i < 10; ++i) {
            for (auto &p : pixels) p ^= 0xffffff;
            assert(submit() == 1);
        }
    };
    animate();
    assert(!submit() && pixel(layer, w-1, h-1) == 0xff808080);
    assert(umeshu_macos_host_set_dedither_enabled(host, 0));
    assert(pixel(layer, w-1, h-1) == pixels.back());
    assert(umeshu_macos_host_set_display_style(host, UMESHU_DISPLAY_STYLE_CRT));
    animate();
    assert(!submit());
    assertNear(pixel(layer, 0, 0), samples[1][0]);
    assert(umeshu_macos_host_set_display_style(host, UMESHU_DISPLAY_STYLE_NONE));
    animate();
    assert(stats(host).metal_active == (!cpu && bool(MTLCreateSystemDefaultDevice())));
    assert(submit() == int(stats(host).metal_active));
    // Switch effects on again while Metal is bypassing the differencer.
    assert(umeshu_macos_host_set_dedither_enabled(host, 1));
    if (stats(host).metal_active) assert(submit() == 1);
    assert(!submit() && pixel(layer, w-1, h-1) == 0xff808080);

    assert(umeshu_macos_host_set_dedup_enabled(host, 0));
    auto staticFrames = [&](bool overlay) {
        // Initialize all four slots, then change one tile and rotate back to it.
        for (int i = 0; i < 4; ++i) assert(submit() == 1);
        auto expected = snapshot(layer, w, h);
        pixels[18*w+18] ^= 0xffffff;
        assert(submit() == 1 && stats(host).last_dirty_tiles == 1);
        if (overlay) {
            assert(pixel(layer, 16, 16) == 0xffff0000);
            expected[18*w+18] ^= 0xffffff;
        } else {
            expected = snapshot(layer, w, h);
        }
        const auto before = stats(host);
        for (unsigned i = 1; i <= 4; ++i) {
            assert(submit() == 1);
            const auto s = stats(host);
            assert(s.full_frames == before.full_frames && s.incremental_frames == before.incremental_frames+i);
            umeshu_display_rect regions[UMESHU_DISPLAY_MAX_DAMAGE_RECTS];
            assert(!s.last_dirty_tiles && testDamage(host, false, regions, nullptr) == 0);
            assert(testDamage(host, true, regions, nullptr) == (i < 4 ? 1u : 0u));
            assert(snapshot(layer, w, h) == expected);
        }
    };
    staticFrames(false);
    assert(umeshu_macos_host_set_dedither_enabled(host, 0));
    assert(umeshu_macos_host_set_display_style(host, UMESHU_DISPLAY_STYLE_LCD));
    staticFrames(false);
    assert(umeshu_macos_host_set_display_style(host, UMESHU_DISPLAY_STYLE_NONE));
    assert(umeshu_macos_host_set_damage_overlay(host, 1) && submit() == 1);
    assert(pixel(layer, w-1, h-2) == 0xffff0000 && pixel(layer, w-2, h-1) == 0xffff0000);
    assert(pixel(layer, w-2, h-2) != 0xffff0000);
    staticFrames(true);
    printf("de-dithering, styles and retained tiles passed (Metal %u)\n", stats(host).metal_active);
    umeshu_macos_host_free(host);
}

static void cornerTest(uint32_t mode) {
    constexpr unsigned w = 83, h = 45; // 11 columns, 66 tiles, no row padding.
    auto host = umeshu_macos_host_new(w, h);
    CALayer *layer = [CALayer layer];
    assert(umeshu_macos_host_attach_layer(host, (__bridge void *)layer));
    assert(umeshu_macos_host_set_upscaler_mode(host, mode));
    std::vector<uint32_t> pixels(w * h, 0xff202020);
    auto present = [&] {
        return umeshu_macos_host_present_rgba(host, reinterpret_cast<uint8_t *>(pixels.data()),
                                              w, h, w, nullptr, 0);
    };
    assert(present() == 1);
    const unsigned scale = mode ? 2 : 1, side = mode ? 32 : 8;
    const unsigned left = mode ? 144 : 80, top = mode ? 64 : 40;
    for (unsigned i = 1; i <= 10; ++i) {
        pixels.front() += 0x00080808;
        pixels.back() += 0x00040404;
        assert(present() == 1);
        auto s = stats(host);
        assert(s.last_total_tiles == 66 && s.metal_active == bool(MTLCreateSystemDefaultDevice()));
        // Unfiltered Metal enters adaptive passthrough after 8 consecutive changed frames.
        if (!mode && s.metal_active && i > 8) {
            assert(s.incremental_frames == 8 && s.full_frames == 1 + (i - 8) &&
                   s.last_dirty_tiles == 66);
        } else {
            assert(s.incremental_frames == i && s.full_frames == 1 && s.last_dirty_tiles == 2);
            umeshu_display_rect regions[UMESHU_DISPLAY_MAX_DAMAGE_RECTS];
            uint32_t groups = 0;
            assert(testDamage(host, false, regions, &groups) == 2);
            if (s.metal_active) assert(groups == (mode ? 8u : 2u));
            if (regions[0].x) std::swap(regions[0], regions[1]);
            assert(!regions[0].x && !regions[0].y && regions[0].width == side && regions[0].height == side);
            assert(regions[1].x == left && regions[1].y == top &&
                   regions[1].width == scale * w - left && regions[1].height == scale * h - top);
            assert(testDamage(host, true, regions, nullptr) == (i < 4 ? 1u : 2u));
        }
        auto image = snapshot(layer, scale * w, scale * h);
        if (!mode) assert(image == pixels);
        assert(image.front() == pixels.front() && image.back() == pixels.back());
        assert(image[image.size()/2] == 0xff202020);
    }
    auto incremental = snapshot(layer, scale * w, scale * h);
    assert(umeshu_macos_host_set_damage_overlay(host, 1) && present() == 1);
    pixels.front()++;
    pixels.back()++;
    assert(present() == 1);
    assert(pixel(layer, 0, 0) == 0xffff0000 && pixel(layer, scale*w-1, scale*h-1) == 0xffff0000);
    assert(pixel(layer, scale*40, scale*24) == 0xff202020);
    pixels.front()--;
    pixels.back()--;
    assert(umeshu_macos_host_set_damage_overlay(host, 0) && present() == 1);
    assert(snapshot(layer, scale * w, scale * h) == incremental);
    if (!mode) {
        // Nine separated tiles force the planner to merge a pair. The HUD
        // must leave the gap between the two original tiles untouched.
        assert(umeshu_macos_host_set_damage_overlay(host, 1) && present() == 1);
        for (unsigned y : {0u, 16u, 32u})
            for (unsigned x : {0u, 32u, 64u}) pixels[y*w+x]++;
        assert(present() == 1);
        umeshu_display_rect regions[UMESHU_DISPLAY_MAX_DAMAGE_RECTS];
        uint32_t groups = 0;
        assert(testDamage(host, false, regions, &groups) == UMESHU_DISPLAY_MAX_DAMAGE_RECTS);
        if (stats(host).metal_active) assert(groups == 9);
        auto image = snapshot(layer, w, h);
        for (unsigned y = 0; y < h; y += 8)
            for (unsigned x = 0; x < w; x += 8)
                assert((image[y*w+x] == 0xffff0000) == (y%16 == 0 && x%32 == 0));
    }
    umeshu_macos_host_free(host);
}

static void videoTest(bool cpu) {
    constexpr unsigned w = 1280, h = 17;
    auto host = umeshu_macos_host_new(w, h);
    if (cpu) testForceCpu(host);
    CALayer *layer = [CALayer layer];
    assert(umeshu_macos_host_attach_layer(host, (__bridge void *)layer));
    auto filter = [&] { return umeshu_macos_host_get_effective_upscaler(host); };
    std::vector<uint32_t> pixels(w*h, 0xff000000);
    auto present = [&] {
        return umeshu_macos_host_present_rgba(host, reinterpret_cast<uint8_t *>(pixels.data()),
                                              w, h, w, nullptr, 0);
    };
    auto checkBilinear = [&] {
        auto output = snapshot(layer, 2*w, 2*h);
        // Independent reference, including the outer half-pixels.
        for (int y = 0; y < int(2*h); ++y)
            for (int x = 0; x < int(2*w); ++x) {
                auto sample = [&](int i, int j, unsigned shift) {
                    auto p = pixels[std::clamp(j, 0, int(h)-1)*w + std::clamp(i, 0, int(w)-1)];
                    unsigned channel = shift == 0 ? 16 : shift == 16 ? 0 : shift;
                    return (p >> channel) & 255;
                };
                unsigned expected = 0;
                for (unsigned shift = 0; shift < 32; shift += 8) {
                    int i = x/2, j = y/2, u = i + (x%2 ? 1 : -1), v = j + (y%2 ? 1 : -1);
                    unsigned sum = 9*sample(i,j,shift) + 3*sample(u,j,shift) +
                                   3*sample(i,v,shift) + sample(u,v,shift);
                    expected |= ((sum + 8)/16) << shift;
                }
                assert(output[y*2*w+x] == expected);
            }
    };
    for (unsigned i = 0; i < pixels.size(); ++i) pixels[i] |= (i*0x3791ab) & 0xffffff;
    for (auto mode : {UMESHU_DISPLAY_UPSCALER_FSR1, UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST}) {
        assert(umeshu_macos_host_set_upscaler_mode(host, mode));
        if (!stats(host).presented_frames) assert(present() == 1);
        auto original = snapshot(layer, 2*w, 2*h);
        assert(filter() == mode && umeshu_macos_host_set_video_hint(host, 1));
        assert(filter() == UMESHU_DISPLAY_UPSCALER_BILINEAR && present() == 1);
        checkBilinear();
        assert(snapshot(layer, 2*w, 2*h) != original);
        pixels[w*8+7] ^= 0xff;
        assert(present() == 1);
        checkBilinear();
        assert(snapshot(layer, 2*w, 2*h) != original);
        pixels[w*8+7] ^= 0xff;
        assert(umeshu_macos_host_set_video_hint(host, 0) && filter() == mode && present() == 1);
        assert(snapshot(layer, 2*w, 2*h) == original);
    }
    for (int i = 0; i < 3; ++i) {
        for (auto &p : pixels) p ^= 0xffffff;
        assert(present() == 1);
    }
    assert(filter() == UMESHU_DISPLAY_UPSCALER_BILINEAR);
    checkBilinear();
    for (int i = 0; i < 5; ++i) assert(!present());
    assert(present() == 1 && filter() == UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST);
    assert(umeshu_macos_host_set_upscaler_mode(host, 0));
    assert(umeshu_macos_host_set_video_hint(host, 1) && !filter());
    assert(umeshu_macos_host_set_upscaler_mode(host, UMESHU_DISPLAY_UPSCALER_FSR1));
    assert(umeshu_macos_host_set_video_hint(host, 1));
    assert(umeshu_macos_host_set_dedither_enabled(host, 1));
    assert(umeshu_macos_host_set_display_style(host, UMESHU_DISPLAY_STYLE_LCD));
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x)
            pixels[y*w+x] = (x+y)%2 ? 0xffe0a060 : 0xffa06020;
    assert(filter() == UMESHU_DISPLAY_UPSCALER_BILINEAR && present() == 1 && !present());
    assertNear(pixel(layer, 0, 0), 0xff4383c5);
    assertNear(pixel(layer, 1, 1), 0xff4580c5);
    assert(stats(host).metal_active == (!cpu && bool(MTLCreateSystemDefaultDevice())));
    umeshu_macos_host_free(host);
}

static void upscalerTest() {
    constexpr unsigned w = 83, h = 45, stride = 89;
    auto host = umeshu_macos_host_new(w, h);
    CALayer *layer = [CALayer layer];
    assert(umeshu_macos_host_attach_layer(host, (__bridge void *)layer));
    assert(umeshu_macos_host_set_upscaler_mode(host, UMESHU_DISPLAY_UPSCALER_FSR1));
    assert(umeshu_macos_host_set_upscaler_mode(host, UINT32_MAX) == 0);
    assert(umeshu_macos_host_set_display_style(host, UINT32_MAX) == 0);
    assert(umeshu_macos_host_get_effective_upscaler(host) == UMESHU_DISPLAY_UPSCALER_FSR1);
    std::vector<uint32_t> pixels(stride * h, 0xff102030);
    auto present = [&](const umeshu_dirty_rect *hint = nullptr) {
        return umeshu_macos_host_present_rgba(host, reinterpret_cast<const uint8_t *>(pixels.data()),
                                              w, h, stride, hint, hint ? 1 : 0);
    };
    assert(present() == 1 && stats(host).full_frames == 1);
    assert(snapshot(layer, 2 * w, 2 * h) == std::vector<uint32_t>(4 * w * h, 0xff302010));
    assert(!present() && stats(host).deduplicated_frames == 1);
    umeshu_dirty_rect patch{16, 16, 8, 8};
    for (unsigned y = 16; y < 24; ++y)
        for (unsigned x = 16; x < 24; ++x)
            pixels[y * stride + x] = 0xff8080e0;
    assert(present(&patch) == 1);
    assert(stats(host).incremental_frames == 1 && stats(host).last_dirty_tiles == 1);
    assert(pixel(layer, 40, 40) == 0xffe08080 && pixel(layer, 0, 0) == 0xff302010);
    assertNear(pixel(layer, 32, 40), 0xffcc7574);

    // Rotate beyond all four slots, including the partial bottom-right tile.
    for (unsigned i = 0; i < 8; ++i) {
        for (unsigned y = h - 4; y < h; ++y)
            pixels[y * stride + w - 1 - i] = 0xff5599dd;
        assert(present() == 1);
        assert(pixel(layer, 40, 40) == 0xffe08080);
    }
    auto fsr = snapshot(layer, 2 * w, 2 * h);
    assert(fsr.back() == 0xffdd9955);
    auto frames = stats(host).presented_frames;
    assert(umeshu_macos_host_set_upscaler_mode(host, UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST));
    assert(stats(host).presented_frames == frames + 1 && !present());
    auto anime = snapshot(layer, 2 * w, 2 * h);
    assert(anime != fsr && anime.back() == 0xffdd9955 && pixel(layer, 40, 40) == 0xffe08080);
    assert(umeshu_macos_host_set_upscaler_mode(host, UMESHU_DISPLAY_UPSCALER_FSR1));
    assert(snapshot(layer, 2 * w, 2 * h) == fsr); // Incremental matches a fresh full render.
    assert(umeshu_macos_host_set_damage_overlay(host, 1) && present() == 1);
    assert(pixel(layer, 0, 0) == 0xffff0000 && !present());
    for (unsigned i = 0; i < 5; ++i) {
        pixels[16 * stride + 16 + i]++;
        assert(present() == 1);
        assert(pixel(layer, 0, 0) == 0xff302010 && pixel(layer, 16, 16) == 0xffff0000);
    }
    assert(umeshu_macos_host_set_damage_overlay(host, 0) && present() == 1);
    assert(pixel(layer, 16, 16) == 0xff302010);
    assert(umeshu_macos_host_set_upscaler_mode(host, UMESHU_DISPLAY_UPSCALER_OFF));
    assert(snapshot(layer, w, h).back() == 0xffdd9955 && !present());
    assert(stats(host).metal_active == bool(MTLCreateSystemDefaultDevice()));
    umeshu_macos_host_free(host);
    puts("RGBA upscaling and retained mode changes passed");
}

template <class T> static T receive(int fd, uint16_t kind) {
    umeshu_sock_reader r{};
    assert(umeshu_sock_receive(fd, &r, umeshu_sock_deadline(3000)) == 1);
    assert(r.header.kind == kind && r.header.payload_len == sizeof(T) && !r.fd_count);
    T payload;
    memcpy(&payload, r.payload, sizeof(payload));
    return payload;
}

template <class T> static void sendPacket(int fd, uint16_t kind, const T &data) {
    assert(!umeshu_sock_send(fd, kind, &data, sizeof(data)));
}

static void registerFd(int fd, int file, umeshu_buffer_register_payload r) {
    umeshu_packet_header h{UMESHU_PROTOCOL_MAGIC, UMESHU_PROTOCOL_VERSION, UMESHU_MSG_BUFFER_REGISTER, 1,
                           sizeof(r)};
    iovec vec[] = {{&h, sizeof(h)}, {&r, sizeof(r)}};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(file))]{};
    msghdr msg{};
    msg.msg_iov = vec;
    msg.msg_iovlen = 2;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);
    auto c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(file));
    memcpy(CMSG_DATA(c), &file, sizeof(file));
    assert(sendmsg(fd, &msg, 0) == ssize_t(sizeof(h) + sizeof(r)));
}

static void waitFrame(UmeshuMacHost *host, uint64_t expected) {
    auto deadline = umeshu_sock_deadline(3000);
    while (stats(host).presented_frames < expected && umeshu_sock_now_ms() < deadline)
        usleep(1000);
    assert(stats(host).presented_frames == expected);
}

extern uint64_t testSocketEvents(UmeshuMacHost *);

static void socketPairs(UmeshuMacHost *host, int &first, int &second, int &third) {
    std::array<int, 3> peers;
    int index = 0;
    for (int *client : {&first, &second, &third}) {
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
        *client = pair[0];
        peers[index++] = pair[1];
    }
    extern void startSocketPairs(UmeshuMacHost *, const std::array<int, 3> &);
    startSocketPairs(host, peers);
}

static void drainMainQueue() {
    __block bool done = false;
    dispatch_async(dispatch_get_main_queue(), ^{ done = true; });
    auto deadline = umeshu_sock_deadline(3000);
    while (!done && umeshu_sock_now_ms() < deadline)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, true);
    assert(done);
}

static void fastForwardTest() {
    auto host = umeshu_macos_host_new(64, 64);
    int fd, other, last;
    socketPairs(host, fd, other, last);
    auto connectPeer = [](int client) {
        sendPacket(client, UMESHU_MSG_HANDSHAKE,
                   umeshu_handshake_payload{uint32_t(getpid()), UMESHU_ROLE_EXTERNAL_RENDERER});
        receive<umeshu_handshake_ack_payload>(client, UMESHU_MSG_HANDSHAKE_ACK);
        receive<umeshu_surface_delivered_payload>(client, UMESHU_MSG_SURFACE_DELIVERED);
    };
    connectPeer(fd);
    auto view = (__bridge_transfer UmeshuMetalView *)umeshu_macos_host_create_view(host, 64, 64);
    struct Observer {
        UmeshuMacHost *host;
        __weak UmeshuMetalView *view;
        unsigned changes = 0;
        bool main = true;
    } storage{host, view};
    auto &observer = storage;
    umeshu_macos_host_set_fast_forward_callback(host, [](void *context, int32_t held) {
        auto &state = *static_cast<Observer *>(context);
        assert(held == int32_t(state.changes % 2 == 0));
        assert(state.view.fastForwardHeld == held);
        ++state.changes;
        state.main = NSThread.isMainThread;
        if (!held) umeshu_macos_host_release_held_inputs(state.host);
    }, &observer);
    __weak UmeshuMetalView *weakView = view;
    __block unsigned changes = 0;
    view.onFastForwardChanged = ^(BOOL held) {
        assert(NSThread.isMainThread && weakView.fastForwardHeld == held);
        assert(held == (changes % 2 == 0));
        ++changes;
    };
    auto press = ^{
        unsigned before = changes;
        view.fastForwardHeld = YES;
        view.fastForwardHeld = YES;
        assert(view.fastForwardHeld && changes == before + 1 && observer.changes == changes);
        assert(observer.main);
    };
    auto release = ^(void (^action)(void)) {
        press();
        unsigned before = changes;
        action();
        action();
        assert(!view.fastForwardHeld && changes == before + 1 && observer.changes == changes);
        assert(observer.main);
    };
    release(^{ view.fastForwardHeld = NO; });
    release(^{ [view resignFirstResponder]; });
    release(^{ [view viewWillMoveToWindow:nil]; });
    release(^{ umeshu_macos_host_release_held_inputs(host); });
    release(^{
        [NSNotificationCenter.defaultCenter postNotificationName:NSApplicationWillResignActiveNotification
                                                          object:nil];
    });

    press();
    close(fd);
    auto deadline = umeshu_sock_deadline(3000);
    while (!testSocketEvents(host) && umeshu_sock_now_ms() < deadline) usleep(1000);
    // The worker publishes the event after its callback has returned.
    assert(testSocketEvents(host) == 1 && !view.fastForwardHeld && !observer.main);
    assert(observer.changes == changes + 1);
    drainMainQueue();
    assert(observer.changes == changes);
    view.fastForwardHeld = YES; // No admitted peer.
    assert(!view.fastForwardHeld && observer.changes == changes);

    connectPeer(other);
    press();
    close(last); // Dropping an unrelated peer must preserve the held key.
    deadline = umeshu_sock_deadline(3000);
    while (testSocketEvents(host) < 2 && umeshu_sock_now_ms() < deadline) usleep(1000);
    assert(testSocketEvents(host) == 2 && view.fastForwardHeld && observer.changes == changes);
    std::thread([host] { umeshu_macos_host_release_held_inputs(host); }).join();
    assert(observer.changes == changes + 1 && !observer.main);
    // Replacing the view cancels its queued release without clearing the C observer.
    unsigned before = observer.changes;
    @autoreleasepool {
        auto temporary = (__bridge_transfer UmeshuMetalView *)umeshu_macos_host_create_view(host, 64, 64);
        observer.view = temporary;
        drainMainQueue();
        assert(observer.changes == changes + 1);
        temporary.onFastForwardChanged = ^(BOOL held) { assert(held); };
        temporary.fastForwardHeld = YES;
        assert(observer.changes == before + 1);
    }
    // Deallocation releases the key for the C observer only.
    assert(!observer.view && observer.changes == before + 2);
    auto replacement = (__bridge_transfer UmeshuMetalView *)umeshu_macos_host_create_view(host, 64, 64);
    observer.view = replacement;
    before = observer.changes;
    __block unsigned stopped = 0;
    replacement.onFastForwardChanged = ^(BOOL held) {
        assert(NSThread.isMainThread && held == (stopped == 0));
        ++stopped;
    };
    replacement.fastForwardHeld = YES;
    umeshu_macos_host_stop_socket(host);
    assert(stopped == 2 && observer.changes == before + 2 && !replacement.fastForwardHeld);
    close(other);
    umeshu_macos_host_set_fast_forward_callback(host, nullptr, nullptr);
    umeshu_macos_host_free(host);
    replacement.fastForwardHeld = YES;
    assert(!replacement.fastForwardHeld && stopped == 2);
    puts("fast-forward callbacks, peer disconnect and detach passed");
}

static void keyboardTest(UmeshuMacHost *host, int fd) {
    auto view = (__bridge_transfer UmeshuMetalView *)umeshu_macos_host_create_view(host, 64, 64);
    auto event = [](unsigned short code, NSEventType type, NSEventModifierFlags flags = 0, bool repeat = false) {
        return [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:flags timestamp:0
                            windowNumber:0 context:nil characters:@"" charactersIgnoringModifiers:@""
                               isARepeat:repeat keyCode:code];
    };
    auto expect = [&](uint8_t kind, uint32_t vk) {
        auto input = receive<umeshu_input_event_payload>(fd, UMESHU_MSG_INPUT_EVENT);
        assert(input.kind == kind && input.code == vk && input.window_id == 7);
    };
    auto quiet = [&] {
        pollfd client{fd, POLLIN, 0};
        assert(poll(&client, 1, 0) == 0);
    };
    [view keyDown:event(6, NSEventTypeKeyDown)];
    expect(UMESHU_INPUT_KEY_DOWN, 'Z');
    [view keyDown:event(6, NSEventTypeKeyDown)];
    quiet();
    [view keyDown:event(6, NSEventTypeKeyDown, 0, true)];
    expect(UMESHU_INPUT_KEY_DOWN, 'Z');
    assert([view resignFirstResponder]);
    expect(UMESHU_INPUT_KEY_UP, 'Z');
    [view keyUp:event(6, NSEventTypeKeyUp)];
    [view keyDown:event(6, NSEventTypeKeyDown, 0, true)];
    quiet();
    auto flags = [&](unsigned short code, NSEventModifierFlags mask) {
        [view flagsChanged:event(code, NSEventTypeFlagsChanged, mask)];
    };
    auto modifiers = [&](unsigned short left, unsigned short right, NSEventModifierFlags mask, uint32_t vk) {
        flags(left, mask);
        expect(UMESHU_INPUT_KEY_DOWN, vk);
        flags(right, mask);
        flags(left, mask);
        quiet();
        flags(right, 0);
        expect(UMESHU_INPUT_KEY_UP, vk);
    };
    modifiers(56, 60, NSEventModifierFlagShift, 16);
    modifiers(58, 61, NSEventModifierFlagOption, 18);
    modifiers(59, 62, NSEventModifierFlagControl, 17);
    auto leftShift = NSEventModifierFlagShift | NX_DEVICELSHIFTKEYMASK;
    flags(56, leftShift);
    expect(UMESHU_INPUT_KEY_DOWN, 16);
    flags(56, leftShift);
    flags(60, leftShift | NX_DEVICERSHIFTKEYMASK);
    flags(60, leftShift);
    quiet();
    flags(56, 0);
    expect(UMESHU_INPUT_KEY_UP, 16);

    flags(59, NSEventModifierFlagControl);
    expect(UMESHU_INPUT_KEY_DOWN, 17);
    view.fastForwardHeld = YES;
    flags(59, 0);
    quiet();
    assert(view.fastForwardHeld);
    view.fastForwardHeld = NO;
    expect(UMESHU_INPUT_KEY_UP, 17);
    view.fastForwardHeld = YES;
    expect(UMESHU_INPUT_KEY_DOWN, 17);
    flags(62, NSEventModifierFlagControl);
    view.fastForwardHeld = NO;
    quiet();
    flags(62, 0);
    expect(UMESHU_INPUT_KEY_UP, 17);

    [view keyDown:event(36, NSEventTypeKeyDown)];
    [view keyDown:event(76, NSEventTypeKeyDown)];
    expect(UMESHU_INPUT_KEY_DOWN, 13);
    quiet();
    std::thread([host] { umeshu_macos_host_release_held_inputs(host); }).join();
    expect(UMESHU_INPUT_KEY_UP, 13);
    umeshu_macos_host_release_held_inputs(host);
    [view keyUp:event(36, NSEventTypeKeyUp)];
    [view keyUp:event(76, NSEventTypeKeyUp)];
    quiet();

    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    // Only notification identity matters here. Exercise window changes even
    // without a WindowServer connection in the headless test process.
    id first = [NSObject new], second = [NSObject new];
    [view viewWillMoveToWindow:first];
    [view keyDown:event(123, NSEventTypeKeyDown)];
    expect(UMESHU_INPUT_KEY_DOWN, 37);
    [center postNotificationName:NSWindowDidResignKeyNotification object:second];
    quiet();
    [center postNotificationName:NSWindowDidResignKeyNotification object:first];
    expect(UMESHU_INPUT_KEY_UP, 37);
    [view keyDown:event(36, NSEventTypeKeyDown)];
    expect(UMESHU_INPUT_KEY_DOWN, 13);
    [view viewWillMoveToWindow:second];
    expect(UMESHU_INPUT_KEY_UP, 13);
    flags(56, NSEventModifierFlagShift);
    expect(UMESHU_INPUT_KEY_DOWN, 16);
    flags(60, NSEventModifierFlagShift);
    [center postNotificationName:NSWindowDidResignKeyNotification object:first];
    quiet();
    [center postNotificationName:NSWindowDidResignKeyNotification object:second];
    expect(UMESHU_INPUT_KEY_UP, 16);
    view.fastForwardHeld = YES;
    expect(UMESHU_INPUT_KEY_DOWN, 17);
    flags(62, NSEventModifierFlagControl);
    [center postNotificationName:NSApplicationWillResignActiveNotification object:nil];
    expect(UMESHU_INPUT_KEY_UP, 17);
    assert(!view.fastForwardHeld);
    flags(62, 0);
    [view keyDown:event(6, NSEventTypeKeyDown)];
    expect(UMESHU_INPUT_KEY_DOWN, 'Z');
    umeshu_macos_host_release_held_inputs(host);
    expect(UMESHU_INPUT_KEY_UP, 'Z');
    [view keyDown:event(6, NSEventTypeKeyDown)];
    expect(UMESHU_INPUT_KEY_DOWN, 'Z');
    [view viewWillMoveToWindow:nil];
    expect(UMESHU_INPUT_KEY_UP, 'Z');
    [view keyDown:event(6, NSEventTypeKeyDown)];
    expect(UMESHU_INPUT_KEY_DOWN, 'Z');
    [center postNotificationName:NSWindowDidResignKeyNotification object:second];
    quiet();
    [view releaseHeldInputs];
    expect(UMESHU_INPUT_KEY_UP, 'Z');
    quiet();
    puts("physical keys, fast-forward and focus release passed");
}

static void socketTest(UmeshuMacHost *host, CALayer *layer, IOSurfaceRef surface) {
    assert(umeshu_macos_host_set_upscaler_mode(host, UMESHU_DISPLAY_UPSCALER_OFF));
    char dir[] = "/tmp/umeshu-host.XXXXXX";
    assert(mkdtemp(dir));
    char path[104];
    snprintf(path, sizeof(path), "%s/socket", dir);
    int status = umeshu_macos_host_start_socket(host, path, 640, 480, 120000);
    int pending, fd, vk;
    if (status == -EPERM || status == -EACCES) {
        fprintf(stderr, "Named socket unavailable (%s), testing Unix socket pairs\n", strerror(-status));
        socketPairs(host, pending, fd, vk);
    } else {
        assert(!status);
        pending = umeshu_sock_connect(path);
        fd = umeshu_sock_connect(path);
        vk = umeshu_sock_connect(path);
    }
    assert(pending >= 0 && fd >= 0);
    sendPacket(fd, UMESHU_MSG_HANDSHAKE,
               umeshu_handshake_payload{uint32_t(getpid()), UMESHU_ROLE_EXTERNAL_RENDERER});
    auto ack = receive<umeshu_handshake_ack_payload>(fd, UMESHU_MSG_HANDSHAKE_ACK);
    assert(ack.display_width == 640 && ack.display_height == 480 && ack.max_refresh_mhz == 120000);
    auto delivery = receive<umeshu_surface_delivered_payload>(fd, UMESHU_MSG_SURFACE_DELIVERED);
    uint32_t gen = delivery.surface_generation;
    assert(gen && delivery.delivery_mode == UMESHU_DELIVERY_SHARED_AHB_FALLBACK);
    // Wait for the worker to consume each geometry or disconnect, including
    // packets preceding it on the same stream. No sleeps to guess ordering.
    uint64_t events = 0;
    auto waitEvent = [&] {
        ++events;
        auto deadline = umeshu_sock_deadline(3000);
        while (testSocketEvents(host) < events && umeshu_sock_now_ms() < deadline) usleep(1000);
        assert(testSocketEvents(host) == events);
    };
    auto geometry = [&](int client, umeshu_window_geometry_payload g) {
        sendPacket(client, UMESHU_MSG_WINDOW_GEOMETRY, g);
        waitEvent();
    };
    umeshu_window_geometry_payload mainWindow{7, 0, 0, 16, 16, UMESHU_WINDOW_VISIBLE_PRIMARY, 0};
    geometry(fd, mainWindow);
    char file[] = "/tmp/umeshu-map.XXXXXX";
    int buffer = mkstemp(file);
    assert(buffer >= 0 && !unlink(file));
    uint32_t pixels[16 * 16] = {0xff112233};
    assert(write(buffer, pixels, sizeof(pixels)) == sizeof(pixels));
    registerFd(fd, buffer, {7, 0, gen, 16, 16, 16, 1});
    close(buffer);
    auto n = stats(host).presented_frames;
    umeshu_frame_present_payload frame{7, 0, 0, gen, 16, 16, UMESHU_BACKEND_GDI_SURFACE, 0, {}};
    // A delayed packet from an old generation must never reach the compositor.
    auto stale = frame;
    stale.generation--;
    sendPacket(fd, UMESHU_MSG_FRAME_PRESENT, stale);
    sendPacket(fd, UMESHU_MSG_FRAME_PRESENT, frame);
    waitFrame(host, ++n);
    assert(pixel(layer, 0, 0) == 0xff332211);
    auto expectDuplicate = [&](int client, const umeshu_frame_present_payload &duplicate) {
        auto skipped = stats(host).deduplicated_frames;
        sendPacket(client, UMESHU_MSG_FRAME_PRESENT, duplicate);
        auto deadline = umeshu_sock_deadline(3000);
        while (stats(host).deduplicated_frames == skipped && umeshu_sock_now_ms() < deadline)
            usleep(1000);
        assert(stats(host).deduplicated_frames == skipped + 1 && stats(host).presented_frames == n);
    };
    expectDuplicate(fd, frame);
    assert(!umeshu_macos_host_send_input(host, UMESHU_INPUT_MOUSE_DOWN, 3, 5, UMESHU_MOUSE_LEFT, 0));
    auto input = receive<umeshu_input_event_payload>(fd, UMESHU_MSG_INPUT_EVENT);
    assert(input.x == 3 && input.y == 5 && input.window_id == 7 && input.code == UMESHU_MOUSE_LEFT);
    // Simulate a second process (e.g. game window spawned by a resident launcher) taking and releasing focus.
    sendPacket(pending, UMESHU_MSG_HANDSHAKE,
               umeshu_handshake_payload{uint32_t(getpid()) + 1, UMESHU_ROLE_WINEANDROID_DRV});
    assert(receive<umeshu_handshake_ack_payload>(pending, UMESHU_MSG_HANDSHAKE_ACK).display_width == 640);
    assert(receive<umeshu_surface_delivered_payload>(pending, UMESHU_MSG_SURFACE_DELIVERED).surface_generation ==
           gen);
    geometry(pending, umeshu_window_geometry_payload{9, 0, 0, 16, 16, UMESHU_WINDOW_VISIBLE_PRIMARY, 0});
    assert(!umeshu_macos_host_send_input(host, UMESHU_INPUT_KEY_DOWN, 0, 0, 0x20, 0));
    auto game_input = receive<umeshu_input_event_payload>(pending, UMESHU_MSG_INPUT_EVENT);
    assert(game_input.window_id == 9 && game_input.code == 0x20);
    // Destroying the secondary window must hand focus back even if the peer stays connected.
    geometry(pending, umeshu_window_geometry_payload{9, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED, 0});
    assert(!umeshu_macos_host_send_input(host, UMESHU_INPUT_KEY_UP, 0, 0, 0x20, 0));
    auto handback_input = receive<umeshu_input_event_payload>(fd, UMESHU_MSG_INPUT_EVENT);
    assert(handback_input.window_id == 7 && handback_input.code == 0x20);
    auto expectInput = [&](int peer, uint64_t window, uint8_t kind, int x, int y) {
        assert(!umeshu_macos_host_send_input(host, kind, x, y, 0x41, -1));
        auto event = receive<umeshu_input_event_payload>(peer, UMESHU_MSG_INPUT_EVENT);
        assert(event.window_id == window && event.kind == kind && event.x == x && event.y == y &&
               event.value == -1 && event.code == 0x41);
    };
    auto expectBlocked = [&](uint8_t kind, int x, int y) {
        assert(!umeshu_macos_host_send_input(host, kind, x, y, UMESHU_MOUSE_LEFT, 0));
        // send_input sends synchronously. Check both sockets, including a shared owner/popup peer.
        pollfd clients[] = {{fd, POLLIN, 0}, {pending, POLLIN, 0}};
        assert(poll(clients, 2, 0) == 0);
    };
    umeshu_window_geometry_payload popup{11, 2, 3, 5, 6, UMESHU_WINDOW_VISIBLE_POPUP, 0};
    geometry(pending, popup);
    char popupFile[] = "/tmp/umeshu-popup.XXXXXX";
    int popupBuffer = mkstemp(popupFile);
    assert(popupBuffer >= 0 && !unlink(popupFile));
    uint32_t popupPixels[5 * 6] = {0xff556677};
    assert(write(popupBuffer, popupPixels, sizeof(popupPixels)) == sizeof(popupPixels));
    registerFd(pending, popupBuffer, {11, 0, gen, 5, 6, 5, 1});
    close(popupBuffer);
    umeshu_frame_present_payload popupFrame{11, 0, 0, gen, 5, 6, UMESHU_BACKEND_GDI_SURFACE, 0, {}};
    stale = popupFrame;
    stale.generation--;
    sendPacket(pending, UMESHU_MSG_FRAME_PRESENT, stale);
    geometry(pending, popup);
    assert(stats(host).presented_frames == n);
    sendPacket(pending, UMESHU_MSG_FRAME_PRESENT, popupFrame);
    geometry(pending, popup);
    ++n;
    assert(stats(host).presented_frames == n);
    auto mainImage = snapshot(layer, 16, 16);
    assert(mainImage[0] == 0xff332211 && stats(host).content_width == 16 && stats(host).content_height == 16);
    CALayer *dialog = layer.sublayers.lastObject;
    assert(dialog && !dialog.opaque && pixel(dialog, 0, 0) == 0xff776655);
    double sx = layer.bounds.size.width / 16, sy = layer.bounds.size.height / 16;
    assert(CGRectEqualToRect(dialog.frame, CGRectMake(2*sx, 7*sy, 5*sx, 6*sy)));
    // A nested modal overlaps the first popup and reuses the same local slot.
    umeshu_window_geometry_payload nested{12, 4, 5, 3, 3, UMESHU_WINDOW_VISIBLE_POPUP, UMESHU_WINDOW_FLAG_MODAL};
    geometry(pending, nested);
    char nestedFile[] = "/tmp/umeshu-nested.XXXXXX";
    int nestedBuffer = mkstemp(nestedFile);
    assert(nestedBuffer >= 0 && !unlink(nestedFile));
    uint32_t nestedPixels[9] = {0xffaabbcc};
    assert(write(nestedBuffer, nestedPixels, sizeof(nestedPixels)) == sizeof(nestedPixels));
    registerFd(pending, nestedBuffer, {12, 0, gen, 3, 3, 3, 1});
    close(nestedBuffer);
    sendPacket(pending, UMESHU_MSG_FRAME_PRESENT,
               umeshu_frame_present_payload{12, 0, 0, gen, 3, 3, UMESHU_BACKEND_GDI_SURFACE, 0, {}});
    geometry(pending, nested);
    ++n;
    assert(stats(host).presented_frames == n && layer.sublayers.count == 2);
    assert(pixel(layer.sublayers.lastObject, 0, 0) == 0xffccbbaa);
    assert(pixel(dialog, 0, 0) == 0xff776655 && snapshot(layer, 16, 16) == mainImage);
    expectInput(pending, 12, UMESHU_INPUT_MOUSE_DOWN, 4, 5);
    expectBlocked(UMESHU_INPUT_MOUSE_DOWN, 2, 3);
    geometry(pending, {12, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED, 0});
    assert(layer.sublayers.count == 1 && layer.sublayers.firstObject == dialog);
    expectDuplicate(pending, popupFrame);
    expectInput(pending, 11, UMESHU_INPUT_POINTER_MOVE, 2, 3);
    expectInput(fd, 7, UMESHU_INPUT_MOUSE_WHEEL, 7, 3);
    expectInput(fd, 7, UMESHU_INPUT_KEY_DOWN, 2, 3);
    mainWindow.reserved = UMESHU_WINDOW_FLAG_DISABLED;
    geometry(fd, mainWindow);
    expectBlocked(UMESHU_INPUT_MOUSE_DOWN, 14, 15);
    expectBlocked(UMESHU_INPUT_MOUSE_UP, 14, 15);
    expectInput(pending, 11, UMESHU_INPUT_MOUSE_DOWN, 6, 8);
    expectInput(pending, 11, UMESHU_INPUT_MOUSE_UP, 6, 8);
    expectInput(pending, 11, UMESHU_INPUT_UNICODE_CHAR, 0, 0);
    mainWindow.reserved = 0;
    geometry(fd, mainWindow);
    popup.state = UMESHU_WINDOW_RESIZED;
    popup.reserved = UMESHU_WINDOW_FLAG_POPUP | UMESHU_WINDOW_FLAG_MODAL;
    geometry(pending, popup);
    assert(stats(host).content_width == 16 && stats(host).content_height == 16);
    expectBlocked(UMESHU_INPUT_MOUSE_DOWN, 7, 3);
    expectBlocked(UMESHU_INPUT_MOUSE_UP, -1, -2);
    expectInput(pending, 11, UMESHU_INPUT_MOUSE_DOWN, 2, 3);
    expectInput(pending, 11, UMESHU_INPUT_KEY_UP, 0, 0);
    geometry(pending, {11, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED, 0});
    sendPacket(pending, UMESHU_MSG_FRAME_PRESENT, popupFrame);
    geometry(pending, {11, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED, 0});
    assert(stats(host).presented_frames == n);
    assert(!layer.sublayers.count && snapshot(layer, 16, 16) == mainImage);
    expectInput(fd, 7, UMESHU_INPUT_MOUSE_DOWN, 4, 4);
    // A popup can also share the primary's connection.
    geometry(fd, popup);
    expectBlocked(UMESHU_INPUT_MOUSE_DOWN, 1, 3);
    expectInput(fd, 11, UMESHU_INPUT_MOUSE_DOWN, 4, 4);
    expectInput(fd, 11, UMESHU_INPUT_KEY_DOWN, 0, 0);
    mainWindow.reserved = UMESHU_WINDOW_FLAG_DISABLED;
    geometry(fd, mainWindow);
    geometry(fd, {11, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED, UMESHU_WINDOW_FLAG_POPUP});
    expectBlocked(UMESHU_INPUT_MOUSE_DOWN, 4, 4);
    mainWindow.reserved = 0;
    geometry(fd, mainWindow);
    expectInput(fd, 7, UMESHU_INPUT_KEY_UP, 0, 0);
    assert(vk >= 0);
    assert(!umeshu_sock_handshake(vk, UMESHU_ROLE_VULKAN_WSI));
    assert(receive<umeshu_surface_delivered_payload>(vk, UMESHU_MSG_SURFACE_DELIVERED).surface_generation ==
           gen);
    // A separate WSI connection presents the popup for the same PID.
    auto vkPopup = popup;
    vkPopup.width = vkPopup.height = 16;
    vkPopup.client_x = vkPopup.client_y = 0;
    vkPopup.reserved = UMESHU_WINDOW_FLAG_POPUP;
    geometry(fd, vkPopup);
    auto vkFrame = frame;
    vkFrame.backend = UMESHU_BACKEND_VULKAN_SWAPCHAIN;
    vkFrame.slot_index = 1;
    vkFrame.window_id = vkPopup.window_id;
    if (surface) {
        sendPacket(vk, UMESHU_MSG_BUFFER_REGISTER,
                   umeshu_buffer_register_payload{11, 1, gen, 16, 16, IOSurfaceGetID(surface), 0x494F5346u});
        sendPacket(vk, UMESHU_MSG_BUFFER_REGISTER,
                   umeshu_buffer_register_payload{1, 1, gen, 16, 16, IOSurfaceGetID(surface), 0x494F5346u});
    } else {
        // Exercise the same handoff without an IOSurface service.
        char file2[] = "/tmp/umeshu-vk.XXXXXX";
        int memory = mkstemp(file2);
        assert(memory >= 0 && !unlink(file2));
        pixels[0] = 0xffefcdab;
        assert(write(memory, pixels, sizeof(pixels)) == sizeof(pixels));
        registerFd(vk, memory, {11, 1, gen, 16, 16, 16, 1});
        registerFd(vk, memory, {1, 1, gen, 16, 16, 16, 1});
        close(memory);
    }
    sendPacket(vk, UMESHU_MSG_PRODUCER_SWITCH,
               umeshu_producer_switch_payload{11, gen, UMESHU_BACKEND_VULKAN_SWAPCHAIN, 0, 0});
    sendPacket(vk, UMESHU_MSG_FRAME_PRESENT, vkFrame);
    waitFrame(host, ++n);
    assert(pixel(layer.sublayers.lastObject, 0, 0) == 0xffabcdef);
    assert(snapshot(layer, 16, 16) == mainImage);
    expectInput(fd, 7, UMESHU_INPUT_KEY_DOWN, 0, 0);
    geometry(fd, {11, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED, UMESHU_WINDOW_FLAG_POPUP});
    assert(!layer.sublayers.count && snapshot(layer, 16, 16) == mainImage);
    expectDuplicate(fd, frame);
    vkFrame.window_id = 1; // WSI primary alias, geometry and GDI still use HWND 7.
    auto expectVulkan = [&] {
        sendPacket(vk, UMESHU_MSG_FRAME_PRESENT, vkFrame);
        waitFrame(host, ++n);
        assert(pixel(layer, 0, 0) == 0xffabcdef);
    };
    auto expectGdiSuppressed = [&] {
        sendPacket(fd, UMESHU_MSG_FRAME_PRESENT, frame);
        geometry(fd, mainWindow);
        assert(stats(host).presented_frames == n && pixel(layer, 0, 0) == 0xffabcdef);
    };
    expectVulkan();
    // A popup switch and teardown must leave the primary idle timer intact.
    geometry(fd, vkPopup);
    sendPacket(fd, UMESHU_MSG_PRODUCER_SWITCH,
               umeshu_producer_switch_payload{11, gen, UMESHU_BACKEND_GDI_SURFACE, 0, 0});
    geometry(fd, {11, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED,
                  UMESHU_WINDOW_FLAG_POPUP | UMESHU_WINDOW_FLAG_SWAPCHAIN_INACTIVE});
    expectGdiSuppressed();
    // A duplicate restarts the timer. No further GDI packet is required.
    expectDuplicate(vk, vkFrame);
    expectGdiSuppressed();
    waitFrame(host, ++n);
    assert(pixel(layer, 0, 0) == 0xff332211);
    expectVulkan();
    expectGdiSuppressed();
    mainWindow.reserved = UMESHU_WINDOW_FLAG_SWAPCHAIN_INACTIVE;
    geometry(fd, mainWindow);
    waitFrame(host, ++n);
    assert(pixel(layer, 0, 0) == 0xff332211);
    mainWindow.reserved = 0;
    auto skipped = stats(host).deduplicated_frames;
    sendPacket(fd, UMESHU_MSG_PRODUCER_SWITCH,
               umeshu_producer_switch_payload{7, gen, UMESHU_BACKEND_VULKAN_SWAPCHAIN, 0, 0});
    geometry(fd, mainWindow);
    // A switch alone must let GDI present immediately.
    sendPacket(fd, UMESHU_MSG_FRAME_PRESENT, frame);
    geometry(fd, mainWindow);
    assert(stats(host).deduplicated_frames == skipped + 1);
    sendPacket(fd, UMESHU_MSG_PRODUCER_SWITCH,
               umeshu_producer_switch_payload{7, gen, UMESHU_BACKEND_GDI_SURFACE, 0, 0});
    sendPacket(fd, UMESHU_MSG_FRAME_PRESENT, frame);
    geometry(fd, mainWindow);
    assert(stats(host).deduplicated_frames == skipped + 2);
    geometry(pending, popup);
    expectInput(pending, 11, UMESHU_INPUT_KEY_UP, 0, 0);
    close(pending);
    waitEvent();
    expectInput(fd, 7, UMESHU_INPUT_KEY_UP, 0, 0);
    keyboardTest(host, fd);
    assert(!umeshu_macos_host_send_lifecycle(host, UMESHU_LIFECYCLE_REQUEST_SHUTDOWN, 42));
    for (int client : {vk, fd})
        assert(receive<umeshu_lifecycle_cmd_payload>(client, UMESHU_MSG_LIFECYCLE_CMD).epoch == 42);
    umeshu_macos_host_stop_socket(host);
    for (int client : {vk, fd})
        close(client);
    if (!status) assert(!umeshu_macos_host_start_socket(host, path, 640, 480, 60000));
    umeshu_macos_host_free(host);
    assert(!rmdir(dir));
    puts("live v2 socket passed");
}

static void framePolicyTest() {
    using umeshu_host::DeferredGdi;
    assert(!DeferredGdi::remaining(0, 50));
    assert(DeferredGdi::remaining(1000, 1199) == 1);
    assert(!DeferredGdi::remaining(1000, 1200));
    assert(umeshu_host::window_id(0xffffffff80000001ULL) == 0x80000001u);

    constexpr unsigned w = 73, h = 71;
    auto host = umeshu_macos_host_new(w, h);
    CALayer *layer = [CALayer layer];
    assert(umeshu_macos_host_attach_layer(host, (__bridge void *)layer));
    std::vector<uint32_t> data(w*h, 0xff111111);
    umeshu_dirty_rect rects[UMESHU_MAX_DIRTY_RECTS]{};
    auto present = [&](unsigned count) {
        return umeshu_macos_host_present_rgba(host, reinterpret_cast<uint8_t *>(data.data()),
                                               w, h, w, rects, count);
    };
    assert(present(0) == 1);
    for (unsigned i = 0; i < 16; ++i) {
        unsigned x = 18 * (i % 4), y = 18 * (i / 4);
        rects[i] = {x, y, 1, 1};
        data[y*w+x] = 0xff334455;
    }
    assert(present(16) == 1 && stats(host).last_dirty_tiles == 16);
    for (auto r : rects) assert(pixel(layer, r.x, r.y) == 0xff554433);
    data.back() = 0xff555555;
    assert(present(17) == 1 && pixel(layer, w-1, h-1) == 0xff555555);
    umeshu_macos_host_free(host);
    puts("idle boundary, HWND normalization and 16-rectangle damage passed");
}

int main() {
    @autoreleasepool {
        framePolicyTest();
        fillTest();
        configTest();
        fastForwardTest();
        effectsTest(false);
        if (MTLCreateSystemDefaultDevice()) effectsTest(true);
        cornerTest(UMESHU_DISPLAY_UPSCALER_OFF);
        cornerTest(UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST);
        videoTest(false);
        if (MTLCreateSystemDefaultDevice()) videoTest(true);
        assert(!umeshu_macos_host_new(0, 13));
        auto host = umeshu_macos_host_new(19, 13);
        CALayer *layer = [CALayer layer];
        assert(umeshu_macos_host_attach_layer(host, (__bridge void *)layer));
        int32_t r[4], x, y;
        assert(umeshu_macos_host_set_view_size(host, 100, 52, 2, r));
        assert(r[0] == 12 && r[1] == 0 && r[2] == 76 && r[3] == 52);
        assert(CGRectEqualToRect(layer.frame, CGRectMake(6, 0, 38, 26)));
        assert(umeshu_macos_host_map_pointer(host, 32, 20, &x, &y) && x == 5 && y == 5);
        assert(umeshu_macos_host_set_view_size(host, 100, 51, 2, r));
        assert(umeshu_macos_host_set_scaling_mode(host, 1, r) && r[2] == 57 && r[3] == 39);
        assert([layer.magnificationFilter isEqual:kCAFilterNearest]);
        assert(umeshu_macos_host_set_scaling_mode(host, 2, r) && r[2] == 100 && r[3] == 51);
        assert(umeshu_macos_host_set_scaling_mode(host, 3, r));
        assert(r[0] == 0 && r[1] == -9 && r[2] == 100 && r[3] == 68);
        assert(CGRectEqualToRect(layer.frame, CGRectMake(0, -4.5, 50, 34)));
        assert(!umeshu_macos_host_set_scaling_mode(host, 4, r));
        assert(!umeshu_macos_host_set_upscaler_mode(host, 9));
        std::vector<uint32_t> data(22 * 13, 0xff102030);
        const auto bytes = reinterpret_cast<const uint8_t *>(data.data());
        assert(umeshu_macos_host_present_rgba(host, bytes, 19, 13, 18, nullptr, 0) < 0);
        assert(umeshu_macos_host_present_iosurface(host, 0, 19, 13, nullptr, 0) < 0);
        auto present = [&] {
            return umeshu_macos_host_present_rgba(host, reinterpret_cast<uint8_t *>(data.data()), 19, 13, 22,
                                                  nullptr, 0);
        };
        assert(present() == 1 && pixel(layer, 18, 12) == 0xff302010);
        id original = layer.contents;
        data[20]++; // Padding is outside the image.
        assert(!present() && layer.contents == original);
        data[12 * 22 + 18]++;
        umeshu_dirty_rect hint{18, 12, 1, 1};
        assert(umeshu_macos_host_present_rgba(host, bytes, 19, 13, 22, &hint, 1) == 1);
        assert(pixel(layer, 18, 12) == 0xff312010);
        auto s = stats(host);
        assert(s.full_frames == 1 && s.incremental_frames == 1 && s.deduplicated_frames == 1);
        assert(s.last_dirty_tiles == 1 && s.last_total_tiles == 6);
        data[0]++;
        assert(!umeshu_macos_host_present_rgba(host, bytes, 19, 13, 22, &hint, 1));
        umeshu_dirty_rect malformed{UINT32_MAX, 0, 2, 1};
        assert(umeshu_macos_host_present_rgba(host, bytes, 19, 13, 22, &malformed, 1) == 1);
        assert(pixel(layer, 0, 0) == 0xff312010);
        data[0]--;
        assert(umeshu_macos_host_present_rgba(host, bytes, 19, 13, 22, nullptr, 1) == 1);
        for (unsigned i = 0; i < 10; ++i) {
            data[i]++;
            assert(present() == 1);
            for (unsigned j = 0; j <= i; ++j)
                assert(pixel(layer, j, 0) == 0xff312010);
        }
        assert(umeshu_macos_host_set_damage_overlay(host, 1));
        data[1]++;
        assert(present() == 1 && pixel(layer, 0, 0) == 0xffff0000);
        assert(umeshu_macos_host_set_damage_overlay(host, 0));
        assert(present() == 1 && pixel(layer, 0, 0) == 0xff312010);
        assert(umeshu_macos_host_set_dedup_enabled(host, 0) && present() == 1);
        assert(umeshu_macos_host_set_dedup_enabled(host, 1) && !present());
        upscalerTest();
        if (!MTLCreateSystemDefaultDevice()) fprintf(stderr, "Testing software filters: no Metal device available\n");
        NSDictionary *props32 = @{
            (__bridge id)kIOSurfaceWidth : @32,
            (__bridge id)kIOSurfaceHeight : @32,
            (__bridge id)kIOSurfaceBytesPerElement : @4,
            (__bridge id)kIOSurfacePixelFormat : @(uint32_t('BGRA'))
        };
        IOSurfaceRef io32 = IOSurfaceCreate((__bridge CFDictionaryRef)props32);
        NSDictionary *props = @{
            (__bridge id)kIOSurfaceWidth : @16,
            (__bridge id)kIOSurfaceHeight : @16,
            (__bridge id)kIOSurfaceBytesPerElement : @4,
            (__bridge id)kIOSurfacePixelFormat : @(uint32_t('BGRA'))
        };
        IOSurfaceRef io = IOSurfaceCreate((__bridge CFDictionaryRef)props);
        if (!io || !io32) {
            assert(CFGetTypeID((__bridge CFTypeRef)layer.contents) == CGImageGetTypeID());
            fprintf(stderr, "SKIP IOSurfaceLookup: IOSurface service unavailable\n");
        } else {
            auto imported = [&] {
                return umeshu_macos_host_present_iosurface(host, IOSurfaceGetID(io32), 32, 32, nullptr, 0);
            };
            assert(umeshu_macos_host_set_upscaler_mode(host, UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST));
            assert(!IOSurfaceLock(io32, 0, nullptr));
            memset(IOSurfaceGetBaseAddress(io32), 0, IOSurfaceGetAllocSize(io32));
            assert(!IOSurfaceUnlock(io32, 0, nullptr));
            assert(imported() == 1 && !imported());
            if (stats(host).metal_active) assert(snapshot(layer, 64, 64).back() == 0);
            auto incremental = stats(host).incremental_frames;
            assert(!IOSurfaceLock(io32, 0, nullptr));
            *static_cast<uint32_t *>(IOSurfaceGetBaseAddress(io32)) = 0xffabcdef;
            assert(!IOSurfaceUnlock(io32, 0, nullptr));
            assert(imported() == 1 && pixel(layer, 0, 0) == 0xffabcdef);
            assert(stats(host).incremental_frames == incremental + 1);
            if (stats(host).metal_active) {
                auto scaled = snapshot(layer, 64, 64);
                assertNear(scaled[1], 0xee9fbfdf);
                assert(scaled.back() == 0);
                // A paused refresh must use the snapshot even after the producer reuses its surface.
                assert(!IOSurfaceLock(io32, 0, nullptr));
                static_cast<uint32_t *>(IOSurfaceGetBaseAddress(io32))[1] = 0xffffffff;
                assert(!IOSurfaceUnlock(io32, 0, nullptr));
                assert(umeshu_macos_host_set_upscaler_mode(host, UMESHU_DISPLAY_UPSCALER_OFF));
                assert(snapshot(layer, 32, 32)[1] == 0);
                assert(imported() == 1 && pixel(layer, 1, 0) == 0xffffffff);
            }
            assert(!IOSurfaceLock(io, 0, nullptr));
            memset(IOSurfaceGetBaseAddress(io), 0, IOSurfaceGetAllocSize(io));
            *static_cast<uint32_t *>(IOSurfaceGetBaseAddress(io)) = 0xffabcdef;
            assert(!IOSurfaceUnlock(io, 0, nullptr));
        }
        assert(stats(host).metal_active == bool(MTLCreateSystemDefaultDevice()));
        socketTest(host, layer, io);
        if (io32) CFRelease(io32);
        if (io) CFRelease(io);
        printf("macOS compositor passed (Metal %u)\n", s.metal_active);
    }
}
