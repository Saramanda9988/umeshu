#import "umeshu_macos.h"
#include <array>
#include <algorithm>
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <IOSurface/IOSurface.h>
#import <IOKit/hidsystem/IOLLEvent.h>
#import <Metal/Metal.h>
#include "umeshu_socket.h"
#include "frame_policy.hpp"
#include <cassert>
#include <cstdio>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <thread>
#include <vector>

#ifndef UMESHU_FEATURE_FRAME_RELEASE
#define UMESHU_FEATURE_FRAME_RELEASE (1u << 2)
#endif
#ifndef UMESHU_ROLE_FLAG_FRAME_RELEASE
#define UMESHU_ROLE_FLAG_FRAME_RELEASE 0x80000000u
#endif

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

// Exercise the real AppKit conversion before the shared display mapper. The
// automation controller uses guest pixels and never performs this conversion.
static void appKitInputTest(UmeshuMacHost *host, int fd) {
    CFDictionaryRef session = CGSessionCopyCurrentDictionary();
    if (!session) {
        puts("SKIP AppKit window input: no GUI session");
        return;
    }
    CFRelease(session);
    uint32_t displays = 0;
    if (CGGetActiveDisplayList(0, nullptr, &displays) != kCGErrorSuccess || !displays) {
        puts("SKIP AppKit window input: no active display");
        return;
    }
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 192, 128)
                                                 styleMask:NSWindowStyleMaskTitled
                                                   backing:NSBackingStoreBuffered defer:NO];
    auto view = (__bridge_transfer UmeshuMetalView *)umeshu_macos_host_create_view(host, 192, 128);
    window.contentView = view;
    assert(view.isFlipped && [window makeFirstResponder:view] && window.firstResponder == view);
    assert(window.acceptsMouseMovedEvents);
    auto expect = [&](uint8_t kind, uint32_t code, int x, int y) {
        auto input = receive<umeshu_input_event_payload>(fd, UMESHU_MSG_INPUT_EVENT);
        assert(input.kind == kind && input.code == code && input.window_id == 7);
        assert(input.x == x && input.y == y);
    };
    auto mouse = [&](NSEventType type, NSPoint local) {
        NSPoint point = [view convertPoint:local toView:nil];
        return [NSEvent mouseEventWithType:type location:point modifierFlags:0 timestamp:0
                               windowNumber:window.windowNumber context:nil eventNumber:1
                                  clickCount:1 pressure:1];
    };
    // A square 16x16 guest has 32 points of padding on each side.
    assert(stats(host).content_width == 16 && stats(host).content_height == 16);
    assert(umeshu_macos_host_set_scaling_mode(host, 0, nullptr));
    [view mouseMoved:mouse(NSEventTypeMouseMoved, NSMakePoint(52, 20))];
    expect(UMESHU_INPUT_POINTER_MOVE, 0, 2, 2);
    NSEvent *down = mouse(NSEventTypeLeftMouseDown, NSMakePoint(140, 108));
    assert([view acceptsFirstMouse:down]);
    [window makeFirstResponder:nil];
    [view mouseDown:down];
    assert(window.firstResponder == view);
    expect(UMESHU_INPUT_MOUSE_DOWN, UMESHU_MOUSE_LEFT, 13, 13);
    [view mouseUp:mouse(NSEventTypeLeftMouseUp, NSMakePoint(140, 108))];
    expect(UMESHU_INPUT_MOUSE_UP, UMESHU_MOUSE_LEFT, 13, 13);
    // An embedded view may scroll its local coordinate system.
    [view setBoundsOrigin:NSMakePoint(16, 24)];
    [view mouseMoved:mouse(NSEventTypeMouseMoved, NSMakePoint(68, 44))];
    expect(UMESHU_INPUT_POINTER_MOVE, 0, 2, 2);
    for (auto type : {NSEventTypeKeyDown, NSEventTypeKeyUp}) {
        NSEvent *key = [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:0 timestamp:0
                                    windowNumber:window.windowNumber context:nil characters:@"\r"
                     charactersIgnoringModifiers:@"\r" isARepeat:NO keyCode:36];
        [window sendEvent:key];
        expect(type == NSEventTypeKeyDown ? UMESHU_INPUT_KEY_DOWN : UMESHU_INPUT_KEY_UP, 13, 0, 0);
    }
    assert(!window.visible);
    window.contentView = nil;
    puts("AppKit flipped coordinates, click focus and key dispatch passed");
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

    // Global hotkeys (e.g. screenshot tools bound to Fn+Opt+Shift+F12) can
    // swallow modifier releases without resigning focus; subsequent events
    // carrying cleared modifierFlags must release the stale modifiers.
    flags(58, NSEventModifierFlagOption);
    expect(UMESHU_INPUT_KEY_DOWN, 18);
    flags(56, NSEventModifierFlagOption | NSEventModifierFlagShift);
    expect(UMESHU_INPUT_KEY_DOWN, 16);
    flags(63, 0); // Fn release with Option and Shift already physically up.
    expect(UMESHU_INPUT_KEY_UP, 16);
    expect(UMESHU_INPUT_KEY_UP, 18);
    quiet();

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
    int pending = -1, fd = -1, vk = -1;
    if (status == 0) {
        pending = umeshu_sock_connect(path);
        if (pending == -EPERM || pending == -EACCES) {
            umeshu_macos_host_stop_socket(host);
            status = pending;
            pending = -1;
        } else {
            fd = umeshu_sock_connect(path);
            vk = umeshu_sock_connect(path);
        }
    }
    if (status == -EPERM || status == -EACCES) {
        fprintf(stderr, "Named socket unavailable (%s), testing Unix socket pairs\n", strerror(-status));
        socketPairs(host, pending, fd, vk);
    } else {
        assert(!status);
    }
    assert(pending >= 0 && fd >= 0);
    sendPacket(fd, UMESHU_MSG_HANDSHAKE,
               umeshu_handshake_payload{uint32_t(getpid()), UMESHU_ROLE_EXTERNAL_RENDERER});
    auto ack = receive<umeshu_handshake_ack_payload>(fd, UMESHU_MSG_HANDSHAKE_ACK);
    assert(ack.display_width == 640 && ack.display_height == 480 && ack.max_refresh_mhz == 120000);
    assert((ack.feature_flags & UMESHU_FEATURE_FRAME_RELEASE) != 0);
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
    uint32_t pairedPid = 0;
    assert(!umeshu_macos_host_send_input_for_process(host, UMESHU_INPUT_KEY_DOWN, 0, 0, 0x20, 0, &pairedPid));
    assert(pairedPid == uint32_t(getpid()) + 1);
    auto game_input = receive<umeshu_input_event_payload>(pending, UMESHU_MSG_INPUT_EVENT);
    assert(game_input.window_id == 9 && game_input.code == 0x20);
    // Destroying the secondary window must hand focus back even if the peer stays connected.
    geometry(pending, umeshu_window_geometry_payload{9, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED, 0});
    assert(umeshu_macos_host_send_input_for_process(host, UMESHU_INPUT_KEY_UP, 0, 0, 0x20, 0, &pairedPid)
           == -ENOTCONN);
    assert(pairedPid == uint32_t(getpid()) + 1);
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
        assert(umeshu_macos_host_send_input_checked(host, kind, x, y, UMESHU_MOUSE_LEFT, 0) == -ENOTCONN);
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
    // A duplicate restarts the timer. Only GDI submitted afterward survives.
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
    appKitInputTest(host, fd);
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

