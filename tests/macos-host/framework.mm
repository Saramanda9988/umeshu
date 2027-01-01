// Run against the built framework and a separate native macdrv producer.
// The same assertions apply to Metal and the CPU compositor.
#import <Foundation/Foundation.h>
#import <QuartzCore/QuartzCore.h>
#include <UmeshuRuntime/umeshu_macos.h>
#include <UmeshuRuntime/umeshu_protocol.h>
#include <cassert>
#include <unistd.h>
#include <vector>

int main(int argc, char **argv) {
    @autoreleasepool {
        assert(argc == 2);
        bool mixed = getenv("UMESHU_TEST_CGL") != nullptr;
        alarm(45);
        auto host = umeshu_macos_host_new(640, 480);
        assert(host);
        auto view = (__bridge_transfer UmeshuMetalView *)umeshu_macos_host_create_view(host, 640, 480);
        assert(view && view.acceptsFirstResponder);
        assert(!umeshu_macos_host_start_socket(host, argv[1], 1280, 720, 60000));
        assert(umeshu_macos_host_send_input_checked(host, UMESHU_INPUT_KEY_DOWN, 0, 0, 0x20, 1) == -ENOTCONN);
        auto producer = [NSTask new];
        producer.executableURL = [NSURL fileURLWithPath:@"producer"];
        producer.arguments = @[[NSString stringWithUTF8String:argv[1]]];
        producer.standardInput = [NSFileHandle fileHandleWithNullDevice];
        NSError *error = nil;
        if (![producer launchAndReturnError:&error]) {
            NSLog(@"Cannot launch native macdrv producer: %@", error);
            return 1;
        }

        std::vector<uint8_t> rgba(640 * 480 * 4);
        umeshu_macos_capture_info frame{};
        auto rgb = [&](unsigned x, unsigned y) {
            const auto p = &rgba[(frame.width * y + x) * 4];
            return (p[0] << 16) | (p[1] << 8) | p[2];
        };
        for (unsigned i = 1; i <= 7; ++i) {
            auto deadline = NSProcessInfo.processInfo.systemUptime + 5;
            while (NSProcessInfo.processInfo.systemUptime < deadline) {
                int rc = umeshu_macos_host_capture_rgba(host, rgba.data(), rgba.size(), &frame);
                if (!rc && frame.frame == i) break;
                assert(!rc || rc == -ENOENT);
                [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
            }
            bool resized = mixed && i == 7;
            assert(frame.frame == i && frame.generation);
            assert(frame.width == (resized ? 633 : 640) && frame.height == (resized ? 471 : 480));
            printf("framework generation=%u frame=%u RGB=%06x %06x\n",
                   frame.generation, i, rgb(40, 80), rgb(200, 80));
            assert(rgb(40, 80) == ((i & 1) ? 0x962b33 : 0xca9599));
            assert(rgb(200, 80) == ((i & 1) && i > 1 ? 0xcca38c : 0x9a481a));
            assert(rgb(40, frame.height - 80) == 0);
            NSString *name = [NSString stringWithFormat:@"%@frame-%u.png", mixed ? @"gl-" : @"", i];
            assert(!umeshu_macos_host_capture_png(host, name.fileSystemRepresentation, &frame));
            assert(frame.frame == i);
            if (i == 7) break;
            if (i & 1) {
                assert(!umeshu_macos_host_send_input_checked(host, UMESHU_INPUT_MOUSE_DOWN, 40, 80, UMESHU_MOUSE_LEFT, 1));
                assert(!umeshu_macos_host_send_input_checked(host, UMESHU_INPUT_MOUSE_UP, 40, 80, UMESHU_MOUSE_LEFT, 0));
            } else {
                // Exercise the embedded view's physical Space key, including
                // key-up generated on focus loss on the second round.
                auto space = [](NSEventType eventType) {
                    return [NSEvent keyEventWithType:eventType location:NSZeroPoint modifierFlags:0
                        timestamp:0 windowNumber:0 context:nil characters:@" "
                        charactersIgnoringModifiers:@" " isARepeat:NO keyCode:49];
                };
                [view keyDown:space(NSEventTypeKeyDown)];
                if (i == 4) [view releaseHeldInputs];
                [view keyUp:space(NSEventTypeKeyUp)];
            }
        }
        assert(!umeshu_macos_host_send_lifecycle(host, UMESHU_LIFECYCLE_REQUEST_SHUTDOWN, 1));
        assert(umeshu_macos_host_send_input_checked(host, UMESHU_INPUT_KEY_DOWN, 0, 0, 0x20, 1) == -EAGAIN);
        [producer waitUntilExit];
        assert(!producer.terminationStatus);
        umeshu_macos_stats stats{};
        assert(umeshu_macos_host_get_stats(host, &stats) && stats.presented_frames == 7);
        printf("macdrv cross-process test passed: frames=%llu metal=%u incremental=%llu full=%llu\n",
               stats.presented_frames, stats.metal_active, stats.incremental_frames, stats.full_frames);
        umeshu_macos_host_stop_socket(host);
        umeshu_macos_host_free(host);
    }
}
