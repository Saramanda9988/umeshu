#import <UmeshuRuntime/umeshu_macos.h>
#import <CoreGraphics/CoreGraphics.h>
#import <IOSurface/IOSurface.h>
#import <QuartzCore/QuartzCore.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

static const char help[] = R"(Usage: umeshu-player [--game-dir DIR] [--exe PATH] [options]
  --runtime-dir DIR       Runtime containing wine/bin, FEX, MoltenVK and display
  --backend PATH          Default: umeshu-backend beside this executable
  --prefix-root DIR       Default: ~/Library/Application Support/Umeshu/Prefixes
  --prefix-id ID          Override the game's prefix identifier
  --arg ARG               Append one game argument, repeatable (alias: --extra-arg)
  --extra-arg ARG         Append one game argument, repeatable
  --presentation host|wine
                          Host compositor (default) or traditional Wine windows
  --automation DIR        Run managed automation controller in private directory DIR
  --record-inputs PATH    Record manual view inputs to NDJSON file
  --headless              Run without creating an AppKit window
  --title TEXT            Window title
  --icon PATH             Dock icon
  --codepage auto|932|936|950|utf8
  --upscaler off|fsr1|anime4k_fast
  --dedither              Enable adaptive de-dithering before upscaling
  --style none|crt|lcd|warm_paper
  --scaling fit|integer|stretch|fill
  --fps N                 0 or 15..120
  --damage-overlay        Highlight changing tiles
  --no-dedup              Disable frame deduplication
  --fast-forward-mode hold|toggle
                          Fast-forward button behavior (default: hold)
  --fast-forward-toggle   Alias for --fast-forward-mode toggle
  --width N --height N    Initial window size in points (960 x 600)
  --virtual-desktop WxH   Explicit guest virtual desktop in pixels
  --self-test             Run offscreen checks and print JSON
  --help, -h              Show this help
With no game argument the player opens a file chooser.
)";

struct HostScreenCaps {
    uint32_t widthPx = 0;
    uint32_t heightPx = 0;
    uint32_t refreshMhz = 0;
    uint32_t densityDpi = 0;

    bool hasSize() const { return widthPx > 0 && heightPx > 0; }
};

static HostScreenCaps hostScreenCapsFromMetrics(NSSize backingPx, NSInteger maxFps, double dpi) {
    HostScreenCaps caps{};
    if (std::isfinite(backingPx.width) && std::isfinite(backingPx.height) &&
        backingPx.width >= 1.0 && backingPx.height >= 1.0) {
        caps.widthPx = uint32_t(std::clamp<long>(std::lround(backingPx.width), 1, 16384));
        caps.heightPx = uint32_t(std::clamp<long>(std::lround(backingPx.height), 1, 16384));
    }
    if (maxFps >= 1 && maxFps <= 1000) caps.refreshMhz = uint32_t(maxFps) * 1000u;
    if (std::isfinite(dpi) && dpi >= 1.0)
        caps.densityDpi = uint32_t(std::clamp<long>(std::lround(dpi), 1, 2000));
    return caps;
}

static HostScreenCaps probeHostScreenCaps(NSScreen *screen) {
    if (!screen) return {};
    NSRect backing = [screen convertRectToBacking:screen.frame];
    double dpi = 0;
    NSValue *res = screen.deviceDescription[NSDeviceResolution];
    if ([res isKindOfClass:NSValue.class] && std::isfinite(res.sizeValue.width) && res.sizeValue.width >= 1.0)
        dpi = res.sizeValue.width;
    else if (std::isfinite(screen.backingScaleFactor) && screen.backingScaleFactor > 0)
        dpi = 72.0 * screen.backingScaleFactor;
    return hostScreenCapsFromMetrics(backing.size, screen.maximumFramesPerSecond, dpi);
}

static bool parseResolutionString(NSString *raw, uint32_t &outW, uint32_t &outH) {
    if (![raw isKindOfClass:NSString.class] || !raw.length) return false;
    NSArray<NSString *> *parts =
        [raw.lowercaseString componentsSeparatedByString:@"x"];
    if (parts.count != 2) return false;
    NSCharacterSet *nonDigits = [NSCharacterSet characterSetWithCharactersInString:@"0123456789"].invertedSet;
    uint32_t vals[2]{};
    for (NSUInteger i = 0; i < 2; ++i) {
        NSString *p = parts[i];
        if (!p.length || p.length > 5 || [p rangeOfCharacterFromSet:nonDigits].location != NSNotFound)
            return false;
        NSInteger n = p.integerValue;
        if (n < 1 || n > 16384) return false;
        vals[i] = uint32_t(n);
    }
    outW = vals[0];
    outH = vals[1];
    return true;
}

static bool envFlagMatches(id value, NSArray<NSString *> *tokens) {
    return [value isKindOfClass:NSString.class] && [tokens containsObject:[value lowercaseString]];
}

static NSArray *filters() {
    return @[ @"off", @"fsr1", @"anime4k_fast" ];
}
static NSArray *styles() {
    return @[ @"none", @"crt", @"lcd", @"warm_paper" ];
}
static NSArray *scales() {
    return @[ @"fit", @"integer", @"stretch", @"fill" ];
}
static NSArray *presentations() {
    return @[ @"host", @"wine" ];
}
static NSArray *fastForwardModes() {
    return @[ @"hold", @"toggle" ];
}
static NSDictionary *locales() {
    return @{@"932" : @"ja_jp_sjis", @"936" : @"zh_cn_gbk", @"950" : @"zh_tw_big5", @"utf8" : @"utf8"};
}

static NSMutableDictionary *parse(NSArray<NSString *> *args) {
    NSMutableDictionary *opts =
        [@{@"width" : @960,
           @"height" : @600,
           @"scaling" : @"fit",
           @"codepage" : @"auto",
           @"style" : @"none",
           @"upscaler" : @"off",
           @"fast-forward-mode" : @"hold",
           @"presentation" : @"host"} mutableCopy];
    NSMutableSet *explicitOptions = [NSMutableSet set];
    NSArray *strings = @[
        @"game-dir", @"exe", @"runtime-dir", @"backend", @"prefix-root", @"prefix-id", @"title", @"icon",
        @"codepage", @"upscaler", @"scaling", @"style", @"presentation", @"automation", @"record-inputs",
        @"virtual-desktop", @"fast-forward-mode"
    ];
    NSArray *flags = @[
        @"self-test", @"damage-overlay", @"no-dedup", @"fast-forward-toggle", @"dedither", @"headless"
    ];
    for (NSUInteger i = 1; i < args.count; ++i) {
        NSString *arg = args[i];
        if ([arg isEqual:@"--help"] || [arg isEqual:@"-h"]) return [@{@"help": @YES} mutableCopy];
        if ([arg isEqual:@"--extra-arg"] || [arg isEqual:@"--arg"]) {
            if (++i >= args.count) return nil;
            if (!opts[@"extra_args"]) opts[@"extra_args"] = [NSMutableArray array];
            [opts[@"extra_args"] addObject:args[i]];
            continue;
        }
        if (![arg hasPrefix:@"--"]) return nil;
        NSString *key = [arg substringFromIndex:2];
        [explicitOptions addObject:key];
        if ([flags containsObject:key]) {
            opts[key] = @YES;
            continue;
        }
        if (++i >= args.count || !args[i].length || [args[i] hasPrefix:@"--"]) return nil;
        NSString *v = args[i];
        if ([strings containsObject:key]) {
            opts[key] = v;
        } else if ([@[ @"width", @"height", @"fps" ] containsObject:key]) {
            if ([v rangeOfCharacterFromSet:[NSCharacterSet characterSetWithCharactersInString:@"0123456789"]
                                               .invertedSet]
                    .location != NSNotFound)
                return nil;
            NSInteger n = v.integerValue;
            if ([key isEqual:@"fps"] ? (n && (n < 15 || n > 120)) : (n < 1 || n > 16384)) return nil;
            opts[key] = @(n);
        } else return nil;
    }
    if (![filters() containsObject:opts[@"upscaler"]] || ![scales() containsObject:opts[@"scaling"]] ||
        ![styles() containsObject:opts[@"style"]] || ![presentations() containsObject:opts[@"presentation"]] ||
        ![fastForwardModes() containsObject:opts[@"fast-forward-mode"]] ||
        (![opts[@"codepage"] isEqual:@"auto"] && !locales()[opts[@"codepage"]]))
        return nil;
    if ([explicitOptions containsObject:@"fast-forward-toggle"]) {
        if ([explicitOptions containsObject:@"fast-forward-mode"] &&
            ![opts[@"fast-forward-mode"] isEqual:@"toggle"])
            return nil;
        opts[@"fast-forward-mode"] = @"toggle";
    }
    opts[@"fast-forward-toggle"] = @([opts[@"fast-forward-mode"] isEqual:@"toggle"]);
    if (opts[@"virtual-desktop"]) {
        uint32_t vw = 0, vh = 0;
        if (!parseResolutionString(opts[@"virtual-desktop"], vw, vh)) return nil;
        opts[@"virtual-desktop"] = @{@"width" : @(vw), @"height" : @(vh)};
    }
    opts[@"explicitOptions"] = explicitOptions;
    return opts;
}

static NSString *absolute(NSString *path) {
    path = path.stringByExpandingTildeInPath;
    if (!path.isAbsolutePath)
        path = [NSFileManager.defaultManager.currentDirectoryPath stringByAppendingPathComponent:path];
    return path.stringByStandardizingPath;
}

static NSString *runtimeDir(NSDictionary *opts) {
    NSString *path = opts[@"runtime-dir"] ?: NSProcessInfo.processInfo.environment[@"UMESHU_RUNTIME_DIR"];
    if (path.length) return absolute(path);
    NSBundle *bundle = NSBundle.mainBundle;
    NSString *resources = [bundle.resourcePath stringByAppendingPathComponent:@"runtime"];
    NSString *sibling =
        [bundle.executablePath.stringByDeletingLastPathComponent stringByAppendingPathComponent:@"runtime"];
    NSString *external =
        [bundle.bundlePath.stringByDeletingLastPathComponent stringByAppendingPathComponent:@"runtime"];
    for (NSString *candidate in @[ resources, sibling, external ])
        if ([NSFileManager.defaultManager
                isExecutableFileAtPath:[candidate stringByAppendingPathComponent:@"wine/bin/wine"]])
            return candidate;
    return [NSFileManager.defaultManager fileExistsAtPath:resources] ? resources : sibling;
}

static NSString *sessionDirectory() {
    char dir[] = "/tmp/umeshu-player.XXXXXX";
    return mkdtemp(dir) ? @(dir) : nil;
}

static int64_t monotonicNowMs() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

static int writeBytesAtomic(const char *path, const void *bytes, size_t length) {
    if (!path || !*path) return -EINVAL;
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path) >= int(sizeof(tmp))) return -ENAMETOOLONG;
    int fd = mkstemp(tmp);
    if (fd < 0) return -errno;
    int rc = 0;
    const auto *p = static_cast<const uint8_t *>(bytes);
    size_t left = length;
    while (left) {
        ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR) continue;
            rc = -errno;
            break;
        }
        p += n;
        left -= size_t(n);
    }
    if (close(fd) && !rc) rc = -errno;
    if (!rc && rename(tmp, path)) rc = -errno;
    if (rc) unlink(tmp);
    return rc;
}

static int writeJsonAtomic(NSString *path, id obj) {
    if (!path.length || !obj) return -EINVAL;
    NSError *error = nil;
    NSData *json = [NSJSONSerialization dataWithJSONObject:obj options:NSJSONWritingSortedKeys error:&error];
    if (!json || error) return -EINVAL;
    NSMutableData *buf = [json mutableCopy];
    const char nl = '\n';
    [buf appendBytes:&nl length:1];
    return writeBytesAtomic(path.fileSystemRepresentation, buf.bytes, buf.length);
}