static void frameReleaseTest() {
    auto host = umeshu_macos_host_new(16, 16);
    CALayer *layer = [CALayer layer];
    assert(umeshu_macos_host_attach_layer(host, (__bridge void *)layer));
    int legacyFd, gdiFd, vkFd;
    socketPairs(host, legacyFd, gdiFd, vkFd);
    assert(umeshu_macos_host_get_generation(host) == 1);

    auto quiet = [](int fd, int ms = 25) {
        pollfd p{fd, POLLIN, 0};
        assert(poll(&p, 1, ms) == 0);
    };
    auto expectAck = [](int fd, uint64_t win, uint64_t digest, uint32_t gen, bool ok) {
        auto ack = receive<umeshu_surface_ack_payload>(fd, UMESHU_MSG_SURFACE_ACK);
        assert(ack.state == UMESHU_SURFACE_ACK_FRAME_PRESENTED);
        assert(ack.window_id == win && ack.frame_number == digest && ack.surface_generation == gen);
        assert(ok ? (ack.status_code == 0) : (ack.status_code != 0));
    };

    // 1. Legacy client (no UMESHU_ROLE_FLAG_FRAME_RELEASE) receives feature flag in ack,
    //    but never receives SurfaceAck(FRAME_PRESENTED) replies.
    sendPacket(legacyFd, UMESHU_MSG_HANDSHAKE,
               umeshu_handshake_payload{uint32_t(getpid()) + 10, UMESHU_ROLE_EXTERNAL_RENDERER});
    auto legacyAck = receive<umeshu_handshake_ack_payload>(legacyFd, UMESHU_MSG_HANDSHAKE_ACK);
    assert((legacyAck.feature_flags & UMESHU_FEATURE_FRAME_RELEASE) != 0);
    uint32_t gen = receive<umeshu_surface_delivered_payload>(legacyFd, UMESHU_MSG_SURFACE_DELIVERED)
                       .surface_generation;
    assert(gen == umeshu_macos_host_get_generation(host));

    char legacyFile[] = "/tmp/umeshu-rel-legacy.XXXXXX";
    int legacyBuf = mkstemp(legacyFile);
    assert(legacyBuf >= 0 && !unlink(legacyFile));
    std::vector<uint32_t> pixels(16 * 16, 0xff223344);
    assert(write(legacyBuf, pixels.data(), pixels.size() * 4) == ssize_t(pixels.size() * 4));
    registerFd(legacyFd, legacyBuf, {5, 0, gen, 16, 16, 16, 1});
    close(legacyBuf);
    auto n = stats(host).presented_frames;
    sendPacket(legacyFd, UMESHU_MSG_FRAME_PRESENT,
               umeshu_frame_present_payload{5, 999, 0, gen, 16, 16, UMESHU_BACKEND_GDI_SURFACE, 0, {}});
    waitFrame(host, ++n);
    quiet(legacyFd);

    // 2. Opt-in GDI & Vulkan peers with UMESHU_ROLE_FLAG_FRAME_RELEASE stripped for normal dispatch.
    uint32_t pid = uint32_t(getpid());
    sendPacket(gdiFd, UMESHU_MSG_HANDSHAKE,
               umeshu_handshake_payload{pid, UMESHU_ROLE_WINEANDROID_DRV | UMESHU_ROLE_FLAG_FRAME_RELEASE});
    assert((receive<umeshu_handshake_ack_payload>(gdiFd, UMESHU_MSG_HANDSHAKE_ACK).feature_flags &
            UMESHU_FEATURE_FRAME_RELEASE) != 0);
    assert(receive<umeshu_surface_delivered_payload>(gdiFd, UMESHU_MSG_SURFACE_DELIVERED).surface_generation ==
           gen);

    sendPacket(vkFd, UMESHU_MSG_HANDSHAKE,
               umeshu_handshake_payload{pid, UMESHU_ROLE_VULKAN_WSI | UMESHU_ROLE_FLAG_FRAME_RELEASE});
    assert((receive<umeshu_handshake_ack_payload>(vkFd, UMESHU_MSG_HANDSHAKE_ACK).feature_flags &
            UMESHU_FEATURE_FRAME_RELEASE) != 0);
    assert(receive<umeshu_surface_delivered_payload>(vkFd, UMESHU_MSG_SURFACE_DELIVERED).surface_generation ==
           gen);

    uint64_t ev = testSocketEvents(host);
    auto sendGeom = [&](int fd, umeshu_window_geometry_payload g) {
        sendPacket(fd, UMESHU_MSG_WINDOW_GEOMETRY, g);
        ++ev;
        auto deadline = umeshu_sock_deadline(3000);
        while (testSocketEvents(host) < ev && umeshu_sock_now_ms() < deadline) usleep(1000);
        assert(testSocketEvents(host) == ev);
    };

    umeshu_window_geometry_payload mainWin{7, 0, 0, 16, 16, UMESHU_WINDOW_VISIBLE_PRIMARY, 0};
    sendGeom(gdiFd, mainWin);
    // Role bit was masked off: GDI receives keyboard input, not WSI.
    assert(!umeshu_macos_host_send_input(host, UMESHU_INPUT_KEY_DOWN, 0, 0, 'A', 0));
    assert(receive<umeshu_input_event_payload>(gdiFd, UMESHU_MSG_INPUT_EVENT).code == 'A');
    quiet(vkFd, 5);

    char gdiFile[] = "/tmp/umeshu-rel-gdi.XXXXXX";
    int gdiBuf = mkstemp(gdiFile);
    assert(gdiBuf >= 0 && !unlink(gdiFile));
    std::fill(pixels.begin(), pixels.end(), 0xff112233);
    assert(write(gdiBuf, pixels.data(), pixels.size() * 4) == ssize_t(pixels.size() * 4));
    registerFd(gdiFd, gdiBuf, {7, 0, gen, 16, 16, 16, 1});
    char vkFile[] = "/tmp/umeshu-rel-vk.XXXXXX";
    int vkBuf = mkstemp(vkFile);
    assert(vkBuf >= 0 && !unlink(vkFile));
    std::fill(pixels.begin(), pixels.end(), 0xffaabbcc);
    assert(write(vkBuf, pixels.data(), pixels.size() * 4) == ssize_t(pixels.size() * 4));
    registerFd(vkFd, vkBuf, {1, 0, gen, 16, 16, 16, 1});

    // Stale generation -> failure ack.
    umeshu_frame_present_payload gdiFrame{7, 100, 0, gen - 1, 16, 16, UMESHU_BACKEND_GDI_SURFACE, 0, {}};
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    expectAck(gdiFd, 7, 100, gen - 1, false);

    // Missing window slot -> failure ack.
    gdiFrame = {77, 101, 0, gen, 16, 16, UMESHU_BACKEND_GDI_SURFACE, 0, {}};
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    expectAck(gdiFd, 77, 101, gen, false);

    // Mismatched dimensions -> failure ack.
    gdiFrame = {7, 102, 0, gen, 8, 8, UMESHU_BACKEND_GDI_SURFACE, 0, {}};
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    expectAck(gdiFd, 7, 102, gen, false);

    // Valid GDI present and deduplicated present -> status_code == 0.
    gdiFrame = {7, 103, 0, gen, 16, 16, UMESHU_BACKEND_GDI_SURFACE, 0, {}};
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    expectAck(gdiFd, 7, 103, gen, true);
    assert(stats(host).presented_frames == ++n);
    gdiFrame.frame_digest = 104;
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    expectAck(gdiFd, 7, 104, gen, true);
    assert(stats(host).presented_frames == n);

    // Popup present -> status_code == 0.
    umeshu_window_geometry_payload popWin{11, 2, 2, 16, 16, UMESHU_WINDOW_VISIBLE_POPUP, 0};
    sendGeom(gdiFd, popWin);
    registerFd(gdiFd, gdiBuf, {11, 0, gen, 16, 16, 16, 1});
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT,
               umeshu_frame_present_payload{11, 105, 0, gen, 16, 16, UMESHU_BACKEND_GDI_SURFACE, 0, {}});
    expectAck(gdiFd, 11, 105, gen, true);
    sendGeom(gdiFd, {11, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED, 0});

    // Deferred GDI: replacement, yield presentation, slot re-register cancel, window destroy cancel, resize cancel.
    umeshu_frame_present_payload vkFrame{1, 200, 0, gen, 16, 16, UMESHU_BACKEND_VULKAN_SWAPCHAIN, 0, {}};
    sendPacket(vkFd, UMESHU_MSG_FRAME_PRESENT, vkFrame);
    expectAck(vkFd, 1, 200, gen, true);

    // Defer 301, then replace with 302 -> 301 gets non-zero discard ack immediately, 302 waits.
    gdiFrame = {7, 301, 0, gen, 16, 16, UMESHU_BACKEND_GDI_SURFACE, 0, {}};
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    sendGeom(gdiFd, mainWin);
    quiet(gdiFd, 10);
    gdiFrame.frame_digest = 302;
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    expectAck(gdiFd, 7, 301, gen, false);
    quiet(gdiFd, 10);

    // Swapchain inactive -> deferred 302 immediately presents with status_code == 0.
    mainWin.reserved = UMESHU_WINDOW_FLAG_SWAPCHAIN_INACTIVE;
    sendGeom(gdiFd, mainWin);
    expectAck(gdiFd, 7, 302, gen, true);
    mainWin.reserved = 0;
    sendGeom(gdiFd, mainWin);

    // Defer 303, then re-register slot -> 303 gets non-zero cancel ack.
    vkFrame.frame_digest = 201;
    sendPacket(vkFd, UMESHU_MSG_FRAME_PRESENT, vkFrame);
    expectAck(vkFd, 1, 201, gen, true);
    gdiFrame.frame_digest = 303;
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    sendGeom(gdiFd, mainWin);
    quiet(gdiFd, 10);
    registerFd(gdiFd, gdiBuf, {7, 0, gen, 16, 16, 16, 1});
    expectAck(gdiFd, 7, 303, gen, false);

    // Defer 304, then resize primary -> 304 gets non-zero cancel ack.
    vkFrame.frame_digest = 202;
    sendPacket(vkFd, UMESHU_MSG_FRAME_PRESENT, vkFrame);
    expectAck(vkFd, 1, 202, gen, true);
    gdiFrame.frame_digest = 304;
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    sendGeom(gdiFd, mainWin);
    quiet(gdiFd, 10);
    sendGeom(gdiFd, {7, 0, 0, 20, 20, UMESHU_WINDOW_RESIZED, 0});
    expectAck(gdiFd, 7, 304, gen, false);

    // Defer 305, then destroy window -> 305 gets non-zero cancel ack.
    sendGeom(gdiFd, mainWin);
    vkFrame.frame_digest = 203;
    sendPacket(vkFd, UMESHU_MSG_FRAME_PRESENT, vkFrame);
    expectAck(vkFd, 1, 203, gen, true);
    gdiFrame.frame_digest = 305;
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    sendGeom(gdiFd, mainWin);
    quiet(gdiFd, 10);
    sendGeom(gdiFd, {7, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED, 0});
    expectAck(gdiFd, 7, 305, gen, false);

    // Defer 306 and let the 200ms idle timer naturally expire -> presents with status_code == 0.
    sendGeom(gdiFd, mainWin);
    registerFd(gdiFd, gdiBuf, {7, 0, gen, 16, 16, 16, 1});
    registerFd(vkFd, vkBuf, {1, 0, gen, 16, 16, 16, 1});
    vkFrame.frame_digest = 204;
    sendPacket(vkFd, UMESHU_MSG_FRAME_PRESENT, vkFrame);
    expectAck(vkFd, 1, 204, gen, true);
    gdiFrame.frame_digest = 306;
    sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
    expectAck(gdiFd, 7, 306, gen, true);

    // A newer GPU present supersedes the queued GDI frame even if the GPU
    // eventually stops for user input. Do not show the old frame on timeout.
    auto presentGpu = [&](uint64_t digest) {
        vkFrame.frame_digest = digest;
        sendPacket(vkFd, UMESHU_MSG_FRAME_PRESENT, vkFrame);
        expectAck(vkFd, vkFrame.window_id, digest, gen, true);
    };
    auto deferGdi = [&](uint64_t digest) {
        gdiFrame.frame_digest = digest;
        sendPacket(gdiFd, UMESHU_MSG_FRAME_PRESENT, gdiFrame);
        sendGeom(gdiFd, mainWin);
        quiet(gdiFd, 10);
    };
    presentGpu(205);
    deferGdi(307);
    for (unsigned i = 0; i < 5; ++i) {
        uint32_t color = 0xff20cc10u + i;
        assert(pwrite(vkBuf, &color, sizeof(color), 0) == sizeof(color));
        presentGpu(206 + i);
    }
    expectAck(gdiFd, 7, 307, gen, false);
    auto current = snapshot(layer, 16, 16);
    n = stats(host).presented_frames;
    quiet(gdiFd, 260);
    assert(stats(host).presented_frames == n && snapshot(layer, 16, 16) == current);

    // A deduplicated present counts, but a popup in the same process does
    // not invalidate deferred content for the primary window.
    presentGpu(211);
    deferGdi(308);
    presentGpu(212);
    expectAck(gdiFd, 7, 308, gen, false);
    assert(stats(host).presented_frames == n);
    deferGdi(309);
    sendGeom(gdiFd, popWin);
    registerFd(vkFd, vkBuf, {11, 0, gen, 16, 16, 16, 1});
    vkFrame.window_id = 11;
    presentGpu(213);
    quiet(gdiFd, 10);
    mainWin.reserved = UMESHU_WINDOW_FLAG_SWAPCHAIN_INACTIVE;
    sendGeom(gdiFd, mainWin);
    expectAck(gdiFd, 7, 309, gen, true);

    close(gdiBuf);
    close(vkBuf);
    umeshu_macos_host_stop_socket(host);
    for (int fd : {legacyFd, gdiFd, vkFd}) close(fd);

    // Verify invalid role with frame-release bit is rejected cleanly.
    int badA, badB, badC;
    socketPairs(host, badA, badB, badC);
    sendPacket(badA, UMESHU_MSG_HANDSHAKE,
               umeshu_handshake_payload{pid, 99u | UMESHU_ROLE_FLAG_FRAME_RELEASE});
    umeshu_sock_reader reader{};
    assert(umeshu_sock_receive(badA, &reader, umeshu_sock_deadline(2000)) < 0);
    umeshu_macos_host_stop_socket(host);
    for (int fd : {badA, badB, badC}) close(fd);
    umeshu_macos_host_free(host);
    puts("frame release handshake and deferred-gdi acks passed");
}

static void captureAndRecordingTest(bool cpu) {
    constexpr unsigned w = 16, h = 12;
    auto host = umeshu_macos_host_new(w, h);
    if (cpu) testForceCpu(host);
    char dir[] = "/tmp/umeshu-cap.XXXXXX";
    assert(mkdtemp(dir));
    NSString *pngPath = [@(dir) stringByAppendingPathComponent:@"frame.png"];

    umeshu_macos_capture_info info{};
    assert(umeshu_macos_host_capture_rgba(host, nullptr, 0, &info) == -ENOENT);
    assert(umeshu_macos_host_capture_png(host, pngPath.fileSystemRepresentation, &info) == -ENOENT);
    assert(![NSFileManager.defaultManager fileExistsAtPath:pngPath]);

    // Present a GDI-like RGBX frame (alpha=0) and verify PNG preserves visible RGB.
    std::vector<uint32_t> frame(w * h, 0x00112233); // little-endian bytes: R=0x33, G=0x22, B=0x11, A=0x00
    frame[0] = 0xff445566;                          // R=0x66, G=0x55, B=0x44, A=0xff
    assert(umeshu_macos_host_present_rgba(host, reinterpret_cast<const uint8_t *>(frame.data()), w, h, w,
                                          nullptr, 0) == 1);
    auto framesBefore = stats(host).presented_frames;
    assert(umeshu_macos_host_capture_rgba(host, nullptr, 0, &info) == 0);
    assert(info.frame == 1 && info.width == w && info.height == h && info.generation == 0);
    std::vector<uint8_t> rgba(w * h * 4);
    assert(umeshu_macos_host_capture_rgba(host, rgba.data(), rgba.size() - 1, &info) == -ENOSPC);
    assert(umeshu_macos_host_capture_rgba(host, rgba.data(), rgba.size(), &info) == 0);
    assert(rgba[0] == 0x66 && rgba[1] == 0x55 && rgba[2] == 0x44 && rgba[3] == 0xff);
    assert(rgba[4] == 0x33 && rgba[5] == 0x22 && rgba[6] == 0x11 && rgba[7] == 0x00);

    assert(umeshu_macos_host_capture_png(host, pngPath.fileSystemRepresentation, &info) == 0);
    assert(info.frame == 1 && info.width == w && info.height == h);
    assert(stats(host).presented_frames == framesBefore);
    NSData *pngData = [NSData dataWithContentsOfFile:pngPath];
    assert(pngData.length > 8);
    const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    assert(memcmp(pngData.bytes, sig, 8) == 0);
    NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:pngData];
    assert(rep && rep.pixelsWide == NSInteger(w) && rep.pixelsHigh == NSInteger(h));
    NSUInteger p0[4]{}, p1[4]{};
    [rep getPixel:p0 atX:0 y:0];
    [rep getPixel:p1 atX:1 y:0];
    assert(p0[0] == 0x66 && p0[1] == 0x55 && p0[2] == 0x44);
    assert(p1[0] == 0x33 && p1[1] == 0x22 && p1[2] == 0x11);

    // Upscaler 2x changes captured PNG dimensions.
    assert(umeshu_macos_host_set_upscaler_mode(host, UMESHU_DISPLAY_UPSCALER_FSR1));
    assert(umeshu_macos_host_capture_png(host, pngPath.fileSystemRepresentation, &info) == 0);
    assert(info.width == 2 * w && info.height == 2 * h);
    assert(umeshu_macos_host_set_upscaler_mode(host, UMESHU_DISPLAY_UPSCALER_OFF));

    // Attach socket, verify popup composition in captured PNG and manual input recording callback.
    int a, b, c;
    socketPairs(host, a, b, c);
    sendPacket(a, UMESHU_MSG_HANDSHAKE,
               umeshu_handshake_payload{uint32_t(getpid()), UMESHU_ROLE_WINEANDROID_DRV | UMESHU_ROLE_FLAG_FRAME_RELEASE});
    receive<umeshu_handshake_ack_payload>(a, UMESHU_MSG_HANDSHAKE_ACK);
    uint32_t gen = receive<umeshu_surface_delivered_payload>(a, UMESHU_MSG_SURFACE_DELIVERED).surface_generation;
    auto waitEv = [&](uint64_t target) {
        auto deadline = umeshu_sock_deadline(3000);
        while (testSocketEvents(host) < target && umeshu_sock_now_ms() < deadline) usleep(1000);
        assert(testSocketEvents(host) == target);
    };
    sendPacket(a, UMESHU_MSG_WINDOW_GEOMETRY,
               umeshu_window_geometry_payload{7, 0, 0, w, h, UMESHU_WINDOW_VISIBLE_PRIMARY, 0});
    waitEv(1);
    sendPacket(a, UMESHU_MSG_WINDOW_GEOMETRY,
               umeshu_window_geometry_payload{11, 4, 3, 4, 4, UMESHU_WINDOW_VISIBLE_POPUP, 0});
    waitEv(2);
    char popFile[] = "/tmp/umeshu-cap-pop.XXXXXX";
    int popFd = mkstemp(popFile);
    assert(popFd >= 0 && !unlink(popFile));
    std::vector<uint32_t> popPixels(4 * 4, 0xff10ee20); // R=0x20, G=0xee, B=0x10
    assert(write(popFd, popPixels.data(), popPixels.size() * 4) == ssize_t(popPixels.size() * 4));
    registerFd(a, popFd, {11, 0, gen, 4, 4, 4, 1});
    close(popFd);
    sendPacket(a, UMESHU_MSG_FRAME_PRESENT,
               umeshu_frame_present_payload{11, 55, 0, gen, 4, 4, UMESHU_BACKEND_GDI_SURFACE, 0, {}});
    assert(receive<umeshu_surface_ack_payload>(a, UMESHU_MSG_SURFACE_ACK).status_code == 0);
    assert(umeshu_macos_host_capture_png(host, pngPath.fileSystemRepresentation, &info) == 0);
    assert(info.generation == gen && info.width == w && info.height == h);
    rep = [NSBitmapImageRep imageRepWithData:[NSData dataWithContentsOfFile:pngPath]];
    NSUInteger pp[4]{};
    [rep getPixel:pp atX:5 y:4];
    assert(pp[0] == 0x20 && pp[1] == 0xee && pp[2] == 0x10);
    sendPacket(a, UMESHU_MSG_WINDOW_GEOMETRY,
               umeshu_window_geometry_payload{11, 0, 0, 0, 0, UMESHU_WINDOW_DESTROYED, 0});
    waitEv(3);

    // Manual input recording callback captures view events, not direct send_input.
    struct Recorded {
        uint8_t kind;
        int32_t x, y;
        uint32_t code;
        int32_t value;
    };
    std::vector<Recorded> recorded;
    umeshu_macos_host_set_input_callback(
        host,
        [](void *ctx, uint8_t kind, int32_t x, int32_t y, uint32_t code, int32_t value) {
            static_cast<std::vector<Recorded> *>(ctx)->push_back({kind, x, y, code, value});
        },
        &recorded);
    auto view = (__bridge_transfer UmeshuMetalView *)umeshu_macos_host_create_view(host, w, h);
    // Direct send_input should not trigger manual view recording.
    assert(!umeshu_macos_host_send_input(host, UMESHU_INPUT_KEY_DOWN, 0, 0, 'B', 0));
    assert(receive<umeshu_input_event_payload>(a, UMESHU_MSG_INPUT_EVENT).code == 'B');
    assert(recorded.empty());

    NSEvent *kd = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0 timestamp:0
                               windowNumber:0 context:nil characters:@"" charactersIgnoringModifiers:@""
                                  isARepeat:NO keyCode:6];
    NSEvent *ku = [NSEvent keyEventWithType:NSEventTypeKeyUp location:NSZeroPoint modifierFlags:0 timestamp:0
                               windowNumber:0 context:nil characters:@"" charactersIgnoringModifiers:@""
                                  isARepeat:NO keyCode:6];
    [view keyDown:kd];
    assert(receive<umeshu_input_event_payload>(a, UMESHU_MSG_INPUT_EVENT).code == 'Z');
    [view keyUp:ku];
    assert(receive<umeshu_input_event_payload>(a, UMESHU_MSG_INPUT_EVENT).code == 'Z');
    view.fastForwardHeld = YES;
    assert(receive<umeshu_input_event_payload>(a, UMESHU_MSG_INPUT_EVENT).code == 0x11);
    umeshu_macos_host_release_held_inputs(host);
    assert(receive<umeshu_input_event_payload>(a, UMESHU_MSG_INPUT_EVENT).code == 0x11);
    assert(recorded.size() == 4);
    assert(recorded[0].kind == UMESHU_INPUT_KEY_DOWN && recorded[0].code == 'Z');
    assert(recorded[1].kind == UMESHU_INPUT_KEY_UP && recorded[1].code == 'Z');
    assert(recorded[2].kind == UMESHU_INPUT_KEY_DOWN && recorded[2].code == 0x11);
    assert(recorded[3].kind == UMESHU_INPUT_KEY_UP && recorded[3].code == 0x11);

    umeshu_macos_host_set_input_callback(host, nullptr, nullptr);
    umeshu_macos_host_stop_socket(host);
    for (int fd : {a, b, c}) close(fd);
    umeshu_macos_host_free(host);
    [NSFileManager.defaultManager removeItemAtPath:@(dir) error:nil];
    printf("on-demand PNG capture and manual input callback passed (cpu=%d)\n", int(cpu));
}

static bool namedUnixSocketAvailable() {
    char dir[] = "/tmp/umeshu-sockprobe.XXXXXX";
    if (!mkdtemp(dir)) return false;
    char path[104];
    snprintf(path, sizeof(path), "%s/s", dir);
    sockaddr_un addr{};
    bool ok = false;
    if (!umeshu_sock_address(path, &addr)) {
        int srv = socket(AF_UNIX, SOCK_STREAM, 0);
        if (srv >= 0) {
            if (!bind(srv, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) && !listen(srv, 4)) {
                int cli = umeshu_sock_connect(path);
                if (cli >= 0) {
                    ok = true;
                    close(cli);
                }
            }
            close(srv);
            unlink(path);
        }
    }
    rmdir(dir);
    return ok;
}