static FILE *openManagedOutputFile(NSString *path) {
    if (!path.length) return nullptr;
    if (writeBytesAtomic(path.fileSystemRepresentation, "", 0)) return nullptr;
    int fd = open(path.fileSystemRepresentation, O_WRONLY | O_APPEND | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return nullptr;
    FILE *fp = fdopen(fd, "a");
    if (!fp) close(fd);
    return fp;
}

static NSString *prepareManagedDirectory(NSString *rawPath, NSString **errorOut) {
    if (!rawPath.length) {
        if (errorOut) *errorOut = @"automation directory path is empty";
        return nil;
    }
    NSString *path = absolute(rawPath);
    struct stat st {};
    if (!lstat(path.fileSystemRepresentation, &st)) {
        if (S_ISLNK(st.st_mode)) {
            if (errorOut) *errorOut = @"automation directory must not be a symlink";
            return nil;
        }
        if (!S_ISDIR(st.st_mode)) {
            if (errorOut) *errorOut = @"automation path exists and is not a directory";
            return nil;
        }
        return path;
    }
    NSError *error = nil;
    if (![NSFileManager.defaultManager createDirectoryAtPath:path
                                 withIntermediateDirectories:YES
                                                  attributes:@{NSFilePosixPermissions : @0700}
                                                       error:&error]) {
        if (errorOut) *errorOut = error.localizedDescription ?: @"failed to create automation directory";
        return nil;
    }
    if (lstat(path.fileSystemRepresentation, &st) || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
        if (errorOut) *errorOut = @"automation directory validation failed";
        return nil;
    }
    return path;
}

// Read regular files only. A FIFO in the automation directory must never
// block startup or prevent the request worker from shutting down.
static NSData *readControlFile(NSString *path, bool *absent = nullptr) {
    int fd = open(path.fileSystemRepresentation, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (absent) *absent = errno == ENOENT;
        return nil;
    }
    struct stat st{};
    NSMutableData *raw = [NSMutableData data];
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) raw = nil;
    while (raw) {
        uint8_t buf[4096];
        ssize_t n = read(fd, buf, sizeof(buf));
        if (!n) break;
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || raw.length + size_t(n) > 1024 * 1024) {
            raw = nil;
            break;
        }
        [raw appendBytes:buf length:size_t(n)];
    }
    close(fd);
    return raw;
}

static NSDictionary *readAutomationSettings(NSString *dir, NSMutableDictionary *opts, NSString **error) {
    bool absent = false;
    NSData *data = readControlFile([dir stringByAppendingPathComponent:@"settings.json"], &absent);
    if (absent) return @{};
    if (!data) {
        *error = @"settings.json must be a readable regular file of at most 1 MiB";
        return nil;
    }
    id settings = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (![settings isKindOfClass:NSDictionary.class] ||
        (settings[@"env_overrides"] && ![settings[@"env_overrides"] isKindOfClass:NSDictionary.class])) {
        *error = @"settings.json and its optional env_overrides must be JSON objects";
        return nil;
    }
    // The view and the Rust launch planner must see the same display choices.
    NSSet *specified = opts[@"explicitOptions"];
    for (NSString *key in @[@"upscaler", @"scaling"]) {
        if ([specified containsObject:key] || !settings[key]) continue;
        NSArray *supported = [key isEqual:@"upscaler"] ? filters() : scales();
        if (![supported containsObject:settings[key]]) {
            *error = [NSString stringWithFormat:@"invalid %@ in settings.json", key];
            return nil;
        }
        opts[key] = settings[key];
    }
    if (![specified containsObject:@"fast-forward-toggle"] &&
        ![specified containsObject:@"fast-forward-mode"] && settings[@"fast_forward_mode"]) {
        id mode = settings[@"fast_forward_mode"];
        if (![fastForwardModes() containsObject:mode]) {
            *error = @"invalid fast_forward_mode in settings.json";
            return nil;
        }
        opts[@"fast-forward-mode"] = mode;
        opts[@"fast-forward-toggle"] = @([mode isEqual:@"toggle"]);
    }
    NSDictionary *envOverrides = settings[@"env_overrides"];
    if (envOverrides) {
        if (![specified containsObject:@"damage-overlay"]) {
            id hudVal = envOverrides[@"UMESHU_DISPLAY_DAMAGE_OVERLAY"] ?: envOverrides[@"UMESHU_DAMAGE_OVERLAY"];
            if (envFlagMatches(hudVal, @[ @"1", @"on", @"true" ])) opts[@"damage-overlay"] = @YES;
        }
        if (![specified containsObject:@"no-dedup"]) {
            id dedupVal = envOverrides[@"UMESHU_DISPLAY_DEDUP"] ?: envOverrides[@"UMESHU_VK_DEDUP"];
            if (envFlagMatches(dedupVal, @[ @"0", @"off", @"false" ])) opts[@"no-dedup"] = @YES;
        }
    }
    return settings;
}