static NSString *playerBinaryPath() {
    char buf[PATH_MAX];
    uint32_t size = sizeof(buf);
    assert(_NSGetExecutablePath(buf, &size) == 0);
    NSString *dir = [@(buf) stringByDeletingLastPathComponent];
    NSString *bin = [dir stringByAppendingPathComponent:@"UmeshuPlayer.app/Contents/MacOS/umeshu-player"];
    assert([NSFileManager.defaultManager isExecutableFileAtPath:bin]);
    return bin;
}

static NSDictionary *sendAutoRequest(NSString *autoDir, NSDictionary *req) {
    NSString *reqPath = [autoDir stringByAppendingPathComponent:@"request.json"];
    NSString *tmpPath = [autoDir stringByAppendingPathComponent:@".req.tmp"];
    NSString *respPath = [autoDir stringByAppendingPathComponent:@"response.json"];
    NSData *data = [NSJSONSerialization dataWithJSONObject:req options:0 error:nil];
    assert([data writeToFile:tmpPath atomically:NO]);
    assert(rename(tmpPath.fileSystemRepresentation, reqPath.fileSystemRepresentation) == 0);
    auto deadline = umeshu_sock_deadline(5000);
    while (![NSFileManager.defaultManager fileExistsAtPath:respPath] && umeshu_sock_now_ms() < deadline)
        usleep(5000);
    assert([NSFileManager.defaultManager fileExistsAtPath:respPath]);
    // Side contract: request.json must already be removed before response.json is published.
    assert(![NSFileManager.defaultManager fileExistsAtPath:reqPath]);
    NSData *respData = [NSData dataWithContentsOfFile:respPath];
    assert(respData.length > 0);
    assert(unlink(respPath.fileSystemRepresentation) == 0);
    id parsed = [NSJSONSerialization JSONObjectWithData:respData options:0 error:nil];
    assert([parsed isKindOfClass:NSDictionary.class]);
    return parsed;
}

static void playerAutomationTest() {
    NSString *playerBin = playerBinaryPath();
    char root[] = "/tmp/umeshu-player-auto.XXXXXX";
    assert(mkdtemp(root));
    NSString *rootDir = @(root);
    NSString *gameDir = [rootDir stringByAppendingPathComponent:@"game"];
    NSString *runtimeDir = [rootDir stringByAppendingPathComponent:@"runtime"];
    NSString *prefixRoot = [rootDir stringByAppendingPathComponent:@"prefixes"];
    NSFileManager *fm = NSFileManager.defaultManager;
    for (NSString *d in @[ gameDir, runtimeDir, prefixRoot ])
        assert([fm createDirectoryAtPath:d withIntermediateDirectories:YES attributes:nil error:nil]);
    assert([@"MZ" writeToFile:[gameDir stringByAppendingPathComponent:@"game.exe"]
                   atomically:YES
                     encoding:NSUTF8StringEncoding
                        error:nil]);

    // Case 1: --presentation wine + --automation + --diagnostic-events + --arg
    {
        NSString *autoDir = [rootDir stringByAppendingPathComponent:@"auto-wine"];
        NSString *logDir = [rootDir stringByAppendingPathComponent:@"logs-wine"];
        NSString *mock = [rootDir stringByAppendingPathComponent:@"mock-wine.sh"];
        NSString *envDump = [rootDir stringByAppendingPathComponent:@"env-wine.txt"];
        assert([fm createDirectoryAtPath:autoDir withIntermediateDirectories:YES attributes:nil error:nil]);
        NSDictionary *sceneSettings = @{
            @"executable": @"wrong.exe", @"prefix_id": @"wrong-prefix", @"extra_args": @[@"wrong-arg"],
            @"frame_rate_cap": @30, @"scaling": @"fill", @"upscaler": @"fsr1",
            @"fast_forward_mode": @"hold", @"text_locale": @"utf8",
            @"env_overrides": @{
                @"WINEDEBUG": @"-all", @"UMESHU_MACOS_PRESENT": @"host",
                @"UMESHU_HOST_SOCKET": @"wrong-socket", @"UMESHU_DIAGNOSTIC_SOCKET": @"wrong-diagnostic",
                @"WINEPREFIX": @"wrong-location", @"UMESHU_DISPLAY_CONFIG_FILE": @"wrong-display"
            }
        };
        NSData *settingsData = [NSJSONSerialization dataWithJSONObject:sceneSettings options:0 error:nil];
        assert([settingsData writeToFile:[autoDir stringByAppendingPathComponent:@"settings.json"] atomically:YES]);
        NSString *script = [NSString stringWithFormat:
            @"#!/bin/sh\n"
             "set -e\n"
             "mkdir -p '%@'\n"
             "printf 'out\\n' > '%@/stdout.log'\n"
             "printf 'err\\n' > '%@/stderr.log'\n"
             "settings=\"\"\n"
             "for arg in \"$@\"; do if [ \"$settings\" = next ]; then settings=\"$arg\"; break; fi; if [ \"$arg\" = --settings-file ]; then settings=next; fi; done\n"
             "test -f \"$settings\"\n"
             "printf 'PRESENT=%%s\\nSOCKET=%%s\\nARGS=%%s\\n' \"$UMESHU_MACOS_PRESENT\" \"$UMESHU_HOST_SOCKET\" \"$*\" > '%@.tmp'\n"
             "cat \"$settings\" >> '%@.tmp'\n"
             "mv '%@.tmp' '%@'\n"
             "printf '{\"event\":\"preparing\",\"log_dir\":\"%@\",\"prefix_dir\":\"%@\"}\\n'\n"
             "printf '{\"event\":\"launched\",\"pid\":1234}\\n'\n"
             "printf '{\"event\":\"diagnostic\",\"diagnostic\":{\"id\":1,\"code\":\"process_started\",\"severity\":\"info\"}}\\n'\n"
             "read line || true\n"
             "printf '{\"event\":\"exited\",\"exit_code\":0,\"stopped\":true,\"abnormal\":false,\"diagnostics\":{\"schema_version\":1,\"primary_id\":null,\"events\":[]}}\\n'\n",
            logDir, logDir, logDir, envDump, envDump, envDump, envDump, logDir, prefixRoot];
        assert([script writeToFile:mock atomically:YES encoding:NSUTF8StringEncoding error:nil]);
        assert(chmod(mock.fileSystemRepresentation, 0700) == 0);

        NSTask *task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:playerBin];
        task.arguments = @[
            @"--presentation", @"wine", @"--automation", autoDir, @"--headless", @"--game-dir", gameDir,
            @"--exe", @"game.exe", @"--runtime-dir", runtimeDir, @"--prefix-root", prefixRoot,
            @"--backend", mock, @"--arg", @"-windowed", @"--arg", @"two words",
            @"--fps", @"45", @"--scaling", @"integer", @"--prefix-id", @"scenario"
        ];
        NSPipe *outPipe = [NSPipe pipe];
        task.standardOutput = outPipe;
        assert([task launchAndReturnError:nil]);

        auto deadline = umeshu_sock_deadline(5000);
        while (![fm fileExistsAtPath:envDump] && umeshu_sock_now_ms() < deadline) usleep(10000);
        assert([fm fileExistsAtPath:envDump]);

        NSDictionary *statsResp = sendAutoRequest(autoDir, @{@"id" : @1, @"cmd" : @"stats"});
        assert([statsResp[@"id"] isEqual:@1] && [statsResp[@"ok"] isEqual:@YES]);
        assert([statsResp[@"presentation"] isEqual:@"wine"]);
        assert(!statsResp[@"audio_samples"] && !statsResp[@"audio_underruns"]);

        NSDictionary *capResp = sendAutoRequest(autoDir, @{@"id" : @2, @"cmd" : @"capture"});
        assert([capResp[@"id"] isEqual:@2] && [capResp[@"ok"] isEqual:@NO] && capResp[@"error"]);

        NSDictionary *stopResp = sendAutoRequest(autoDir, @{@"id" : @3, @"cmd" : @"stop"});
        assert([stopResp[@"id"] isEqual:@3] && [stopResp[@"ok"] isEqual:@YES]);

        [task waitUntilExit];
        assert(task.terminationStatus == 0);

        NSString *dumped = [NSString stringWithContentsOfFile:envDump encoding:NSUTF8StringEncoding error:nil];
        assert([dumped containsString:@"PRESENT=wine\n"]);
        assert([dumped containsString:@"SOCKET=\n"]);
        assert([dumped containsString:@"--diagnostic-events"]);
        assert([dumped containsString:@"-windowed"]);
        assert([dumped containsString:@"two words"]);
        assert(![dumped containsString:@"wrong-"] && ![dumped containsString:@"wrong.exe"]);
        assert([dumped containsString:@"\"WINEDEBUG\":\"-all\""]);
        assert([dumped containsString:@"\"frame_rate_cap\":45"]);
        assert([dumped containsString:@"\"scaling\":\"integer\""]);
        assert([dumped containsString:@"\"upscaler\":\"fsr1\""]);
        assert([dumped containsString:@"\"fast_forward_mode\":\"hold\""]);
        assert([dumped containsString:@"\"text_locale\":\"utf8\""]);
        assert([dumped containsString:@"\"prefix_id\":\"scenario\""]);

        NSString *eventsText = [NSString stringWithContentsOfFile:[autoDir stringByAppendingPathComponent:@"events.ndjson"]
                                                         encoding:NSUTF8StringEncoding
                                                            error:nil];
        assert([eventsText containsString:@"\"event\":\"preparing\""]);
        assert([eventsText containsString:@"\"event\":\"diagnostic\""]);
        assert([eventsText containsString:@"\"event\":\"exited\""]);
        NSData *forwarded = [outPipe.fileHandleForReading readDataToEndOfFile];
        NSString *forwardedText = [[NSString alloc] initWithData:forwarded encoding:NSUTF8StringEncoding];
        assert([forwardedText containsString:@"\"event\":\"diagnostic\""]);

        NSData *resData = [NSData dataWithContentsOfFile:[autoDir stringByAppendingPathComponent:@"result.json"]];
        NSDictionary *res = [NSJSONSerialization JSONObjectWithData:resData options:0 error:nil];
        assert([res[@"event"] isEqual:@"exited"] && [res[@"exit_code"] isEqual:@0]);
        assert([res[@"abnormal"] isEqual:@NO] && [res[@"diagnostics"] isKindOfClass:NSDictionary.class]);
        // Input recording is strictly opt-in via --record-inputs.
        assert(![fm fileExistsAtPath:[autoDir stringByAppendingPathComponent:@"inputs.ndjson"]]);
        assert([fm fileExistsAtPath:[logDir stringByAppendingPathComponent:@"stdout.log"]]);
        assert([fm fileExistsAtPath:[logDir stringByAppendingPathComponent:@"stderr.log"]]);
    }

    // A malformed or redirected settings file must stop before the backend starts.
    for (NSString *fixture in @[@"array", @"link", @"fifo", @"desktop"]) {
        NSString *dir = [rootDir stringByAppendingPathComponent:fixture];
        assert([fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil]);
        NSString *settings = [dir stringByAppendingPathComponent:@"settings.json"];
        if ([fixture isEqual:@"link"]) assert(!symlink("missing", settings.fileSystemRepresentation));
        else if ([fixture isEqual:@"fifo"]) assert(!mkfifo(settings.fileSystemRepresentation, 0600));
        else if ([fixture isEqual:@"desktop"])
            assert([@"{\"virtual_desktop\":{\"width\":0,\"height\":1080}}" writeToFile:settings
                         atomically:YES encoding:NSUTF8StringEncoding error:nil]);
        else assert([@"[]" writeToFile:settings atomically:YES encoding:NSUTF8StringEncoding error:nil]);
        NSTask *task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:playerBin];
        task.arguments = @[@"--automation", dir, @"--headless", @"--game-dir", gameDir,
                           @"--exe", @"game.exe", @"--backend", @"/usr/bin/false"];
        assert([task launchAndReturnError:nil]);
        [task waitUntilExit];
        assert(task.terminationStatus == 2);
        NSData *data = [NSData dataWithContentsOfFile:[dir stringByAppendingPathComponent:@"result.json"]];
        NSDictionary *result = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
        assert([result[@"diagnostics"][@"events"][0][@"code"] isEqual:@"host.settings.invalid"]);
    }

    // Case 1b: Opt-in --record-inputs creates DIR/inputs.ndjson.
    {
        NSString *autoDir = [rootDir stringByAppendingPathComponent:@"auto-record"];
        NSString *inputsPath = [autoDir stringByAppendingPathComponent:@"inputs.ndjson"];
        NSString *mock = [rootDir stringByAppendingPathComponent:@"mock-record.sh"];
        NSString *script = [NSString stringWithFormat:
            @"#!/bin/sh\n"
             "printf '{\"event\":\"preparing\",\"log_dir\":\"%@\",\"prefix_dir\":\"%@\"}\\n'\n"
             "printf '{\"event\":\"exited\",\"exit_code\":0,\"stopped\":false,\"abnormal\":false,\"diagnostics\":{\"schema_version\":1,\"primary_id\":null,\"events\":[]}}\\n'\n",
            rootDir, prefixRoot];
        assert([script writeToFile:mock atomically:YES encoding:NSUTF8StringEncoding error:nil]);
        assert(chmod(mock.fileSystemRepresentation, 0700) == 0);

        NSTask *task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:playerBin];
        task.arguments = @[
            @"--presentation", @"wine", @"--automation", autoDir, @"--record-inputs", inputsPath,
            @"--headless", @"--game-dir", gameDir, @"--exe", @"game.exe",
            @"--runtime-dir", runtimeDir, @"--prefix-root", prefixRoot, @"--backend", mock
        ];
        task.standardOutput = [NSPipe pipe];
        assert([task launchAndReturnError:nil]);
        [task waitUntilExit];
        assert(task.terminationStatus == 0);
        assert([fm fileExistsAtPath:inputsPath]);
    }

    // Case 2: Backend fails early without exited event -> parse stderr error.diagnostics into result.json.
    {
        NSString *autoDir = [rootDir stringByAppendingPathComponent:@"auto-fail"];
        NSString *mock = [rootDir stringByAppendingPathComponent:@"mock-fail.sh"];
        NSString *script =
            @"#!/bin/sh\n"
             "printf '{\"error\":{\"code\":\"runtime_error\",\"message\":\"missing wine\",\"diagnostics\":{\"schema_version\":1,\"primary_id\":1,\"events\":[{\"id\":1,\"code\":\"host.prepare.failed\",\"severity\":\"error\"}]}}}\\n' >&2\n"
             "exit 1\n";
        assert([script writeToFile:mock atomically:YES encoding:NSUTF8StringEncoding error:nil]);
        assert(chmod(mock.fileSystemRepresentation, 0700) == 0);

        NSTask *task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:playerBin];
        task.arguments = @[
            @"--presentation", @"wine", @"--automation", autoDir, @"--headless", @"--game-dir", gameDir,
            @"--exe", @"game.exe", @"--runtime-dir", runtimeDir, @"--prefix-root", prefixRoot,
            @"--backend", mock
        ];
        task.standardError = [NSPipe pipe];
        assert([task launchAndReturnError:nil]);
        [task waitUntilExit];
        assert(task.terminationStatus == 1);

        NSData *resData = [NSData dataWithContentsOfFile:[autoDir stringByAppendingPathComponent:@"result.json"]];
        NSDictionary *res = [NSJSONSerialization JSONObjectWithData:resData options:0 error:nil];
        assert([res[@"event"] isEqual:@"exited"] && [res[@"exit_code"] isEqual:@1]);
        assert([res[@"abnormal"] isEqual:@YES]);
        assert([res[@"error"] isEqual:@"missing wine"]);
        assert([res[@"diagnostics"][@"primary_id"] isEqual:@1]);
        assert([res[@"diagnostics"][@"events"][0][@"code"] isEqual:@"host.prepare.failed"]);
    }

    // Case 3: Default host presentation + live v2 socket + capture/inputs/stats/stop end-to-end.
    if (!namedUnixSocketAvailable()) {
        fprintf(stderr, "SKIP player host-socket automation test: named Unix sockets unavailable\n");
    } else {
        NSString *autoDir = [rootDir stringByAppendingPathComponent:@"auto-host"];
        NSString *mock = [rootDir stringByAppendingPathComponent:@"mock-host.sh"];
        NSString *infoFile = [rootDir stringByAppendingPathComponent:@"host-info.txt"];
        NSString *script = [NSString stringWithFormat:
            @"#!/bin/sh\n"
             "set -e\n"
             "printf '%%s\\n%%s\\n' \"$UMESHU_MACOS_PRESENT\" \"$UMESHU_HOST_SOCKET\" > '%@.tmp'\n"
             "mv '%@.tmp' '%@'\n"
             "printf '{\"event\":\"preparing\",\"log_dir\":\"%@\",\"prefix_dir\":\"%@\"}\\n'\n"
             "printf '{\"event\":\"audio_metrics\",\"audio_samples\":1234,\"audio_underruns\":0}\\n'\n"
             "printf '{\"event\":\"launched\",\"pid\":4321}\\n'\n"
             "read line || true\n"
             "printf '{\"event\":\"exited\",\"exit_code\":0,\"stopped\":true,\"abnormal\":false,\"diagnostics\":{\"schema_version\":1,\"primary_id\":null,\"events\":[]}}\\n'\n",
            infoFile, infoFile, infoFile, rootDir, prefixRoot];
        assert([script writeToFile:mock atomically:YES encoding:NSUTF8StringEncoding error:nil]);
        assert(chmod(mock.fileSystemRepresentation, 0700) == 0);

        NSTask *task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:playerBin];
        // Note: no --presentation flag -> verifies default is host!
        task.arguments = @[
            @"--automation", autoDir, @"--headless", @"--game-dir", gameDir, @"--exe", @"game.exe",
            @"--runtime-dir", runtimeDir, @"--prefix-root", prefixRoot, @"--backend", mock,
            @"--width", @"32", @"--height", @"16"
        ];
        task.standardOutput = [NSPipe pipe];
        assert([task launchAndReturnError:nil]);

        auto deadline = umeshu_sock_deadline(5000);
        while (![fm fileExistsAtPath:infoFile] && umeshu_sock_now_ms() < deadline) usleep(10000);
        assert([fm fileExistsAtPath:infoFile]);
        NSArray<NSString *> *lines = [[NSString stringWithContentsOfFile:infoFile
                                                                encoding:NSUTF8StringEncoding
                                                                   error:nil]
            componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet];
        assert(lines.count >= 2 && [lines[0] isEqual:@"host"] && lines[1].length > 0);

        int prod = umeshu_sock_connect(lines[1].fileSystemRepresentation);
        assert(prod >= 0);
        sendPacket(prod, UMESHU_MSG_HANDSHAKE,
                   umeshu_handshake_payload{uint32_t(getpid()),
                                            UMESHU_ROLE_WINEANDROID_DRV | UMESHU_ROLE_FLAG_FRAME_RELEASE});
        auto ack = receive<umeshu_handshake_ack_payload>(prod, UMESHU_MSG_HANDSHAKE_ACK);
        assert(ack.display_width == 1920 && ack.display_height == 1080);
        assert((ack.feature_flags & UMESHU_FEATURE_FRAME_RELEASE) != 0);
        uint32_t gen = receive<umeshu_surface_delivered_payload>(prod, UMESHU_MSG_SURFACE_DELIVERED)
                           .surface_generation;
        assert(gen == 1);

        // Capture before any frame -> ok: false.
        NSDictionary *noFrame = sendAutoRequest(autoDir, @{@"id" : @10, @"cmd" : @"capture"});
        assert([noFrame[@"id"] isEqual:@10] && [noFrame[@"ok"] isEqual:@NO]);
        NSDictionary *noTarget = sendAutoRequest(autoDir, @{@"id": @101, @"cmd": @"key", @"code": @32});
        assert([noTarget[@"ok"] isEqual:@NO] && [noTarget[@"error"] containsString:@"no eligible game window"]);

        sendPacket(prod, UMESHU_MSG_WINDOW_GEOMETRY,
                   umeshu_window_geometry_payload{7, 0, 0, 32, 16, UMESHU_WINDOW_VISIBLE_PRIMARY, 0});
        char bufPath[] = "/tmp/umeshu-auto-buf.XXXXXX";
        int bufFd = mkstemp(bufPath);
        assert(bufFd >= 0 && !unlink(bufPath));
        std::vector<uint32_t> frame(32 * 16, 0xff112233); // R=0x33, G=0x22, B=0x11
        assert(write(bufFd, frame.data(), frame.size() * 4) == ssize_t(frame.size() * 4));
        registerFd(prod, bufFd, {7, 0, gen, 32, 16, 32, 1});
        close(bufFd);
        sendPacket(prod, UMESHU_MSG_FRAME_PRESENT,
                   umeshu_frame_present_payload{7, 42, 0, gen, 32, 16, UMESHU_BACKEND_GDI_SURFACE, 0, {}});
        auto rel = receive<umeshu_surface_ack_payload>(prod, UMESHU_MSG_SURFACE_ACK);
        assert(rel.state == UMESHU_SURFACE_ACK_FRAME_PRESENTED && rel.frame_number == 42 && rel.status_code == 0);

        NSDictionary *st = sendAutoRequest(autoDir, @{@"id" : @11, @"cmd" : @"stats"});
        assert([st[@"ok"] isEqual:@YES] && [st[@"presented_frames"] isEqual:@1] && [st[@"generation"] isEqual:@1]);
        assert([st[@"audio_samples"] isEqual:@1234] && [st[@"audio_underruns"] isEqual:@0]);

        NSDictionary *cap = sendAutoRequest(autoDir, @{@"id" : @12, @"cmd" : @"capture"});
        assert([cap[@"id"] isEqual:@12] && [cap[@"ok"] isEqual:@YES]);
        assert([cap[@"source"] isEqual:@"macos_compositor"]);
        assert([cap[@"frame"] isEqual:@1] && [cap[@"width"] isEqual:@32] &&
               [cap[@"height"] isEqual:@16] && [cap[@"generation"] isEqual:@1]);
        NSData *png = [NSData dataWithContentsOfFile:[autoDir stringByAppendingPathComponent:@"frame.png"]];
        NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:png];
        assert(rep && rep.pixelsWide == 32 && rep.pixelsHigh == 16);
        NSUInteger px[4]{};
        [rep getPixel:px atX:0 y:0];
        assert(px[0] == 0x33 && px[1] == 0x22 && px[2] == 0x11);

        // Exercise all input commands.
        auto expectIn = [&](uint8_t kind, int32_t x, int32_t y, uint32_t code) {
            auto in = receive<umeshu_input_event_payload>(prod, UMESHU_MSG_INPUT_EVENT);
            assert(in.window_id == 7 && in.kind == kind && in.x == x && in.y == y && in.code == code);
        };
        assert([sendAutoRequest(autoDir, @{@"id" : @13, @"cmd" : @"move", @"x" : @5, @"y" : @6})[@"ok"]
            isEqual:@YES]);
        expectIn(UMESHU_INPUT_POINTER_MOVE, 5, 6, 0);
        assert([sendAutoRequest(autoDir,
                                @{@"id" : @14, @"cmd" : @"mouse_down", @"x" : @5, @"y" : @6, @"button" : @"right"})
                    [@"ok"] isEqual:@YES]);
        expectIn(UMESHU_INPUT_MOUSE_DOWN, 5, 6, UMESHU_MOUSE_RIGHT);
        assert([sendAutoRequest(autoDir,
                                @{@"id" : @15, @"cmd" : @"mouse_up", @"x" : @5, @"y" : @6, @"button" : @2})[@"ok"]
            isEqual:@YES]);
        expectIn(UMESHU_INPUT_MOUSE_UP, 5, 6, UMESHU_MOUSE_RIGHT);
        assert([sendAutoRequest(autoDir, @{@"id" : @16, @"cmd" : @"click", @"x" : @12, @"y" : @8, @"hold_ms" : @0})
                    [@"ok"] isEqual:@YES]);
        expectIn(UMESHU_INPUT_POINTER_MOVE, 12, 8, 0);
        expectIn(UMESHU_INPUT_MOUSE_DOWN, 12, 8, UMESHU_MOUSE_LEFT);
        expectIn(UMESHU_INPUT_MOUSE_UP, 12, 8, UMESHU_MOUSE_LEFT);
        assert([sendAutoRequest(autoDir, @{@"id" : @17, @"cmd" : @"key_down", @"code" : @65})[@"ok"] isEqual:@YES]);
        expectIn(UMESHU_INPUT_KEY_DOWN, 0, 0, 65);
        assert([sendAutoRequest(autoDir, @{@"id" : @18, @"cmd" : @"key_up", @"code" : @65})[@"ok"] isEqual:@YES]);
        expectIn(UMESHU_INPUT_KEY_UP, 0, 0, 65);
        assert([sendAutoRequest(autoDir, @{@"id" : @19, @"cmd" : @"key", @"code" : @13, @"hold_ms" : @0})[@"ok"]
            isEqual:@YES]);
        expectIn(UMESHU_INPUT_KEY_DOWN, 0, 0, 13);
        expectIn(UMESHU_INPUT_KEY_UP, 0, 0, 13);
        assert([sendAutoRequest(autoDir, @{@"id" : @20, @"cmd" : @"text", @"text" : @"A\u3042\U0001F600"})[@"ok"]
            isEqual:@YES]);
        expectIn(UMESHU_INPUT_UNICODE_CHAR, 0, 0, 'A');
        expectIn(UMESHU_INPUT_UNICODE_CHAR, 0, 0, 0x3042);
        expectIn(UMESHU_INPUT_UNICODE_CHAR, 0, 0, 0x1F600);

        NSDictionary *bad = sendAutoRequest(autoDir, @{@"id" : @21, @"cmd" : @"bogus"});
        assert([bad[@"id"] isEqual:@21] && [bad[@"ok"] isEqual:@NO] && bad[@"error"]);

        assert([sendAutoRequest(autoDir, @{@"id" : @22, @"cmd" : @"stop"})[@"ok"] isEqual:@YES]);
        close(prod);
        [task waitUntilExit];
        assert(task.terminationStatus == 0);
        NSData *resData = [NSData dataWithContentsOfFile:[autoDir stringByAppendingPathComponent:@"result.json"]];
        NSDictionary *res = [NSJSONSerialization JSONObjectWithData:resData options:0 error:nil];
        assert([res[@"event"] isEqual:@"exited"] && [res[@"exit_code"] isEqual:@0] && [res[@"abnormal"] isEqual:@NO]);

        // Without CLI overrides, retain the file's exe, arguments, prefix
        // and virtual desktop. Honor native window events from older backends.
        autoDir = [rootDir stringByAppendingPathComponent:@"auto-legacy"];
        assert([fm createDirectoryAtPath:autoDir withIntermediateDirectories:YES attributes:nil error:nil]);
        NSDictionary *custom = @{
            @"prefix_id": @"file-prefix", @"extra_args": @[@"file-arg"], @"executable": @"game.exe",
            @"virtual_desktop": @{@"width": @2560, @"height": @1440}
        };
        NSData *json = [NSJSONSerialization dataWithJSONObject:custom options:0 error:nil];
        assert([json writeToFile:[autoDir stringByAppendingPathComponent:@"settings.json"] atomically:YES]);
        NSString *dump = [autoDir stringByAppendingPathComponent:@"dump.json"];
        script = [NSString stringWithFormat:
            @"#!/bin/sh\n"
             "set -e\n"
             "while [ \"$1\" != --settings-file ]; do shift; done\n"
             "cat \"$2\" > '%@.tmp'\n"
             "mv '%@.tmp' '%@'\n"
             "printf '{\"event\":\"preparing\",\"presentation\":\"wine\"}\\n'\n"
             "printf '{\"event\":\"audio_metrics\",\"audio_samples\":2400}\\n'\n"
             "read line || true\n", dump, dump, dump];
        assert([script writeToFile:mock atomically:YES encoding:NSUTF8StringEncoding error:nil]);
        assert(!chmod(mock.fileSystemRepresentation, 0700));
        task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:playerBin];
        task.arguments = @[@"--automation", autoDir, @"--headless", @"--game-dir", gameDir,
                           @"--runtime-dir", runtimeDir, @"--prefix-root", prefixRoot, @"--backend", mock];
        task.standardOutput = [NSPipe pipe];
        assert([task launchAndReturnError:nil]);
        NSString *events = [autoDir stringByAppendingPathComponent:@"events.ndjson"];
        deadline = umeshu_sock_deadline(5000);
        while (![[NSString stringWithContentsOfFile:events encoding:NSUTF8StringEncoding error:nil]
                 containsString:@"audio_metrics"] && umeshu_sock_now_ms() < deadline) usleep(10000);
        json = [NSData dataWithContentsOfFile:dump];
        NSDictionary *actual = json.length ? [NSJSONSerialization JSONObjectWithData:json options:0 error:nil] : nil;
        assert([actual isKindOfClass:NSDictionary.class]);
        for (NSString *key in custom) assert([actual[key] isEqual:custom[key]]);
        NSString *sock = actual[@"env_overrides"][@"UMESHU_HOST_SOCKET"];
        prod = umeshu_sock_connect(sock.fileSystemRepresentation);
        assert(prod >= 0);
        sendPacket(prod, UMESHU_MSG_HANDSHAKE,
                   umeshu_handshake_payload{uint32_t(getpid()), UMESHU_ROLE_WINEANDROID_DRV});
        ack = receive<umeshu_handshake_ack_payload>(prod, UMESHU_MSG_HANDSHAKE_ACK);
        assert(ack.display_width == 2560 && ack.display_height == 1440);
        close(prod);
        st = sendAutoRequest(autoDir, @{@"id": @23, @"cmd": @"stats"});
        assert([st[@"presentation"] isEqual:@"wine"]);
        assert([st[@"audio_samples"] isEqual:@2400] && !st[@"audio_underruns"]);
        for (NSString *cmd in @[@"key", @"capture"]) {
            NSDictionary *blocked = sendAutoRequest(autoDir, @{@"id": cmd, @"cmd": cmd});
            assert([blocked[@"ok"] isEqual:@NO] && [blocked[@"blocked"] isEqual:@YES]);
        }
        assert([sendAutoRequest(autoDir, @{@"id": @24, @"cmd": @"stop"})[@"ok"] isEqual:@YES]);
        [task waitUntilExit];
        assert(task.terminationStatus == 0);

        // Case 4: CLI --virtual-desktop, --fast-forward-mode hold and --no-dedup override settings.json.
        autoDir = [rootDir stringByAppendingPathComponent:@"auto-cli-override"];
        assert([fm createDirectoryAtPath:autoDir withIntermediateDirectories:YES attributes:nil error:nil]);
        NSDictionary *overrideBase = @{
            @"virtual_desktop" : @{@"width" : @2560, @"height" : @1440},
            @"fast_forward_mode" : @"toggle"
        };
        json = [NSJSONSerialization dataWithJSONObject:overrideBase options:0 error:nil];
        assert([json writeToFile:[autoDir stringByAppendingPathComponent:@"settings.json"] atomically:YES]);
        NSString *overrideDump = [autoDir stringByAppendingPathComponent:@"dump.json"];
        NSString *displayConfDump = [autoDir stringByAppendingPathComponent:@"display.conf.txt"];
        script = [NSString stringWithFormat:
            @"#!/bin/sh\n"
             "set -e\n"
             "cp \"$UMESHU_DISPLAY_CONFIG_FILE\" '%@.tmp'\n"
             "mv '%@.tmp' '%@'\n"
             "while [ \"$1\" != --settings-file ]; do shift; done\n"
             "cat \"$2\" > '%@.tmp'\n"
             "mv '%@.tmp' '%@'\n"
             "printf '{\"event\":\"preparing\",\"presentation\":\"host\"}\\n'\n"
             "read line || true\n"
             "printf '{\"event\":\"exited\",\"exit_code\":0,\"stopped\":true,\"abnormal\":false,\"diagnostics\":{\"schema_version\":1,\"primary_id\":null,\"events\":[]}}\\n'\n",
            displayConfDump, displayConfDump, displayConfDump, overrideDump, overrideDump, overrideDump];
        assert([script writeToFile:mock atomically:YES encoding:NSUTF8StringEncoding error:nil]);
        assert(!chmod(mock.fileSystemRepresentation, 0700));
        task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:playerBin];
        task.arguments = @[
            @"--automation", autoDir, @"--headless", @"--game-dir", gameDir, @"--exe", @"game.exe",
            @"--runtime-dir", runtimeDir, @"--prefix-root", prefixRoot, @"--backend", mock,
            @"--virtual-desktop", @"1600x900", @"--fast-forward-mode", @"hold", @"--no-dedup"
        ];
        task.standardOutput = [NSPipe pipe];
        assert([task launchAndReturnError:nil]);
        deadline = umeshu_sock_deadline(5000);
        while (![fm fileExistsAtPath:overrideDump] && umeshu_sock_now_ms() < deadline) usleep(10000);
        assert([fm fileExistsAtPath:overrideDump]);
        NSData *overrideData = [NSData dataWithContentsOfFile:overrideDump];
        NSDictionary *overridden =
            overrideData.length ? [NSJSONSerialization JSONObjectWithData:overrideData options:0 error:nil] : nil;
        assert([overridden isKindOfClass:NSDictionary.class]);
        assert(([overridden[@"virtual_desktop"] isEqual:@{@"width" : @1600, @"height" : @900}]));
        assert([overridden[@"fast_forward_mode"] isEqual:@"hold"]);
        NSString *confText = [NSString stringWithContentsOfFile:displayConfDump encoding:NSUTF8StringEncoding error:nil];
        assert([confText containsString:@"dedup=0\n"]);
        sock = overridden[@"env_overrides"][@"UMESHU_HOST_SOCKET"];
        prod = umeshu_sock_connect(sock.fileSystemRepresentation);
        assert(prod >= 0);
        sendPacket(prod, UMESHU_MSG_HANDSHAKE,
                   umeshu_handshake_payload{uint32_t(getpid()),
                                            UMESHU_ROLE_WINEANDROID_DRV | UMESHU_ROLE_FLAG_FRAME_RELEASE});
        ack = receive<umeshu_handshake_ack_payload>(prod, UMESHU_MSG_HANDSHAKE_ACK);
        assert(ack.display_width == 1600 && ack.display_height == 900 && ack.max_refresh_mhz == 60000);
        gen = receive<umeshu_surface_delivered_payload>(prod, UMESHU_MSG_SURFACE_DELIVERED).surface_generation;
        sendPacket(prod, UMESHU_MSG_WINDOW_GEOMETRY,
                   umeshu_window_geometry_payload{7, 0, 0, 16, 16, UMESHU_WINDOW_VISIBLE_PRIMARY, 0});
        char noDedupBufPath[] = "/tmp/umeshu-nodedup.XXXXXX";
        int noDedupFd = mkstemp(noDedupBufPath);
        assert(noDedupFd >= 0 && !unlink(noDedupBufPath));
        std::vector<uint32_t> sameFrame(16 * 16, 0xff224466);
        assert(write(noDedupFd, sameFrame.data(), sameFrame.size() * 4) == ssize_t(sameFrame.size() * 4));
        registerFd(prod, noDedupFd, {7, 0, gen, 16, 16, 16, 1});
        close(noDedupFd);
        for (uint64_t seq = 1; seq <= 2; ++seq) {
            sendPacket(prod, UMESHU_MSG_FRAME_PRESENT,
                       umeshu_frame_present_payload{7, seq, 0, gen, 16, 16, UMESHU_BACKEND_GDI_SURFACE, 0, {}});
            auto ackRel = receive<umeshu_surface_ack_payload>(prod, UMESHU_MSG_SURFACE_ACK);
            assert(ackRel.status_code == 0 && ackRel.frame_number == seq);
        }
        st = sendAutoRequest(autoDir, @{@"id" : @25, @"cmd" : @"stats"});
        assert([st[@"presented_frames"] isEqual:@2] && [st[@"deduplicated_frames"] isEqual:@0]);
        assert([sendAutoRequest(autoDir, @{@"id" : @26, @"cmd" : @"stop"})[@"ok"] isEqual:@YES]);
        close(prod);
        [task waitUntilExit];
        assert(task.terminationStatus == 0);

        // Case 5: settings.json env_overrides for dedup and damage overlay are honored when CLI omits them.
        autoDir = [rootDir stringByAppendingPathComponent:@"auto-env-display"];
        assert([fm createDirectoryAtPath:autoDir withIntermediateDirectories:YES attributes:nil error:nil]);
        NSDictionary *envDisplay = @{
            @"env_overrides" : @{@"UMESHU_DISPLAY_DEDUP" : @"0", @"UMESHU_DAMAGE_OVERLAY" : @"1"}
        };
        json = [NSJSONSerialization dataWithJSONObject:envDisplay options:0 error:nil];
        assert([json writeToFile:[autoDir stringByAppendingPathComponent:@"settings.json"] atomically:YES]);
        NSString *envConfDump = [autoDir stringByAppendingPathComponent:@"env-display.conf"];
        script = [NSString stringWithFormat:
            @"#!/bin/sh\n"
             "set -e\n"
             "cp \"$UMESHU_DISPLAY_CONFIG_FILE\" '%@'\n"
             "printf '{\"event\":\"exited\",\"exit_code\":0,\"stopped\":false,\"abnormal\":false,\"diagnostics\":{\"schema_version\":1,\"primary_id\":null,\"events\":[]}}\\n'\n",
            envConfDump];
        assert([script writeToFile:mock atomically:YES encoding:NSUTF8StringEncoding error:nil]);
        assert(!chmod(mock.fileSystemRepresentation, 0700));
        task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:playerBin];
        task.arguments = @[
            @"--automation", autoDir, @"--headless", @"--game-dir", gameDir, @"--exe", @"game.exe",
            @"--runtime-dir", runtimeDir, @"--prefix-root", prefixRoot, @"--backend", mock
        ];
        task.standardOutput = [NSPipe pipe];
        assert([task launchAndReturnError:nil]);
        [task waitUntilExit];
        assert(task.terminationStatus == 0);
        confText = [NSString stringWithContentsOfFile:envConfDump encoding:NSUTF8StringEncoding error:nil];
        assert([confText containsString:@"dedup=0\n"] && [confText containsString:@"damage_overlay=1\n"]);
    }

    // Case 6: Real umeshu-backend plan matches umeshu_macos_resolve_display_plan bit-for-bit.
    NSString *backendBin = [[playerBin stringByDeletingLastPathComponent]
        stringByAppendingPathComponent:@"umeshu-backend"];
    assert([fm isExecutableFileAtPath:backendBin]);
    NSString *factsPath = [rootDir stringByAppendingPathComponent:@"facts.json"];
    NSString *capsPath = [rootDir stringByAppendingPathComponent:@"caps.json"];
    assert([@"{\"primary_executable\":\"game.exe\",\"arch\":\"x86\",\"engine\":\"generic_windows\",\"detected_locale\":\"utf8\",\"recommended_graphics\":\"gdi_dirty_surface\"}"
        writeToFile:factsPath atomically:YES encoding:NSUTF8StringEncoding error:nil]);
    assert([@"{}" writeToFile:capsPath atomically:YES encoding:NSUTF8StringEncoding error:nil]);
    auto runBackendPlan = [&](NSArray<NSString *> *extraArgs) -> NSDictionary * {
        NSTask *t = [NSTask new];
        t.executableURL = [NSURL fileURLWithPath:backendBin];
        NSMutableArray<NSString *> *args = [@[
            @"plan", @"--game-dir", gameDir, @"--facts-file", factsPath, @"--caps-file", capsPath
        ] mutableCopy];
        [args addObjectsFromArray:extraArgs];
        t.arguments = args;
        NSPipe *pipe = [NSPipe pipe];
        t.standardOutput = pipe;
        assert([t launchAndReturnError:nil]);
        NSData *out = [pipe.fileHandleForReading readDataToEndOfFile];
        [t waitUntilExit];
        assert(t.terminationStatus == 0);
        NSDictionary *plan = [NSJSONSerialization JSONObjectWithData:out options:0 error:nil];
        assert([plan isKindOfClass:NSDictionary.class]);
        return plan[@"display"];
    };
    struct PlanCase {
        uint32_t sw, sh, smhz, vw, vh;
    };
    for (PlanCase tc : {
             PlanCase{0, 0, 0, 0, 0},
             PlanCase{3024, 1964, 120000, 0, 0},
             PlanCase{1440, 2560, 144000, 0, 0},
             PlanCase{1440, 900, 75000, 0, 0},
             PlanCase{3024, 1964, 120000, 1280, 720},
         }) {
        uint32_t ew = 0, eh = 0, emhz = 0;
        assert(umeshu_macos_resolve_display_plan(tc.sw, tc.sh, tc.smhz, tc.vw, tc.vh, &ew, &eh, &emhz) == 0);
        NSMutableArray<NSString *> *extra = [NSMutableArray array];
        if (tc.sw && tc.sh) {
            [extra addObjectsFromArray:@[
                @"--display-width", [NSString stringWithFormat:@"%u", tc.sw],
                @"--display-height", [NSString stringWithFormat:@"%u", tc.sh]
            ]];
        }
        if (tc.smhz) {
            [extra addObjectsFromArray:@[
                @"--display-refresh-mhz", [NSString stringWithFormat:@"%u", tc.smhz]
            ]];
        }
        if (tc.vw && tc.vh) {
            [extra addObjectsFromArray:@[
                @"--settings-json",
                [NSString stringWithFormat:@"{\"virtual_desktop\":{\"width\":%u,\"height\":%u}}", tc.vw, tc.vh]
            ]];
        }
        NSDictionary *disp = runBackendPlan(extra);
        assert([disp[@"virtual_width"] unsignedIntValue] == ew);
        assert([disp[@"virtual_height"] unsignedIntValue] == eh);
        assert([disp[@"max_refresh_mhz"] unsignedIntValue] == emhz);
    }

    // Case 7: GUI player reads its NSScreen backing pixels + max refresh and keeps host socket and backend aligned.
    CFDictionaryRef guiSession = CGSessionCopyCurrentDictionary();
    uint32_t displayCount = 0;
    bool hasGuiDisplay = guiSession &&
                         CGGetActiveDisplayList(0, nullptr, &displayCount) == kCGErrorSuccess &&
                         displayCount > 0 && namedUnixSocketAvailable();
    if (guiSession) CFRelease(guiSession);
    if (!hasGuiDisplay) {
        puts("SKIP GUI player NSScreen display consistency test: no active GUI display or named socket");
    } else {
        for (NSString *explicitDesktop in @[ @"", @"1280x720" ]) {
            NSString *tag = explicitDesktop.length ? @"explicit" : @"auto";
            NSString *infoFile = [rootDir stringByAppendingPathComponent:[NSString stringWithFormat:@"gui-%@.json", tag]];
            NSString *doneFile = [rootDir stringByAppendingPathComponent:[NSString stringWithFormat:@"gui-%@.done", tag]];
            NSString *mockGui = [rootDir stringByAppendingPathComponent:[NSString stringWithFormat:@"mock-gui-%@.py", tag]];
            NSString *pyScript = [NSString stringWithFormat:
                @"#!/usr/bin/env python3\n"
                 "import json, os, sys, time\n"
                 "info = {'socket': os.environ.get('UMESHU_HOST_SOCKET', ''), 'argv': sys.argv[1:]}\n"
                 "tmp = '%@.tmp'\n"
                 "with open(tmp, 'w') as f: json.dump(info, f)\n"
                 "os.replace(tmp, '%@')\n"
                 "deadline = time.monotonic() + 5.0\n"
                 "while not os.path.exists('%@') and time.monotonic() < deadline:\n"
                 "    time.sleep(0.01)\n"
                 "print(json.dumps({'event':'exited','exit_code':0,'stopped':False,'abnormal':False,'diagnostics':{'schema_version':1,'primary_id':None,'events':[]}}), flush=True)\n",
                infoFile, infoFile, doneFile];
            assert([pyScript writeToFile:mockGui atomically:YES encoding:NSUTF8StringEncoding error:nil]);
            assert(!chmod(mockGui.fileSystemRepresentation, 0700));
            NSTask *guiTask = [NSTask new];
            guiTask.executableURL = [NSURL fileURLWithPath:playerBin];
            NSMutableArray<NSString *> *guiArgs = [@[
                @"--game-dir", gameDir, @"--exe", @"game.exe", @"--runtime-dir", runtimeDir,
                @"--prefix-root", prefixRoot, @"--backend", mockGui, @"--width", @"640", @"--height", @"400"
            ] mutableCopy];
            if (explicitDesktop.length) [guiArgs addObjectsFromArray:@[ @"--virtual-desktop", explicitDesktop ]];
            guiTask.arguments = guiArgs;
            guiTask.standardOutput = [NSPipe pipe];
            assert([guiTask launchAndReturnError:nil]);
            auto deadline = umeshu_sock_deadline(5000);
            while (![fm fileExistsAtPath:infoFile] && umeshu_sock_now_ms() < deadline) usleep(10000);
            assert([fm fileExistsAtPath:infoFile]);
            NSDictionary *info = [NSJSONSerialization JSONObjectWithData:[NSData dataWithContentsOfFile:infoFile]
                                                                 options:0
                                                                   error:nil];
            NSString *sockPath = info[@"socket"];
            NSArray<NSString *> *backendArgv = info[@"argv"];
            assert(sockPath.length > 0 && [backendArgv isKindOfClass:NSArray.class]);
            int prod = umeshu_sock_connect(sockPath.fileSystemRepresentation);
            assert(prod >= 0);
            sendPacket(prod, UMESHU_MSG_HANDSHAKE,
                       umeshu_handshake_payload{uint32_t(getpid()), UMESHU_ROLE_WINEANDROID_DRV});
            auto ack = receive<umeshu_handshake_ack_payload>(prod, UMESHU_MSG_HANDSHAKE_ACK);
            close(prod);
            // Forward the exact display + settings flags emitted by GUI player to real umeshu-backend plan.
            NSMutableArray<NSString *> *planExtra = [NSMutableArray array];
            BOOL sawDisplayWidth = NO;
            for (NSUInteger i = 0; i + 1 < backendArgv.count; ++i) {
                NSString *flag = backendArgv[i];
                if ([@[ @"--display-width", @"--display-height", @"--display-refresh-mhz",
                        @"--display-density-dpi", @"--settings-json" ] containsObject:flag]) {
                    if ([flag isEqual:@"--display-width"]) sawDisplayWidth = YES;
                    [planExtra addObject:flag];
                    [planExtra addObject:backendArgv[++i]];
                }
            }
            assert(sawDisplayWidth);
            NSDictionary *planned = runBackendPlan(planExtra);
            assert(ack.display_width == [planned[@"virtual_width"] unsignedIntValue]);
            assert(ack.display_height == [planned[@"virtual_height"] unsignedIntValue]);
            assert(ack.max_refresh_mhz == [planned[@"max_refresh_mhz"] unsignedIntValue]);
            if (explicitDesktop.length) {
                assert(ack.display_width == 1280 && ack.display_height == 720);
            } else {
                assert(ack.display_width >= 1920 && ack.display_height >= 1080);
            }
            assert([@"ok" writeToFile:doneFile atomically:YES encoding:NSUTF8StringEncoding error:nil]);
            [guiTask waitUntilExit];
            assert(guiTask.terminationStatus == 0);
        }
        puts("GUI player NSScreen host-socket and backend plan consistency passed");
    }

    [fm removeItemAtPath:rootDir error:nil];
    puts("player presentation modes, diagnostics and automation protocol passed");
}