static NSDictionary *parseStderrError(NSData *stderrData) {
    if (!stderrData.length) return nil;
    NSString *text = [[NSString alloc] initWithData:stderrData encoding:NSUTF8StringEncoding];
    if (!text.length) return nil;
    NSArray<NSString *> *lines = [text componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet];
    for (NSInteger i = NSInteger(lines.count) - 1; i >= 0; --i) {
        NSString *trimmed = [lines[i] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
        if (!trimmed.length || ![trimmed hasPrefix:@"{"]) continue;
        NSData *lineData = [trimmed dataUsingEncoding:NSUTF8StringEncoding];
        id parsed = [NSJSONSerialization JSONObjectWithData:lineData options:0 error:nil];
        if ([parsed isKindOfClass:NSDictionary.class] && [parsed[@"error"] isKindOfClass:NSDictionary.class])
            return parsed[@"error"];
    }
    id full = [NSJSONSerialization JSONObjectWithData:stderrData options:0 error:nil];
    if ([full isKindOfClass:NSDictionary.class] && [full[@"error"] isKindOfClass:NSDictionary.class])
        return full[@"error"];
    return nil;
}

static NSDictionary *buildTerminalResult(NSDictionary *exitedEvent, NSData *stderrData,
                                         int status, BOOL stopped, NSString *spawnError,
                                         NSString *failureCode = nil) {
    NSDictionary *stderrError = parseStderrError(stderrData);
    id stderrDiag = [stderrError[@"diagnostics"] isKindOfClass:NSDictionary.class]
                        ? stderrError[@"diagnostics"]
                        : nil;
    NSString *errMessage = [stderrError[@"message"] isKindOfClass:NSString.class]
                               ? stderrError[@"message"]
                               : spawnError;
    NSString *errCode = [stderrError[@"code"] isKindOfClass:NSString.class]
                            ? stderrError[@"code"]
                            : (failureCode ?: (spawnError ? @"host.spawn.failed" : @"host.backend.failed"));
    const BOOL hasFailure = (status != 0) || (spawnError != nil);
    NSDictionary *fallbackDiag = @{
        @"schema_version" : @1,
        @"coverage" : @"partial",
        @"primary_id" : hasFailure ? @1 : [NSNull null],
        @"dropped_count" : @0,
        @"guest_failure" : @NO,
        @"producer_seen" : @NO,
        @"events" : hasFailure
            ? @[ @{
                @"id" : @1,
                @"source" : @"host",
                @"phase" : @"launch",
                @"code" : errCode,
                @"severity" : @"error",
                @"message" : errMessage ?: [NSString stringWithFormat:@"backend exited with status %d", status]
            } ]
            : @[]
    };
    if ([exitedEvent isKindOfClass:NSDictionary.class]) {
        NSMutableDictionary *result = [exitedEvent mutableCopy];
        result[@"event"] = @"exited";
        if (!result[@"exit_code"]) result[@"exit_code"] = @(status);
        if (!result[@"abnormal"]) result[@"abnormal"] = @(status != 0);
        if (!result[@"stopped"]) result[@"stopped"] = @(stopped);
        if (![result[@"diagnostics"] isKindOfClass:NSDictionary.class])
            result[@"diagnostics"] = stderrDiag ?: fallbackDiag;
        return result;
    }
    NSMutableDictionary *result = [@{
        @"event" : @"exited",
        @"exit_code" : @(status),
        @"abnormal" : @(hasFailure),
        @"stopped" : @(stopped),
        @"diagnostics" : stderrDiag ?: fallbackDiag,
    } mutableCopy];
    if (errMessage.length) result[@"error"] = errMessage;
    return result;
}

static bool isJsonNumber(id v) {
    return [v isKindOfClass:NSNumber.class] &&
           CFGetTypeID((__bridge CFTypeRef)v) != CFBooleanGetTypeID();
}

static bool extractInt(NSDictionary *dict, NSString *key, int64_t minVal, int64_t maxVal, int64_t &out) {
    id v = dict[key];
    if (!isJsonNumber(v)) return false;
    double d = [v doubleValue];
    if (!std::isfinite(d) || std::floor(d) != d || d < double(minVal) || d > double(maxVal)) return false;
    out = int64_t(d);
    return true;
}

static bool extractButton(NSDictionary *dict, uint32_t &out) {
    id v = dict[@"button"];
    if (!v || v == [NSNull null]) {
        out = UMESHU_MOUSE_LEFT;
        return true;
    }
    if ([v isKindOfClass:NSString.class]) {
        if ([v isEqual:@"left"]) { out = UMESHU_MOUSE_LEFT; return true; }
        if ([v isEqual:@"right"]) { out = UMESHU_MOUSE_RIGHT; return true; }
        if ([v isEqual:@"middle"]) { out = UMESHU_MOUSE_MIDDLE; return true; }
        return false;
    }
    int64_t num = 0;
    if (!extractInt(dict, @"button", UMESHU_MOUSE_LEFT, UMESHU_MOUSE_MIDDLE, num)) return false;
    out = uint32_t(num);
    return true;
}

static NSString *buttonName(uint32_t code) {
    switch (code) {
    case UMESHU_MOUSE_RIGHT: return @"right";
    case UMESHU_MOUSE_MIDDLE: return @"middle";
    default: return @"left";
    }
}

static NSDictionary *formatInputRecord(int64_t atMs, uint8_t kind, int32_t x, int32_t y,
                                       uint32_t code, int32_t value) {
    switch (kind) {
    case UMESHU_INPUT_POINTER_MOVE:
        return @{@"at_ms" : @(atMs), @"cmd" : @"move", @"x" : @(x), @"y" : @(y)};
    case UMESHU_INPUT_MOUSE_DOWN:
        return @{@"at_ms" : @(atMs), @"cmd" : @"mouse_down", @"x" : @(x), @"y" : @(y),
                 @"button" : buttonName(code)};
    case UMESHU_INPUT_MOUSE_UP:
        return @{@"at_ms" : @(atMs), @"cmd" : @"mouse_up", @"x" : @(x), @"y" : @(y),
                 @"button" : buttonName(code)};
    case UMESHU_INPUT_MOUSE_WHEEL:
        return @{@"at_ms" : @(atMs), @"cmd" : @"wheel", @"x" : @(x), @"y" : @(y), @"delta" : @(value)};
    case UMESHU_INPUT_KEY_DOWN:
        return @{@"at_ms" : @(atMs), @"cmd" : @"key_down", @"code" : @(code)};
    case UMESHU_INPUT_KEY_UP:
        return @{@"at_ms" : @(atMs), @"cmd" : @"key_up", @"code" : @(code)};
    case UMESHU_INPUT_UNICODE_CHAR: {
        uint32_t scalar = code;
        NSString *text = [[NSString alloc] initWithBytes:&scalar
                                                  length:sizeof(scalar)
                                                encoding:NSUTF32LittleEndianStringEncoding];
        if (!text.length) return nil;
        return @{@"at_ms" : @(atMs), @"cmd" : @"text", @"text" : text};
    }
    default:
        return nil;
    }
}

static bool shouldRunHeadless(NSDictionary *opts) {
    if ([opts[@"headless"] boolValue]) return true;
    if (!opts[@"automation"]) return false;
    // Unattended control uses the same compositor on an offscreen layer.
    // A live view is only needed to record a user's manual inputs.
    if (!opts[@"record-inputs"]) return true;
    CFDictionaryRef session = CGSessionCopyCurrentDictionary();
    if (!session) return true;
    CFRelease(session);
    return false;
}

static BOOL resolveGameOptions(NSMutableDictionary *opts, BOOL allowChooser, int *outStatus) {
    NSString *game = opts[@"game-dir"], *exe = opts[@"exe"];
    if (!game && !exe) {
        if (!allowChooser) {
            fprintf(stderr, "--game-dir or --exe is required in automation/headless mode\n");
            if (outStatus) *outStatus = 2;
            return NO;
        }
        NSOpenPanel *panel = NSOpenPanel.openPanel;
        panel.canChooseDirectories = YES;
        panel.prompt = @"Play";
        panel.message = @"Choose a game folder or Windows executable";
        if ([panel runModal] != NSModalResponseOK) return NO;
        if (panel.URL.hasDirectoryPath) game = panel.URL.path;
        else exe = panel.URL.path;
    }
    game = game ? absolute(game) : absolute(exe).stringByDeletingLastPathComponent;
    if (exe) {
        NSString *full = (!opts[@"game-dir"] || exe.isAbsolutePath)
                             ? absolute(exe)
                             : absolute([game stringByAppendingPathComponent:exe]);
        NSString *base = [game stringByAppendingString:@"/"];
        if (![full hasPrefix:base] || full.length <= base.length) {
            fprintf(stderr, "--exe must be within --game-dir\n");
            if (outStatus) *outStatus = 2;
            return NO;
        }
        opts[@"exe"] = [full substringFromIndex:base.length];
    }
    opts[@"game-dir"] = game;
    return YES;
}

struct DisplaySettings {
    uint32_t mode = 0, style = UMESHU_DISPLAY_STYLE_NONE;
    BOOL hud = NO, dedup = YES, dedither = NO;

    bool apply(UmeshuMacHost *host) const {
        if (!host) return true;
        // Try every setter even during rollback if one redraw fails.
        bool ok = true;
        auto check = [&](int32_t result, const char *setting) {
            if (!result) {
                fprintf(stderr, "display: failed to apply %s\n", setting);
                ok = false;
            }
        };
        check(umeshu_macos_host_set_upscaler_mode(host, mode), "upscaler");
        check(umeshu_macos_host_set_damage_overlay(host, hud), "damage overlay");
        check(umeshu_macos_host_set_dedup_enabled(host, dedup), "frame deduplication");
        check(umeshu_macos_host_set_dedither_enabled(host, dedither), "de-dithering");
        check(umeshu_macos_host_set_display_style(host, style), "style");
        return ok;
    }
};

// GUI state belongs to the main thread. Only a backend acknowledgement may
// change the selected limit after the plan has supplied its initial value.
struct LiveFrameRate {
    bool supported = false;
    bool pending = false;
    NSInteger selected = 0;

    static bool valid(NSInteger value) { return value == 0 || (value >= 15 && value <= 120); }

    bool observe(NSDictionary *event) {
        int64_t fps;
        if ([event[@"event"] isEqual:@"preparing"]) {
            NSDictionary *controls = event[@"live_controls"];
            supported = [controls isKindOfClass:NSDictionary.class] &&
                        controls[@"supports_live_fps"] == (__bridge id)kCFBooleanTrue;
            selected = supported && extractInt(controls, @"initial_target_fps", 0, 120, fps) && valid(fps)
                ? fps : 0;
            pending = false;
        } else if (pending) {
            pending = false;
            if (![event[@"event"] isEqual:@"fps_updated"] ||
                !extractInt(event, @"fps", 0, 120, fps) || !valid(fps))
                return false;
            selected = fps;
        }
        return true;
    }
};

// Shared session controller for both GUI and headless/automation execution.
struct PlayerSession {
    NSMutableDictionary *options = nil;
    UmeshuMacHost *host = nullptr;
    NSString *sessionDir = nil;
    NSString *configPath = nil;
    NSString *socketPath = nil;
    NSString *automationDir = nil;
    NSString *settingsPath = nil;
    NSString *presentation = @"host";
    CALayer *offscreenLayer = nil;
    HostScreenCaps hostScreen{};
    uint32_t desktopWidth = 1920, desktopHeight = 1080, maxRefreshMhz = 60000;
    DisplaySettings display;
    NSUInteger scale = 0;

    NSPipe *controlPipe = nil;
    NSPipe *stdoutPipe = nil;
    NSPipe *stderrPipe = nil;
    NSTask *task = nil;

    std::mutex stopMutex;
    bool stopRequested = false;
    uint32_t epoch = 0;

    std::mutex eventsMutex;
    FILE *eventsFile = nullptr;

    std::mutex inputsMutex;
    FILE *inputsFile = nullptr;
    int64_t recordStartMs = 0;

    std::mutex stateMutex;
    // Matched by host PID and wineserver process sequence. A destroyed
    // window alone does not prove that its process has exited.
    uint32_t gamePid = 0;
    uint64_t gameSequence = 0;
    bool gameExitedNormally = false;
    std::condition_variable gameExitCv;
    NSNumber *audioSamples = nil;
    NSNumber *audioUnderruns = nil;
    std::atomic<bool> wineFallback{false};
    void (^hideHostWindow)(void) = nil;
    void (^liveEvent)(NSDictionary *) = nil;
    NSDictionary *exitedEvent = nil;
    std::string stderrBytes;
    bool running = false;
    bool finished = false;
    int exitStatus = 0;
    std::condition_variable doneCv;

    std::mutex autoMutex;
    std::condition_variable autoCv;
    bool autoStop = false;
    std::thread autoThread;
    std::thread waitThread;

    static void inputRecorderCallback(void *ctx, uint8_t kind, int32_t x, int32_t y,
                                      uint32_t code, int32_t value) {
        static_cast<PlayerSession *>(ctx)->recordManualInput(kind, x, y, code, value);
    }

    void recordManualInput(uint8_t kind, int32_t x, int32_t y, uint32_t code, int32_t value) {
        std::lock_guard lock(inputsMutex);
        if (!inputsFile) return;
        @autoreleasepool {
            int64_t atMs = std::max<int64_t>(0, monotonicNowMs() - recordStartMs);
            NSDictionary *rec = formatInputRecord(atMs, kind, x, y, code, value);
            if (!rec) return;
            NSData *json = [NSJSONSerialization dataWithJSONObject:rec
                                                           options:NSJSONWritingSortedKeys
                                                             error:nil];
            if (!json) return;
            fwrite(json.bytes, 1, json.length, inputsFile);
            fputc('\n', inputsFile);
            fflush(inputsFile);
        }
    }

    void writeFailureResultIfAutomated(int code, NSString *message, NSString *failureCode = nil) {
        if (!automationDir.length) return;
        NSDictionary *result = buildTerminalResult(nil, nil, code, NO, message, failureCode);
        NSString *resultPath = [automationDir stringByAppendingPathComponent:@"result.json"];
        int rc = writeJsonAtomic(resultPath, result);
        if (rc) fprintf(stderr, "automation result.json: %s\n", strerror(-rc));
    }

    bool setup(NSMutableDictionary *opts, bool headless, HostScreenCaps screenCaps, int &outStatus) {
        options = opts;
        presentation = opts[@"presentation"] ?: @"host";
        // Headless and automation runs keep deterministic screen caps so results
        // never depend on the attached monitor; interactive GUI uses its NSScreen.
        hostScreen = (headless || opts[@"automation"]) ? HostScreenCaps{} : screenCaps;
        NSDictionary *automationSettings = nil;
        if (opts[@"automation"]) {
            NSString *err = nil;
            automationDir = prepareManagedDirectory(opts[@"automation"], &err);
            if (!automationDir) {
                fprintf(stderr, "automation: %s\n", (err ?: @"invalid directory").UTF8String);
                outStatus = 2;
                return false;
            }
            unlink([automationDir stringByAppendingPathComponent:@"result.json"].fileSystemRepresentation);
            unlink([automationDir stringByAppendingPathComponent:@".request.claimed"].fileSystemRepresentation);
            automationSettings = readAutomationSettings(automationDir, opts, &err);
            id desktop = automationSettings[@"virtual_desktop"];
            int64_t fileDesktopW = 0, fileDesktopH = 0;
            if (desktop && desktop != NSNull.null) {
                if (![desktop isKindOfClass:NSDictionary.class] ||
                    !extractInt(desktop, @"width", 1, 16384, fileDesktopW) ||
                    !extractInt(desktop, @"height", 1, 16384, fileDesktopH))
                    err = @"virtual_desktop requires width and height in the range 1..16384";
                else if (![opts[@"explicitOptions"] containsObject:@"virtual-desktop"])
                    opts[@"virtual-desktop"] = @{@"width" : @(fileDesktopW), @"height" : @(fileDesktopH)};
            }
            if (!automationSettings || err) {
                fprintf(stderr, "automation settings: %s\n", err.UTF8String);
                writeFailureResultIfAutomated(2, err, @"host.settings.invalid");
                outStatus = 2;
                return false;
            }
            eventsFile = openManagedOutputFile([automationDir stringByAppendingPathComponent:@"events.ndjson"]);
            if (!eventsFile) {
                fprintf(stderr, "automation: failed to open events.ndjson\n");
                outStatus = 1;
                return false;
            }
        }
        if (!resolveGameOptions(opts, !headless && !automationDir.length, &outStatus)) {
            if (outStatus) writeFailureResultIfAutomated(outStatus, @"invalid game or executable path");
            return false;
        }
        uint32_t explicitVirtualW = 0, explicitVirtualH = 0;
        if (NSDictionary *vd = opts[@"virtual-desktop"]) {
            explicitVirtualW = [vd[@"width"] unsignedIntValue];
            explicitVirtualH = [vd[@"height"] unsignedIntValue];
        }
        if (umeshu_macos_resolve_display_plan(hostScreen.widthPx, hostScreen.heightPx, hostScreen.refreshMhz,
                                              explicitVirtualW, explicitVirtualH,
                                              &desktopWidth, &desktopHeight, &maxRefreshMhz) != 0) {
            NSString *msg = @"failed to resolve virtual display plan";
            fprintf(stderr, "display: %s\n", msg.UTF8String);
            writeFailureResultIfAutomated(2, msg, @"host.settings.invalid");
            outStatus = 2;
            return false;
        }
        NSString *recordPath = opts[@"record-inputs"] ? absolute(opts[@"record-inputs"]) : nil;
        if (recordPath.length) {
            recordStartMs = monotonicNowMs();
            inputsFile = openManagedOutputFile(recordPath);
            if (!inputsFile) {
                fprintf(stderr, "record-inputs: failed to open %s\n", recordPath.UTF8String);
                writeFailureResultIfAutomated(1, @"failed to open requested input recording");
                outStatus = 1;
                return false;
            }
        }
        sessionDir = sessionDirectory();
        if (!sessionDir) {
            fprintf(stderr, "session directory: %s\n", strerror(errno));
            writeFailureResultIfAutomated(1, @"failed to create session directory");
            outStatus = 1;
            return false;
        }
        configPath = [sessionDir stringByAppendingPathComponent:@"display.conf"];
        uint32_t windowW = [opts[@"width"] unsignedIntValue], windowH = [opts[@"height"] unsignedIntValue];
        display.mode = uint32_t([filters() indexOfObject:opts[@"upscaler"]]);
        display.style = uint32_t([styles() indexOfObject:opts[@"style"]]);
        display.dedither = [opts[@"dedither"] boolValue];
        display.hud = [opts[@"damage-overlay"] boolValue];
        display.dedup = ![opts[@"no-dedup"] boolValue];
        scale = [scales() indexOfObject:opts[@"scaling"]];

        if ([presentation isEqual:@"host"]) {
            socketPath = [sessionDir stringByAppendingPathComponent:@"host.sock"];
            // Placeholder game frame size (matches Android GameSession); the producer
            // drives real content pixels via WINDOW_GEOMETRY / FRAME_PRESENT.
            host = umeshu_macos_host_new(640, 480);
            if (!host) {
                fprintf(stderr, "host: failed to allocate compositor\n");
                writeFailureResultIfAutomated(1, @"failed to allocate host compositor");
                outStatus = 1;
                return false;
            }
            int rc = umeshu_macos_host_start_socket(host, socketPath.fileSystemRepresentation,
                                                    desktopWidth, desktopHeight, maxRefreshMhz);
            if (rc) {
                NSString *msg = [NSString stringWithFormat:@"host socket: %s", strerror(-rc)];
                fprintf(stderr, "%s\n", msg.UTF8String);
                writeFailureResultIfAutomated(1, msg);
                outStatus = 1;
                return false;
            }
            if (!display.apply(host) || !umeshu_macos_host_set_scaling_mode(host, uint32_t(scale), nullptr)) {
                fprintf(stderr, "display: failed to initialize host settings\n");
                writeFailureResultIfAutomated(1, @"failed to initialize host display settings");
                outStatus = 1;
                return false;
            }
            if (inputsFile) {
                umeshu_macos_host_set_input_callback(host, &PlayerSession::inputRecorderCallback, this);
            }
            if (headless) {
                offscreenLayer = [CALayer layer];
                umeshu_macos_host_attach_layer(host, (__bridge void *)offscreenLayer);
                umeshu_macos_host_set_view_size(host, windowW, windowH, 1.0, nullptr);
            }
        }
        int cfgRc = umeshu_macos_write_display_config_ex(configPath.fileSystemRepresentation, display.mode,
                                                         display.dedup, display.hud, display.dedither,
                                                         display.style);
        if (cfgRc) {
            NSString *msg = [NSString stringWithFormat:@"display.conf: %s", strerror(-cfgRc)];
            fprintf(stderr, "%s\n", msg.UTF8String);
            writeFailureResultIfAutomated(1, msg);
            outStatus = 1;
            return false;
        }
        if (automationDir) {
            // Keep potentially private settings out of process listings. The
            // backend reads a snapshot in our private per-session directory.
            settingsPath = [sessionDir stringByAppendingPathComponent:@"settings.json"];
            if (writeJsonAtomic(settingsPath, launchSettings(automationSettings))) {
                NSString *message = @"failed to save session settings";
                fprintf(stderr, "automation: %s\n", message.UTF8String);
                writeFailureResultIfAutomated(1, message, @"host.settings.write_failed");
                outStatus = 1;
                return false;
            }
        }
        return true;
    }

    bool requestFrameRate(LiveFrameRate &state, NSInteger fps) {
        std::lock_guard lock(stopMutex);
        if (!state.supported || state.pending || !LiveFrameRate::valid(fps) || stopRequested || !controlPipe)
            return false;
        NSString *line = [NSString stringWithFormat:@"{\"cmd\":\"set_fps\",\"fps\":%ld}\n", (long)fps];
        NSError *error = nil;
        if (![controlPipe.fileHandleForWriting writeData:[line dataUsingEncoding:NSUTF8StringEncoding]
                                                  error:&error]) {
            fprintf(stderr, "backend set_fps: %s\n", error.localizedDescription.UTF8String);
            return false;
        }
        state.pending = true;
        return true;
    }

    void requestStop() {
        std::lock_guard lock(stopMutex);
        if (host) {
            umeshu_macos_host_release_held_inputs(host);
            umeshu_macos_host_send_lifecycle(host, UMESHU_LIFECYCLE_REQUEST_SHUTDOWN, ++epoch);
        }
        if (stopRequested) return;
        stopRequested = true;
        if (controlPipe) {
            NSError *error = nil;
            NSData *stop = [@"{\"cmd\":\"stop\"}\n" dataUsingEncoding:NSUTF8StringEncoding];
            if (![controlPipe.fileHandleForWriting writeData:stop error:&error])
                fprintf(stderr, "backend stop: %s\n", error.localizedDescription.UTF8String);
        }
    }

    void handleStdoutLine(const std::string &line) {
        if (line.empty()) return;
        // Make each observation available to stats before publishing its event.
        @autoreleasepool {
            NSData *data = [NSData dataWithBytes:line.data() length:line.size()];
            id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
            if ([obj isKindOfClass:NSDictionary.class]) {
                if (liveEvent && ([obj[@"event"] isEqual:@"preparing"] ||
                                  [obj[@"event"] isEqual:@"fps_updated"] ||
                                  [obj[@"event"] isEqual:@"control_error"])) {
                    auto callback = liveEvent;
                    dispatch_async(dispatch_get_main_queue(), ^{ callback(obj); });
                }
                if ([obj[@"event"] isEqual:@"preparing"] && host && [obj[@"presentation"] isEqual:@"wine"]) {
                    wineFallback = true;
                    if (hideHostWindow) dispatch_async(dispatch_get_main_queue(), hideHostWindow);
                } else if ([obj[@"event"] isEqual:@"diagnostic"] &&
                           [obj[@"diagnostic"] isKindOfClass:NSDictionary.class]) {
                    NSDictionary *diag = obj[@"diagnostic"];
                    int64_t pid, sequence, status;
                    if ([diag[@"source"] isEqual:@"wineserver"] && [diag[@"evidence"] isEqual:@"producer"] &&
                        [diag[@"process_role"] isEqual:@"game"] &&
                        extractInt(diag, @"pid", 1, INT_MAX, pid) &&
                        extractInt(diag, @"process_sequence", 1, INT64_MAX, sequence)) {
                        std::lock_guard lock(stateMutex);
                        if ([diag[@"code"] isEqual:@"process_started"]) {
                            gamePid = uint32_t(pid);
                            gameSequence = uint64_t(sequence);
                            gameExitedNormally = false;
                        } else if ([diag[@"code"] isEqual:@"process_exited"] &&
                                   gamePid == uint32_t(pid) && gameSequence == uint64_t(sequence) &&
                                   extractInt(diag, @"exit_code", 0, 0, status)) {
                            gameExitedNormally = true;
                            gameExitCv.notify_all();
                        }
                    }
                } else if ([obj[@"event"] isEqual:@"audio_metrics"]) {
                    int64_t count;
                    if (extractInt(obj, @"audio_samples", 0, 9007199254740991LL, count)) {
                        std::lock_guard lock(stateMutex);
                        audioSamples = @(count);
                        audioUnderruns = extractInt(obj, @"audio_underruns", 0, 9007199254740991LL, count)
                            ? @(count) : nil;
                    }
                } else if ([obj[@"event"] isEqual:@"exited"]) {
                    std::lock_guard lock(stateMutex);
                    exitedEvent = obj;
                }
            }
        }
        {
            std::lock_guard lock(eventsMutex);
            if (eventsFile) {
                fwrite(line.data(), 1, line.size(), eventsFile);
                fputc('\n', eventsFile);
                fflush(eventsFile);
            }
        }
        fwrite(line.data(), 1, line.size(), stdout);
        fputc('\n', stdout);
        fflush(stdout);
    }

    NSDictionary *executeAutomationCommand(NSDictionary *req) {
        id reqId = req[@"id"] ?: [NSNull null];
        auto fail = [&](NSString *msg) {
            return @{@"id" : reqId, @"ok" : @NO, @"error" : msg};
        };
        NSString *cmd = [req[@"cmd"] isKindOfClass:NSString.class] ? req[@"cmd"] : nil;
        if (!cmd.length) return fail(@"missing cmd");

        if ([cmd isEqual:@"stop"]) {
            requestStop();
            return @{@"id" : reqId, @"ok" : @YES};
        }

        if ([cmd isEqual:@"stats"]) {
            umeshu_macos_stats s{};
            uint32_t gen = 0;
            if (host) {
                umeshu_macos_host_get_stats(host, &s);
                gen = umeshu_macos_host_get_generation(host);
            }
            NSMutableDictionary *stats = [@{
                @"id" : reqId,
                @"ok" : @YES,
                @"presentation" : wineFallback ? @"wine" : presentation,
                @"generation" : @(gen),
                @"presented_frames" : @(s.presented_frames),
                @"deduplicated_frames" : @(s.deduplicated_frames),
                @"incremental_frames" : @(s.incremental_frames),
                @"full_frames" : @(s.full_frames),
                @"content_width" : @(s.content_width),
                @"content_height" : @(s.content_height),
                @"last_dirty_tiles" : @(s.last_dirty_tiles),
                @"last_total_tiles" : @(s.last_total_tiles),
                @"metal_active" : @(s.metal_active),
            } mutableCopy];
            std::lock_guard lock(stateMutex);
            if (audioSamples) stats[@"audio_samples"] = audioSamples;
            if (audioUnderruns) stats[@"audio_underruns"] = audioUnderruns;
            return stats;
        }

        if (!host || wineFallback)
            return @{@"id" : reqId, @"ok" : @NO, @"blocked" : @YES,
                     @"error" : @"host presentation is disabled for native Wine windows"};

        if ([cmd isEqual:@"capture"]) {
            NSString *pngPath = [automationDir stringByAppendingPathComponent:@"frame.png"];
            umeshu_macos_capture_info info{};
            int32_t rc = umeshu_macos_host_capture_png(host, pngPath.fileSystemRepresentation, &info);
            if (rc == -ENOENT) return fail(@"no frame presented");
            if (rc < 0) return fail([NSString stringWithFormat:@"capture failed: %s", strerror(-rc)]);
            return @{
                @"id" : reqId,
                @"ok" : @YES,
                @"path" : pngPath,
                @"source" : @"macos_compositor",
                @"frame" : @(info.frame),
                @"width" : @(info.width),
                @"height" : @(info.height),
                @"generation" : @(info.generation),
            };
        }

        auto inputError = [&](int32_t rc) -> NSString * {
            if (rc == -ENOTCONN) return @"no eligible game window for input";
            if (rc == -EAGAIN) return @"game session is not in the foreground";
            if (rc < 0) return [NSString stringWithFormat:@"send_input failed: %s", strerror(-rc)];
            return nil;
        };

        auto sendInput = [&](uint8_t kind, int32_t x, int32_t y, uint32_t code, int32_t value) -> NSString * {
            return inputError(umeshu_macos_host_send_input_checked(host, kind, x, y, code, value));
        };

        auto press = [&](uint8_t down, uint8_t up, int32_t x, int32_t y, uint32_t code,
                         int64_t holdMs) -> NSDictionary * {
            uint32_t pid = 0;
            std::unique_lock lock(stateMutex);
            int32_t rc = umeshu_macos_host_send_input_for_process(host, down, x, y, code, 0, &pid);
            if (rc < 0) return fail(inputError(rc));
            uint64_t sequence = gamePid == pid && !gameExitedNormally ? gameSequence : 0;
            lock.unlock();
            if (holdMs > 0) {
                std::unique_lock hold(autoMutex);
                autoCv.wait_for(hold, std::chrono::milliseconds(holdMs), [&] { return autoStop; });
            }
            rc = umeshu_macos_host_send_input_for_process(host, up, x, y, code, 0, &pid);
            if (rc == 0) return @{@"id" : reqId, @"ok" : @YES};
            // For example, a game can exit on WM_KEYDOWN before the caller
            // releases Escape. Allow the diagnostic stream to catch up.
            if (sequence && (rc == -ENOTCONN || rc == -EPIPE || rc == -ECONNRESET)) {
                lock.lock();
                if (gameExitCv.wait_for(lock, std::chrono::milliseconds(250), [&] {
                        return gamePid == pid && gameSequence == sequence && gameExitedNormally;
                    })) return @{@"id" : reqId, @"ok" : @YES, @"release_after_exit" : @YES};
            }
            return fail(inputError(rc));
        };

        if ([cmd isEqual:@"move"] || [cmd isEqual:@"mouse_down"] || [cmd isEqual:@"mouse_up"] ||
            [cmd isEqual:@"click"] || [cmd isEqual:@"wheel"]) {
            int64_t x = 0, y = 0;
            if (!extractInt(req, @"x", INT32_MIN, INT32_MAX, x) ||
                !extractInt(req, @"y", INT32_MIN, INT32_MAX, y))
                return fail(@"x and y integers are required");
            if ([cmd isEqual:@"move"]) {
                if (NSString *err = sendInput(UMESHU_INPUT_POINTER_MOVE, int32_t(x), int32_t(y), 0, 0))
                    return fail(err);
                return @{@"id" : reqId, @"ok" : @YES};
            }
            if ([cmd isEqual:@"wheel"]) {
                int64_t delta = 0;
                if (!extractInt(req, @"delta", INT32_MIN, INT32_MAX, delta) &&
                    !extractInt(req, @"value", INT32_MIN, INT32_MAX, delta))
                    return fail(@"delta integer is required");
                if (NSString *err = sendInput(UMESHU_INPUT_MOUSE_WHEEL, int32_t(x), int32_t(y), 0, int32_t(delta)))
                    return fail(err);
                return @{@"id" : reqId, @"ok" : @YES};
            }
            uint32_t btn = UMESHU_MOUSE_LEFT;
            if (!extractButton(req, btn)) return fail(@"invalid button");
            if ([cmd isEqual:@"mouse_down"]) {
                if (NSString *err = sendInput(UMESHU_INPUT_MOUSE_DOWN, int32_t(x), int32_t(y), btn, 0))
                    return fail(err);
                return @{@"id" : reqId, @"ok" : @YES};
            }
            if ([cmd isEqual:@"mouse_up"]) {
                if (NSString *err = sendInput(UMESHU_INPUT_MOUSE_UP, int32_t(x), int32_t(y), btn, 0))
                    return fail(err);
                return @{@"id" : reqId, @"ok" : @YES};
            }
            // click
            int64_t holdMs = 20;
            if (req[@"hold_ms"] && req[@"hold_ms"] != [NSNull null] &&
                !extractInt(req, @"hold_ms", 0, 5000, holdMs))
                return fail(@"invalid hold_ms");
            if (NSString *err = sendInput(UMESHU_INPUT_POINTER_MOVE, int32_t(x), int32_t(y), 0, 0))
                return fail(err);
            return press(UMESHU_INPUT_MOUSE_DOWN, UMESHU_INPUT_MOUSE_UP, int32_t(x), int32_t(y), btn, holdMs);
        }

        if ([cmd isEqual:@"key_down"] || [cmd isEqual:@"key_up"] || [cmd isEqual:@"key"]) {
            int64_t code = 0;
            if (!extractInt(req, @"code", 1, 255, code)) return fail(@"code must be Windows VK 1..255");
            if ([cmd isEqual:@"key_down"]) {
                if (NSString *err = sendInput(UMESHU_INPUT_KEY_DOWN, 0, 0, uint32_t(code), 0))
                    return fail(err);
                return @{@"id" : reqId, @"ok" : @YES};
            }
            if ([cmd isEqual:@"key_up"]) {
                if (NSString *err = sendInput(UMESHU_INPUT_KEY_UP, 0, 0, uint32_t(code), 0))
                    return fail(err);
                return @{@"id" : reqId, @"ok" : @YES};
            }
            int64_t holdMs = 20;
            if (req[@"hold_ms"] && req[@"hold_ms"] != [NSNull null] &&
                !extractInt(req, @"hold_ms", 0, 5000, holdMs))
                return fail(@"invalid hold_ms");
            return press(UMESHU_INPUT_KEY_DOWN, UMESHU_INPUT_KEY_UP, 0, 0, uint32_t(code), holdMs);
        }

        if ([cmd isEqual:@"text"]) {
            NSString *text = [req[@"text"] isKindOfClass:NSString.class] ? req[@"text"] : nil;
            if (!text) return fail(@"text string is required");
            NSData *utf32 = [text dataUsingEncoding:NSUTF32LittleEndianStringEncoding];
            if (!utf32 || (utf32.length % 4) != 0) return fail(@"invalid UTF text");
            const auto *scalars = static_cast<const uint32_t *>(utf32.bytes);
            const size_t count = utf32.length / 4;
            for (size_t i = 0; i < count; ++i) {
                uint32_t cp = scalars[i];
                if (cp < 1 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                    return fail(@"invalid Unicode scalar in text");
                if (NSString *err = sendInput(UMESHU_INPUT_UNICODE_CHAR, 0, 0, cp, 0))
                    return fail(err);
            }
            return @{@"id" : reqId, @"ok" : @YES};
        }

        return fail([NSString stringWithFormat:@"unknown command: %@", cmd]);
    }

    void pollAutomationOnce() {
        NSString *reqPath = [automationDir stringByAppendingPathComponent:@"request.json"];
        NSString *claimedPath = [automationDir stringByAppendingPathComponent:@".request.claimed"];
        NSString *respPath = [automationDir stringByAppendingPathComponent:@"response.json"];
        if (rename(reqPath.fileSystemRepresentation, claimedPath.fileSystemRepresentation) != 0) return;

        NSData *raw = readControlFile(claimedPath);
        // Remove request before executing and atomically writing response.json.
        unlink(claimedPath.fileSystemRepresentation);

        NSDictionary *response = nil;
        if (!raw) {
            response = @{@"id" : [NSNull null], @"ok" : @NO, @"error" : @"failed to read request.json"};
        } else {
            NSError *parseErr = nil;
            id parsed = [NSJSONSerialization JSONObjectWithData:raw options:0 error:&parseErr];
            if (![parsed isKindOfClass:NSDictionary.class]) {
                response = @{
                    @"id" : [NSNull null],
                    @"ok" : @NO,
                    @"error" : parseErr.localizedDescription ?: @"request must be a JSON object"
                };
            } else {
                response = executeAutomationCommand(parsed);
            }
        }
        int rc = writeJsonAtomic(respPath, response);
        if (rc) fprintf(stderr, "automation response.json: %s\n", strerror(-rc));
    }

    void startAutomationPoller() {
        if (!automationDir.length) return;
        autoStop = false;
        autoThread = std::thread([this] {
            for (;;) {
                @autoreleasepool {
                    pollAutomationOnce();
                }
                std::unique_lock lock(autoMutex);
                if (autoCv.wait_for(lock, std::chrono::milliseconds(10), [this] { return autoStop; })) break;
            }
        });
    }

    void stopAutomationPoller() {
        {
            std::lock_guard lock(autoMutex);
            autoStop = true;
        }
        autoCv.notify_all();
        if (autoThread.joinable()) autoThread.join();
    }

    NSDictionary *hostEnvironment() const {
        NSMutableDictionary *env = [@{
            @"UMESHU_MACOS_PRESENT" : presentation,
            @"UMESHU_DISPLAY_CONFIG_FILE" : configPath,
        } mutableCopy];
        if ([presentation isEqual:@"host"] && socketPath.length)
            env[@"UMESHU_HOST_SOCKET"] = socketPath;
        return env;
    }

    NSDictionary *launchSettings(NSDictionary *automationSettings) const {
        NSMutableDictionary *settings = [automationSettings mutableCopy] ?: [NSMutableDictionary dictionary];
        NSMutableDictionary *overrides = [settings[@"env_overrides"] mutableCopy] ?: [NSMutableDictionary dictionary];
        // Only the player and backend own the session and its storage. Game
        // environment overrides go to the planner, never to the supervisor.
        [overrides removeObjectsForKeys:@[
            @"UMESHU_HOST_SOCKET", @"UMESHU_DIAGNOSTIC_SOCKET", @"UMESHU_RUNTIME_DIR",
            @"WINEPREFIX", @"WINELOADER", @"WINESERVER", @"HOME", @"TMPDIR", @"TMP", @"TEMP"
        ]];
        [overrides addEntriesFromDictionary:hostEnvironment()];
        settings[@"env_overrides"] = overrides;
        settings[@"upscaler"] = options[@"upscaler"];
        settings[@"scaling"] = options[@"scaling"];
        settings[@"fast_forward_mode"] = [options[@"fast-forward-toggle"] boolValue] ? @"toggle" : @"hold";
        if (options[@"virtual-desktop"]) settings[@"virtual_desktop"] = options[@"virtual-desktop"];
        if (options[@"prefix-id"]) settings[@"prefix_id"] = options[@"prefix-id"];
        if (options[@"extra_args"]) settings[@"extra_args"] = options[@"extra_args"];
        if (options[@"exe"]) settings[@"executable"] = options[@"exe"];
        if ([options[@"explicitOptions"] containsObject:@"codepage"])
            settings[@"text_locale"] = locales()[options[@"codepage"]];
        if (options[@"fps"]) settings[@"frame_rate_cap"] = options[@"fps"];
        return settings;
    }

    static NSArray<NSString *> *buildBackendArguments(NSString *gameDir, NSString *runtime, NSString *prefix,
                                                      BOOL useSettingsFile, NSString *settingsArg,
                                                      HostScreenCaps caps) {
        NSMutableArray<NSString *> *args = [@[
            @"launch", @"--game-dir", gameDir, @"--runtime-dir", runtime, @"--prefix-root", prefix,
            (useSettingsFile ? @"--settings-file" : @"--settings-json"), settingsArg, @"--diagnostic-events"
        ] mutableCopy];
        if (caps.hasSize()) {
            [args addObjectsFromArray:@[
                @"--display-width", [NSString stringWithFormat:@"%u", caps.widthPx],
                @"--display-height", [NSString stringWithFormat:@"%u", caps.heightPx]
            ]];
        }
        if (caps.refreshMhz > 0) {
            [args addObjectsFromArray:@[
                @"--display-refresh-mhz", [NSString stringWithFormat:@"%u", caps.refreshMhz]
            ]];
        }
        if (caps.densityDpi > 0) {
            [args addObjectsFromArray:@[
                @"--display-density-dpi", [NSString stringWithFormat:@"%u", caps.densityDpi]
            ]];
        }
        return args;
    }

    void launch(void (^onComplete)(int status)) {
        NSString *bin = NSBundle.mainBundle.executablePath.stringByDeletingLastPathComponent;
        NSString *backend = options[@"backend"] ?: [bin stringByAppendingPathComponent:@"umeshu-backend"];
        NSString *prefix = options[@"prefix-root"] ?: @"~/Library/Application Support/Umeshu/Prefixes";
        NSString *runtime = runtimeDir(options);
        NSString *settingsArg = settingsPath;
        if (!settingsArg) {
            NSData *json = [NSJSONSerialization dataWithJSONObject:launchSettings(nil) options:0 error:nil];
            settingsArg = [[NSString alloc] initWithData:json encoding:NSUTF8StringEncoding];
        }

        NSMutableDictionary *environment = [NSProcessInfo.processInfo.environment mutableCopy];
        if ([presentation isEqual:@"wine"]) [environment removeObjectForKey:@"UMESHU_HOST_SOCKET"];
        [environment addEntriesFromDictionary:hostEnvironment()];
        environment[@"UMESHU_RUNTIME_DIR"] = runtime;

        task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:absolute(backend)];
        task.arguments = buildBackendArguments(options[@"game-dir"], runtime, absolute(prefix),
                                               settingsPath != nil, settingsArg, hostScreen);
        task.environment = environment;
        controlPipe = [NSPipe pipe];
        stdoutPipe = [NSPipe pipe];
        stderrPipe = [NSPipe pipe];
        fcntl(controlPipe.fileHandleForWriting.fileDescriptor, F_SETNOSIGPIPE, 1);
        task.standardInput = controlPipe;
        task.standardOutput = stdoutPipe;
        task.standardError = stderrPipe;

        {
            std::lock_guard lock(stateMutex);
            running = true;
            finished = false;
        }
        startAutomationPoller();

        waitThread = std::thread([this, onComplete] {
            @autoreleasepool {
                NSError *launchErr = nil;
                int status = 1;
                NSString *spawnError = nil;
                if ([task launchAndReturnError:&launchErr]) {
                    int outFd = stdoutPipe.fileHandleForReading.fileDescriptor;
                    int errFd = stderrPipe.fileHandleForReading.fileDescriptor;
                    std::thread outReader([this, outFd] {
                        std::string pending;
                        char buf[4096];
                        for (;;) {
                            ssize_t n = read(outFd, buf, sizeof(buf));
                            if (n < 0) {
                                if (errno == EINTR) continue;
                                break;
                            }
                            if (n == 0) break;
                            pending.append(buf, size_t(n));
                            size_t pos;
                            while ((pos = pending.find('\n')) != std::string::npos) {
                                std::string line = pending.substr(0, pos);
                                if (!line.empty() && line.back() == '\r') line.pop_back();
                                pending.erase(0, pos + 1);
                                handleStdoutLine(line);
                            }
                        }
                        if (!pending.empty()) {
                            if (pending.back() == '\r') pending.pop_back();
                            handleStdoutLine(pending);
                        }
                    });
                    std::thread errReader([this, errFd] {
                        constexpr size_t kMaxCapture = 1024 * 1024;
                        char buf[4096];
                        for (;;) {
                            ssize_t n = read(errFd, buf, sizeof(buf));
                            if (n < 0) {
                                if (errno == EINTR) continue;
                                break;
                            }
                            if (n == 0) break;
                            fwrite(buf, 1, size_t(n), stderr);
                            fflush(stderr);
                            std::lock_guard lock(stateMutex);
                            if (stderrBytes.size() < kMaxCapture) {
                                size_t take = std::min(size_t(n), kMaxCapture - stderrBytes.size());
                                stderrBytes.append(buf, take);
                            }
                        }
                    });
                    [task waitUntilExit];
                    status = task.terminationStatus;
                    outReader.join();
                    errReader.join();
                } else {
                    spawnError = launchErr.localizedDescription ?: @"failed to launch umeshu-backend";
                    fprintf(stderr, "umeshu-backend: %s\n", spawnError.UTF8String);
                }
                stopAutomationPoller();

                NSDictionary *exited = nil;
                NSData *stderrCopy = nil;
                bool stopped = false;
                {
                    std::lock_guard slock(stopMutex);
                    stopped = stopRequested;
                }
                {
                    std::lock_guard lock(stateMutex);
                    exited = exitedEvent;
                    if (!stderrBytes.empty())
                        stderrCopy = [NSData dataWithBytes:stderrBytes.data() length:stderrBytes.size()];
                }
                if (automationDir.length) {
                    NSDictionary *result = buildTerminalResult(exited, stderrCopy, status, stopped, spawnError);
                    NSString *resultPath = [automationDir stringByAppendingPathComponent:@"result.json"];
                    int rc = writeJsonAtomic(resultPath, result);
                    if (rc) fprintf(stderr, "automation result.json: %s\n", strerror(-rc));
                }
                {
                    std::lock_guard lock(stateMutex);
                    running = false;
                    finished = true;
                    exitStatus = status;
                }
                doneCv.notify_all();
                if (onComplete) onComplete(status);
            }
        });
    }

    int waitUntilFinished() {
        std::unique_lock lock(stateMutex);
        doneCv.wait(lock, [this] { return finished; });
        int status = exitStatus;
        lock.unlock();
        if (waitThread.joinable()) waitThread.join();
        return status;
    }

    void cleanup() {
        stopAutomationPoller();
        if (waitThread.joinable()) waitThread.join();
        if (host) {
            umeshu_macos_host_set_input_callback(host, nullptr, nullptr);
            umeshu_macos_host_free(host);
            host = nullptr;
        }
        {
            std::lock_guard lock(eventsMutex);
            if (eventsFile) {
                fclose(eventsFile);
                eventsFile = nullptr;
            }
        }
        {
            std::lock_guard lock(inputsMutex);
            if (inputsFile) {
                fclose(inputsFile);
                inputsFile = nullptr;
            }
        }
        if (sessionDir) {
            [NSFileManager.defaultManager removeItemAtPath:sessionDir error:nil];
            sessionDir = nil;
        }
    }

    ~PlayerSession() { cleanup(); }
};

static bool testLiveFrameRate() {
    PlayerSession session;
    session.controlPipe = [NSPipe pipe];
    LiveFrameRate rate;
    rate.observe(@{@"event" : @"preparing"});
    if (rate.supported || session.requestFrameRate(rate, 30)) return false;
    rate.observe(@{@"event" : @"preparing", @"live_controls" : @{@"supports_live_fps" : @NO}});
    if (rate.supported) return false;
    rate.observe(@{@"event" : @"preparing", @"live_controls" : @{
        @"supports_live_fps" : @YES, @"initial_target_fps" : @72}});
    if (!rate.supported || rate.selected != 72 || session.requestFrameRate(rate, 8) ||
        !session.requestFrameRate(rate, 45) || !rate.pending || rate.selected != 72 ||
        session.requestFrameRate(rate, 60)) return false;
    NSData *data = session.controlPipe.fileHandleForReading.availableData;
    NSDictionary *request = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (![request isEqual:@{@"cmd" : @"set_fps", @"fps" : @45}]) return false;
    if (!rate.observe(@{@"event" : @"fps_updated", @"fps" : @45}) || rate.pending || rate.selected != 45)
        return false;
    if (!session.requestFrameRate(rate, 90) || rate.observe(@{@"event" : @"control_error"}) ||
        rate.pending || rate.selected != 45) return false;
    if (!session.requestFrameRate(rate, 0) || !rate.observe(@{@"event" : @"fps_updated", @"fps" : @0}) ||
        rate.selected != 0) return false;
    session.requestStop();
    return !session.requestFrameRate(rate, 30);
}

static int selfTest() {
    NSString *dir = sessionDirectory();
    NSString *config = [dir stringByAppendingPathComponent:@"display.conf"];
    NSString *framePng = [dir stringByAppendingPathComponent:@"frame.png"];
    auto host = umeshu_macos_host_new(32, 16);
    CALayer *layer = [CALayer layer];
    int32_t rect[4]{}, x, y;
    uint8_t pixels[32 * 16 * 4]{};
    auto present = [&] { return umeshu_macos_host_present_rgba(host, pixels, 32, 16, 32, nullptr, 0); };
    auto parsed = parse(@[
        @"player", @"--extra-arg", @"--help", @"--arg", @"two words", @"--presentation", @"wine",
        @"--automation", @"/tmp/auto", @"--headless", @"--virtual-desktop", @"2560x1440",
        @"--fast-forward-mode", @"toggle", @"--no-dedup"
    ]);
    auto defaultParsed = parse(@[@"player"]);
    auto holdParsed = parse(@[@"player", @"--fast-forward-mode", @"hold"]);
    auto aliasParsed = parse(@[@"player", @"--fast-forward-toggle"]);
    bool parseOk = [parsed[@"extra_args"] isEqual:@[ @"--help", @"two words" ]] &&
                   [parsed[@"presentation"] isEqual:@"wine"] &&
                   [parsed[@"automation"] isEqual:@"/tmp/auto"] &&
                   [parsed[@"headless"] boolValue] &&
                   [parsed[@"no-dedup"] boolValue] &&
                   [parsed[@"virtual-desktop"] isEqual:@{@"width" : @2560, @"height" : @1440}] &&
                   [parsed[@"fast-forward-toggle"] boolValue] &&
                   [defaultParsed[@"presentation"] isEqual:@"host"] &&
                   ![defaultParsed[@"fast-forward-toggle"] boolValue] &&
                   ![holdParsed[@"fast-forward-toggle"] boolValue] &&
                   [aliasParsed[@"fast-forward-toggle"] boolValue] &&
                   !parse(@[@"player", @"--extra-arg"]) &&
                   !parse(@[@"player", @"--arg"]) &&
                   !parse(@[@"player", @"--presentation", @"invalid"]) &&
                   !parse(@[@"player", @"--virtual-desktop", @"0x1080"]) &&
                   !parse(@[@"player", @"--virtual-desktop", @"1920"]) &&
                   !parse(@[@"player", @"--virtual-desktop", @"20000x1080"]) &&
                   !parse(@[@"player", @"--fast-forward-mode", @"invalid"]) &&
                   !parse(@[@"player", @"--fast-forward-toggle", @"--fast-forward-mode", @"hold"]);
    auto resolveCheck = [](uint32_t sw, uint32_t sh, uint32_t smhz, uint32_t vw, uint32_t vh,
                           uint32_t ew, uint32_t eh, uint32_t emhz) {
        uint32_t rw = 0, rh = 0, rmhz = 0;
        return umeshu_macos_resolve_display_plan(sw, sh, smhz, vw, vh, &rw, &rh, &rmhz) == 0 &&
               rw == ew && rh == eh && rmhz == emhz;
    };
    HostScreenCaps retinaCaps = hostScreenCapsFromMetrics(NSMakeSize(3024.0, 1964.0), 120, 144.0);
    HostScreenCaps emptyCaps = hostScreenCapsFromMetrics(NSMakeSize(0.0, 0.0), 0, 0.0);
    NSArray<NSString *> *guiArgs =
        PlayerSession::buildBackendArguments(@"/g", @"/r", @"/p", NO, @"{}", retinaCaps);
    NSArray<NSString *> *headlessArgs =
        PlayerSession::buildBackendArguments(@"/g", @"/r", @"/p", NO, @"{}", emptyCaps);
    uint32_t badW = 0, badH = 0, badMhz = 0;
    bool displayPlanOk = retinaCaps.widthPx == 3024 && retinaCaps.heightPx == 1964 &&
                         retinaCaps.refreshMhz == 120000 && retinaCaps.densityDpi == 144 &&
                         !emptyCaps.hasSize() && !emptyCaps.refreshMhz &&
                         resolveCheck(0, 0, 0, 0, 0, 1920, 1080, 60000) &&
                         resolveCheck(3024, 1964, 120000, 0, 0, 3024, 1964, 120000) &&
                         resolveCheck(1440, 2560, 144000, 0, 0, 2560, 1440, 144000) &&
                         resolveCheck(1440, 900, 75000, 0, 0, 1920, 1080, 75000) &&
                         resolveCheck(3024, 1964, 120000, 1280, 720, 1280, 720, 120000) &&
                         umeshu_macos_resolve_display_plan(3024, 1964, 120000, 1280, 0, &badW, &badH, &badMhz) == -1 &&
                         [guiArgs containsObject:@"--display-width"] && [guiArgs containsObject:@"3024"] &&
                         [guiArgs containsObject:@"--display-refresh-mhz"] && [guiArgs containsObject:@"120000"] &&
                         ![headlessArgs containsObject:@"--display-width"] &&
                         ![headlessArgs containsObject:@"--display-refresh-mhz"];
    NSData *errSample = [@"warn\n{\"error\":{\"code\":\"runtime_error\",\"message\":\"boom\",\"diagnostics\":{\"schema_version\":1,\"primary_id\":1,\"events\":[]}}}\n"
        dataUsingEncoding:NSUTF8StringEncoding];
    NSDictionary *parsedErr = parseStderrError(errSample);
    bool diagOk = [parsedErr[@"code"] isEqual:@"runtime_error"] &&
                  [parsedErr[@"diagnostics"][@"primary_id"] isEqual:@1];
    umeshu_macos_capture_info capInfo{};
    bool noFrameYet = umeshu_macos_host_capture_png(host, framePng.fileSystemRepresentation, &capInfo) == -ENOENT &&
                      ![NSFileManager.defaultManager fileExistsAtPath:framePng];
    bool liveFps = testLiveFrameRate();
    bool ok = liveFps && parseOk && displayPlanOk && diagOk && shouldRunHeadless(@{@"automation" : @"/tmp/auto"}) &&
              !shouldRunHeadless(@{}) && noFrameYet && dir && host &&
              umeshu_macos_host_attach_layer(host, (__bridge void *)layer) &&
              umeshu_macos_host_set_view_size(host, 128, 128, 2, rect) && rect[1] == 32 &&
              umeshu_macos_host_map_pointer(host, 64, 64, &x, &y) && x == 16 && y == 8 && present() == 1 &&
              present() == 0;
    pixels[0] = 255;
    pixels[3] = 255;
    ok = ok && present() == 1 && layer.contents;
    bool captureOk = !umeshu_macos_host_capture_png(host, framePng.fileSystemRepresentation, &capInfo) &&
                     capInfo.frame == 2 && capInfo.width == 32 && capInfo.height == 16 &&
                     capInfo.generation == 0 &&
                     [NSFileManager.defaultManager fileExistsAtPath:framePng];
    bool surface = layer.contents && CFGetTypeID((__bridge CFTypeRef)layer.contents) == IOSurfaceGetTypeID();
    if (surface) {
        auto sid = IOSurfaceGetID((__bridge IOSurfaceRef)layer.contents);
        ok = ok && umeshu_macos_host_present_iosurface(host, sid, 32, 16, nullptr, 0) == 0;
    }
    auto matches = [&](NSString *expected) {
        return [[NSString stringWithContentsOfFile:config encoding:NSUTF8StringEncoding
                                             error:nil] isEqual:expected];
    };
    bool live = dir && !umeshu_macos_write_display_config(config.fileSystemRepresentation, 0, 1, 0) &&
                matches(@"upscaler=off\ndedup=1\ndamage_overlay=0\n") &&
                !umeshu_macos_write_display_config(config.fileSystemRepresentation, 2, 0, 1) &&
                matches(@"upscaler=anime4k_fast\ndedup=0\ndamage_overlay=1\n") &&
                !umeshu_macos_write_display_config_ex(config.fileSystemRepresentation, 0, 1, 0, 1,
                                                      UMESHU_DISPLAY_STYLE_WARM_PAPER) &&
                matches(@"upscaler=off\ndedup=1\ndamage_overlay=0\ndedither=1\nstyle=warm_paper\n");
    umeshu_macos_stats s{};
    ok = ok && captureOk && live && umeshu_macos_host_set_dedither_enabled(host, 1) &&
         umeshu_macos_host_set_display_style(host, UMESHU_DISPLAY_STYLE_WARM_PAPER) && present() == 0 &&
         umeshu_macos_host_get_stats(host, &s) && s.full_frames == 3 &&
         s.incremental_frames == 1 && s.deduplicated_frames >= 1;
    umeshu_macos_host_free(host);
    if (dir) [NSFileManager.defaultManager removeItemAtPath:dir error:nil];
    NSDictionary *report = @{
        @"ok" : @(ok),
        @"iosurface" : @(surface),
        @"metal_active" : @(s.metal_active),
        @"presented_frames" : @(s.presented_frames),
        @"deduplicated_frames" : @(s.deduplicated_frames),
        @"full_frames" : @(s.full_frames),
        @"incremental_frames" : @(s.incremental_frames),
        @"live_config" : @(live),
        @"live_fps" : @(liveFps),
        @"capture_png" : @(captureOk),
        @"diagnostics_parse" : @(diagOk),
        @"display_plan" : @(displayPlanOk)
    };
    NSData *json = [NSJSONSerialization dataWithJSONObject:report options:NSJSONWritingSortedKeys error:nil];
    fwrite(json.bytes, 1, json.length, stdout);
    puts("");
    return ok ? 0 : 1;
}

@interface Player : NSObject <NSApplicationDelegate, NSWindowDelegate, NSMenuDelegate>
@property(nonatomic, strong) NSMutableDictionary *options;
@property(nonatomic) int status;
- (void)fast:(BOOL)enabled;
@end

@interface FastButton : NSButton
@property(nonatomic, weak) Player *player;
@property(nonatomic) BOOL toggle;
@end
@implementation FastButton
- (void)mouseDown:(NSEvent *)event {
    if (!_toggle) [_player fast:YES];
    [super mouseDown:event];
    if (!_toggle) [_player fast:NO];
}
@end

@implementation Player {
    PlayerSession _session;
    id<NSObject> _activity;
    NSWindow *_window;
    UmeshuMetalView *_gameView;
    NSMenu *_upscalers, *_scaling, *_styles, *_fastMode;
    NSMenuItem *_fpsItem;
    LiveFrameRate _frameRate;
    NSMenuItem *_damageItem, *_dedupItem, *_deditherItem, *_fastItem;
    FastButton *_fastButton;
    BOOL _fastForwardToggle, _running, _quitting, _presenting;
}

- (NSMenuItem *)item:(NSString *)title menu:(NSMenu *)menu action:(SEL)action key:(NSString *)key {
    NSMenuItem *item = [menu addItemWithTitle:title action:action keyEquivalent:key];
    item.target = self;
    return item;
}

- (NSMenu *)submenu:(NSString *)title parent:(NSMenu *)parent {
    NSMenuItem *item = [parent addItemWithTitle:title action:nil keyEquivalent:@""];
    item.submenu = [[NSMenu alloc] initWithTitle:title];
    return item.submenu;
}

- (void)refresh {
    for (NSMenuItem *item in _upscalers.itemArray)
        item.state = item.tag == _session.display.mode;
    for (NSMenuItem *item in _scaling.itemArray)
        item.state = item.tag == NSInteger(_session.scale);
    for (NSMenuItem *item in _styles.itemArray)
        item.state = item.tag == _session.display.style;
    _fpsItem.hidden = !_frameRate.supported;
    for (NSMenuItem *item in _fpsItem.submenu.itemArray) {
        item.state = item.tag == _frameRate.selected;
        item.enabled = !_frameRate.pending;
    }
    _deditherItem.state = _session.display.dedither;
    _dedupItem.state = _session.display.dedup;
    _damageItem.state = _session.display.hud;
    BOOL fast = _gameView.fastForwardHeld;
    _fastItem.state = fast;
    for (NSMenuItem *item in _fastMode.itemArray)
        item.state = (item.tag != 0) == _fastForwardToggle;
    _fastButton.contentTintColor = fast ? NSColor.systemYellowColor : NSColor.whiteColor;
}

- (BOOL)applyDisplay:(DisplaySettings)next {
    // Publish display.conf atomically only after the host accepts all settings.
    if (next.apply(_session.host)) {
        int rc = umeshu_macos_write_display_config_ex(_session.configPath.fileSystemRepresentation,
                                                      next.mode, next.dedup, next.hud, next.dedither,
                                                      next.style);
        if (!rc) {
            _session.display = next;
            [self refresh];
            return YES;
        }
        fprintf(stderr, "display.conf: %s\n", strerror(-rc));
    }
    if (!_session.display.apply(_session.host))
        fprintf(stderr, "display: failed to restore previous settings\n");
    [self refresh];
    NSBeep();
    return NO;
}

- (void)frameRate:(NSMenuItem *)sender {
    if (!_running || _quitting || !_session.requestFrameRate(_frameRate, sender.tag)) NSBeep();
    [self refresh];
}

- (void)observeLiveEvent:(NSDictionary *)event {
    if (!_running || _quitting) return;
    if (!_frameRate.observe(event)) NSBeep();
    if (_frameRate.supported && !_fpsItem.submenu.numberOfItems) {
        NSMutableArray<NSNumber *> *caps = [@[ @0, @30, @45, @60, @90, @120 ] mutableCopy];
        if (![caps containsObject:@(_frameRate.selected)]) {
            [caps addObject:@(_frameRate.selected)];
            [caps sortUsingSelector:@selector(compare:)];
        }
        for (NSNumber *cap in caps) {
            NSString *title = cap.integerValue ? [NSString stringWithFormat:@"%@ FPS", cap] : @"Unlimited";
            [self item:title menu:_fpsItem.submenu action:@selector(frameRate:) key:@""].tag = cap.integerValue;
        }
    }
    [self refresh];
}

- (void)upscale:(NSMenuItem *)sender {
    auto next = _session.display;
    next.mode = uint32_t(sender.tag);
    [self applyDisplay:next];
}
- (void)style:(NSMenuItem *)sender {
    auto next = _session.display;
    next.style = uint32_t(sender.tag);
    [self applyDisplay:next];
}
- (void)dedither:(id)sender {
    auto next = _session.display;
    next.dedither = !next.dedither;
    [self applyDisplay:next];
}
- (BOOL)applyScaling:(NSUInteger)scale {
    if (_session.host && !umeshu_macos_host_set_scaling_mode(_session.host, uint32_t(scale), nullptr)) {
        fprintf(stderr, "display: failed to apply scaling mode\n");
        NSBeep();
        return NO;
    }
    _session.scale = scale;
    [self refresh];
    return YES;
}
- (void)scale:(NSMenuItem *)sender {
    [self applyScaling:sender.tag];
}
- (void)damage:(id)sender {
    auto next = _session.display;
    next.hud = !next.hud;
    [self applyDisplay:next];
}
- (void)deduplicate:(id)sender {
    auto next = _session.display;
    next.dedup = !next.dedup;
    [self applyDisplay:next];
}
- (void)fast:(BOOL)enabled {
    _gameView.fastForwardHeld = enabled;
}
- (void)toggleFast:(id)sender {
    [self fast:!_gameView.fastForwardHeld];
}
- (void)applyFastForwardMode:(BOOL)toggle {
    _fastForwardToggle = toggle;
    if (_fastButton) {
        _fastButton.toggle = toggle;
        _fastButton.action = toggle ? @selector(toggleFast:) : nullptr;
    }
    [self fast:NO];
    [self refresh];
}
- (void)fastForwardMode:(NSMenuItem *)sender {
    [self applyFastForwardMode:sender.tag != 0];
}
- (void)menuWillOpen:(NSMenu *)menu {
    if (_session.host) umeshu_macos_host_release_held_inputs(_session.host);
}
- (void)showOptions:(NSButton *)button {
    if (_session.host) umeshu_macos_host_release_held_inputs(_session.host);
    NSMenu *menu = [[NSApp.mainMenu itemAtIndex:1].submenu copy];
    [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(0, NSHeight(button.bounds)) inView:button];
}
- (void)quit:(id)sender {
    [NSApp terminate:self];
}

- (void)controls {
    NSMenu *bar = [NSMenu new];
    NSMenu *app = [self submenu:@"UmeshuPlayer" parent:bar];
    [self item:@"Quit UmeshuPlayer…" menu:app action:@selector(quit:) key:@"q"];
    NSMenu *game = [self submenu:@"Game" parent:bar];
    game.delegate = self;
    app.delegate = self;
    _upscalers = [self submenu:@"Upscaler" parent:game];
    _scaling = [self submenu:@"Scaling" parent:game];
    for (NSInteger i = 0; i < 3; ++i) {
        [self item:@[ @"Off", @"FSR 1", @"Anime4K Fast" ][i] menu:_upscalers action:@selector(upscale:) key:@""]
            .tag = i;
    }
    for (NSString *name in scales())
        [self item:name.capitalizedString menu:_scaling action:@selector(scale:) key:@""].tag =
            [scales() indexOfObject:name];
    _deditherItem = [self item:@"Adaptive De-Dither" menu:game action:@selector(dedither:) key:@""];
    _styles = [self submenu:@"Display Style" parent:game];
    NSArray *labelsByStyle = @[ @"None", @"Trinitron CRT", @"CCFL LCD", @"Warm Paper" ];
    for (NSUInteger i = 0; i < labelsByStyle.count; ++i)
        [self item:labelsByStyle[i] menu:_styles action:@selector(style:) key:@""].tag = i;
    _fpsItem = [game addItemWithTitle:@"Frame Rate Limit" action:nil keyEquivalent:@""];
    _fpsItem.submenu = [[NSMenu alloc] initWithTitle:_fpsItem.title];
    _fpsItem.submenu.autoenablesItems = NO;
    _fpsItem.hidden = YES;
    __weak Player *weakPlayer = self;
    _session.liveEvent = ^(NSDictionary *event) { [weakPlayer observeLiveEvent:event]; };
    _dedupItem = [self item:@"Skip Unchanged Frames" menu:game action:@selector(deduplicate:) key:@"d"];
    _damageItem = [self item:@"Damage HUD" menu:game action:@selector(damage:) key:@"h"];
    [game addItem:NSMenuItem.separatorItem];
    _fastForwardToggle = [_options[@"fast-forward-toggle"] boolValue];
    _fastItem = [self item:@"Fast Forward" menu:game action:@selector(toggleFast:) key:@"f"];
    _fastMode = [self submenu:@"Fast Forward Mode" parent:game];
    [self item:@"Hold" menu:_fastMode action:@selector(fastForwardMode:) key:@""].tag = 0;
    [self item:@"Toggle" menu:_fastMode action:@selector(fastForwardMode:) key:@""].tag = 1;
    [game addItem:NSMenuItem.separatorItem];
    [self item:@"Close Game…" menu:game action:@selector(quit:) key:@"w"];
    NSApp.mainMenu = bar;

    if (!_window) {
        [self refresh];
        return;
    }
    NSView *root = _window.contentView;
    NSView *pill = [[NSView alloc] initWithFrame:NSMakeRect(NSWidth(root.bounds) - 134, 14, 120, 36)];
    pill.autoresizingMask = NSViewMinXMargin | NSViewMaxYMargin;
    pill.wantsLayer = YES;
    pill.layer.backgroundColor = [NSColor colorWithWhite:0.13 alpha:0.78].CGColor;
    pill.layer.cornerRadius = 18;
    pill.layer.borderWidth = 0.5;
    pill.layer.borderColor = [NSColor colorWithWhite:1 alpha:0.25].CGColor;
    [root addSubview:pill];
    _fastButton = [[FastButton alloc] initWithFrame:NSZeroRect];
    _fastButton.player = self;
    _fastButton.toggle = _fastForwardToggle;
    NSArray<NSButton *> *buttons = @[ _fastButton, [NSButton new], [NSButton new] ];
    NSArray *icons = @[ @"forward.fill", @"slider.horizontal.3", @"power" ];
    NSArray *labels = @[ @"Fast Forward", @"Display Settings", @"Quit" ];
    for (NSUInteger i = 0; i < buttons.count; ++i) {
        NSButton *b = buttons[i];
        b.frame = NSMakeRect(6 + i * 36, 2, 36, 32);
        b.bordered = NO;
        b.refusesFirstResponder = YES;
        b.imagePosition = NSImageOnly;
        b.image = [NSImage imageWithSystemSymbolName:icons[i] accessibilityDescription:labels[i]];
        b.contentTintColor = NSColor.whiteColor;
        b.toolTip = labels[i];
        b.target = self;
        b.action = i == 2               ? @selector(quit:)
                   : i == 1             ? @selector(showOptions:)
                   : _fastButton.toggle ? @selector(toggleFast:)
                                        : nullptr;
        [pill addSubview:b];
    }
    __weak Player *weakSelf = self;
    _gameView.onFastForwardChanged = ^(__unused BOOL held) {
        [weakSelf refresh];
    };
    [self refresh];
}

- (void)createWindowWithWidth:(uint32_t)w height:(uint32_t)h {
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, w, h)
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                    NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    [_window center];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    int setupStatus = 0;
    if (!_options[@"automation"] && !_options[@"game-dir"] && !_options[@"exe"]) {
        [NSApp activate]; // Show the chooser.
        if (!resolveGameOptions(_options, YES, &setupStatus)) {
            _status = setupStatus;
            [NSApp terminate:self];
            return;
        }
    }
    uint32_t w = [_options[@"width"] unsignedIntValue], h = [_options[@"height"] unsignedIntValue];
    NSString *presentation = _options[@"presentation"] ?: @"host";
    HostScreenCaps screenCaps{};
    if (!_options[@"automation"]) {
        if ([presentation isEqual:@"host"]) {
            [self createWindowWithWidth:w height:h];
            screenCaps = probeHostScreenCaps(_window.screen ?: NSScreen.mainScreen ?: NSScreen.screens.firstObject);
        } else {
            screenCaps = probeHostScreenCaps(NSScreen.mainScreen ?: NSScreen.screens.firstObject);
        }
    }
    if (!_session.setup(_options, false, screenCaps, setupStatus)) {
        _window.delegate = nil;
        _window = nil;
        _status = setupStatus;
        [NSApp terminate:self];
        return;
    }
    if (_options[@"icon"]) {
        NSImage *icon = [[NSImage alloc] initWithContentsOfFile:absolute(_options[@"icon"])];
        if (icon) NSApp.applicationIconImage = icon;
    }
    if (_session.host) {
        if (!_window) [self createWindowWithWidth:w height:h];
        _window.title = _options[@"title"] ?: [_options[@"game-dir"] lastPathComponent];
        _gameView = (__bridge_transfer UmeshuMetalView *)umeshu_macos_host_create_view(_session.host, w, h);
        _window.contentView = _gameView;
        _window.initialFirstResponder = _gameView;
        [self controls];
        // Keep an attached layer so the first frame can be produced while
        // Wine prepares its private prefix. Never reveal an empty game view.
        __weak Player *weakSelf = self;
        [NSTimer scheduledTimerWithTimeInterval:0.05 repeats:YES block:^(NSTimer *timer) {
            Player *player = weakSelf;
            if (!player || !player->_running || player->_quitting || player->_session.wineFallback) {
                [timer invalidate];
                return;
            }
            umeshu_macos_stats stats{};
            if (umeshu_macos_host_get_stats(player->_session.host, &stats) < 0 || !stats.presented_frames)
                return;
            [timer invalidate];
            player->_presenting = YES;
            [player->_window makeKeyAndOrderFront:player];
            [player->_window makeFirstResponder:player->_gameView];
            [NSApp activate];
        }];
        __weak NSWindow *hostWindow = _window;
        _session.hideHostWindow = ^{ [hostWindow orderOut:nil]; };
    } else {
        // Traditional Wine window mode: Wine owns its own windows; keep only the menu bar.
        [self controls];
    }
    _activity = [NSProcessInfo.processInfo
        beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                          reason:@"Running Windows game session"];
    _running = YES;
    _session.launch(^(int status) {
        dispatch_async(dispatch_get_main_queue(), ^{
            self->_running = NO;
            self.status = status;
            if (self->_quitting) [NSApp replyToApplicationShouldTerminate:YES];
            else [NSApp terminate:self];
        });
    });
}