static void displayPolicyTest() {
    uint32_t w = 0, h = 0, mhz = 0;
    assert(umeshu_macos_resolve_display_plan(0, 0, 0, 0, 0, nullptr, &h, &mhz) == -1);
    assert(umeshu_macos_resolve_display_plan(0, 0, 0, 0, 0, &w, nullptr, &mhz) == -1);
    assert(umeshu_macos_resolve_display_plan(0, 0, 0, 0, 0, &w, &h, nullptr) == -1);
    assert(umeshu_macos_resolve_display_plan(3024, 1964, 120000, 1280, 0, &w, &h, &mhz) == -1);
    assert(umeshu_macos_resolve_display_plan(3024, 1964, 120000, 0, 720, &w, &h, &mhz) == -1);

    assert(umeshu_macos_resolve_display_plan(0, 0, 0, 0, 0, &w, &h, &mhz) == 0);
    assert(w == 1920 && h == 1080 && mhz == 60000);
    assert(umeshu_macos_resolve_display_plan(3024, 1964, 120000, 0, 0, &w, &h, &mhz) == 0);
    assert(w == 3024 && h == 1964 && mhz == 120000);
    assert(umeshu_macos_resolve_display_plan(1440, 2560, 144000, 0, 0, &w, &h, &mhz) == 0);
    assert(w == 2560 && h == 1440 && mhz == 144000);
    assert(umeshu_macos_resolve_display_plan(1440, 900, 60000, 0, 0, &w, &h, &mhz) == 0);
    assert(w == 1920 && h == 1080 && mhz == 60000);
    assert(umeshu_macos_resolve_display_plan(3024, 1964, 120000, 1280, 720, &w, &h, &mhz) == 0);
    assert(w == 1280 && h == 720 && mhz == 120000);

    // Separate spaces: 960x600 window points on a 2x Retina display (1920x1200 view backing pixels),
    // 3024x1964@120Hz guest virtual desktop, and an 800x600 game frame across scaling modes.
    auto host = umeshu_macos_host_new(800, 600);
    assert(host);
    CALayer *container = [CALayer layer], *layer = [CALayer layer];
    container.frame = CGRectMake(0, 0, 960, 600);
    container.geometryFlipped = YES;
    [container addSublayer:layer];
    assert(umeshu_macos_host_attach_layer(host, (__bridge void *)layer));
    int32_t rect[4]{}, cx = -1, cy = -1;
    // Fit: 800x600 -> 1600x1200 centered at x=160 in 1920x1200 backing pixels (x=80, 800x600 pt).
    assert(umeshu_macos_host_set_view_size(host, 1920, 1200, 2.0, rect));
    assert(rect[0] == 160 && rect[1] == 0 && rect[2] == 1600 && rect[3] == 1200);
    assert(CGRectEqualToRect(layer.frame, CGRectMake(80, 0, 800, 600)));
    assert(umeshu_macos_host_map_pointer(host, 960.0f, 600.0f, &cx, &cy) && cx == 400 && cy == 300);
    // Integer: 2x exact (1600x1200 backing px).
    assert(umeshu_macos_host_set_scaling_mode(host, 1, rect));
    assert(rect[0] == 160 && rect[1] == 0 && rect[2] == 1600 && rect[3] == 1200);
    // Stretch: full 1920x1200 backing px.
    assert(umeshu_macos_host_set_scaling_mode(host, 2, rect));
    assert(rect[0] == 0 && rect[1] == 0 && rect[2] == 1920 && rect[3] == 1200);
    assert(umeshu_macos_host_map_pointer(host, 960.0f, 600.0f, &cx, &cy) && cx == 400 && cy == 300);
    // Fill: 2.4x -> 1920x1440 centered at y=-120 backing px (y=-60 pt), clipped to container.
    assert(umeshu_macos_host_set_scaling_mode(host, 3, rect));
    assert(rect[0] == 0 && rect[1] == -120 && rect[2] == 1920 && rect[3] == 1440);
    assert(container.masksToBounds && CGRectEqualToRect(layer.frame, CGRectMake(0, -60, 960, 720)));
    assert(umeshu_macos_host_map_pointer(host, 0.0f, 0.0f, &cx, &cy) && cx == 0 && cy == 50);
    umeshu_macos_host_free(host);
    puts("display policy resolution and coordinate space separation passed");
}

int main() {
    @autoreleasepool {
        displayPolicyTest();
        framePolicyTest();
        frameReleaseTest();
        captureAndRecordingTest(false);
        if (MTLCreateSystemDefaultDevice()) captureAndRecordingTest(true);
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
        playerAutomationTest();
        if (io32) CFRelease(io32);
        if (io) CFRelease(io);
        printf("macOS compositor passed (Metal %u)\n", s.metal_active);
    }
}