- (void)applicationDidBecomeActive:(NSNotification *)note {
    if (_session.host) {
        std::lock_guard lock(_session.stopMutex);
        umeshu_macos_host_send_lifecycle(_session.host, UMESHU_LIFECYCLE_RESUME_FOREGROUND, ++_session.epoch);
    }
}
- (void)applicationWillResignActive:(NSNotification *)note {
    if (_session.host && _presenting) {
        umeshu_macos_host_release_held_inputs(_session.host);
        if (!_quitting) {
            std::lock_guard lock(_session.stopMutex);
            umeshu_macos_host_send_lifecycle(_session.host, UMESHU_LIFECYCLE_PREPARE_BACKGROUND, ++_session.epoch);
        }
    }
}
- (void)windowDidBecomeKey:(NSNotification *)notification {
    if (notification.object == _window && (!_window.firstResponder || _window.firstResponder == _window))
        [_window makeFirstResponder:_gameView];
}
- (void)windowDidResignKey:(NSNotification *)notification {
    [self fast:NO];
    if (_session.host) umeshu_macos_host_release_held_inputs(_session.host);
}
- (BOOL)windowShouldClose:(NSWindow *)sender {
    [NSApp terminate:self];
    return NO;
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    if (!_running) return NSTerminateNow;
    if (_quitting) return NSTerminateLater;
    if (!_session.automationDir.length) {
        NSAlert *alert = [NSAlert new];
        alert.messageText = @"Quit the game?";
        alert.informativeText = @"Any unsaved progress will be lost.";
        [alert addButtonWithTitle:@"Quit"];
        [alert addButtonWithTitle:@"Cancel"];
        if (_session.host) umeshu_macos_host_release_held_inputs(_session.host);
        if ([alert runModal] != NSAlertFirstButtonReturn) return NSTerminateCancel;
        if (!_running) return NSTerminateNow;
    }
    _quitting = YES;
    _session.requestStop();
    return NSTerminateLater;
}
- (void)applicationWillTerminate:(NSNotification *)notification {
    if (_activity) {
        [NSProcessInfo.processInfo endActivity:_activity];
        _activity = nil;
    }
    _session.cleanup();
    if (_status) exit(_status);
}
@end

int main() {
    @autoreleasepool {
        NSArray *args = NSProcessInfo.processInfo.arguments;
        NSMutableDictionary *opts = parse(args);
        if (opts[@"help"]) {
            puts(help);
            return 0;
        }
        if (!opts) {
            fputs(help, stderr);
            return 2;
        }
        if (opts[@"self-test"]) return selfTest();
        if (shouldRunHeadless(opts)) {
            PlayerSession session;
            int status = 0;
            if (!session.setup(opts, true, {}, status)) {
                session.cleanup();
                return status;
            }
            session.launch(nil);
            status = session.waitUntilFinished();
            session.cleanup();
            return status;
        }
        NSApplication *app = NSApplication.sharedApplication;
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        Player *player = [Player new];
        player.options = opts;
        app.delegate = player;
        [app run];
        return player.status;
    }
}
