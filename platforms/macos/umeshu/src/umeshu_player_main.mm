#import <UmeshuRuntime/umeshu_macos.h>
#import <QuartzCore/QuartzCore.h>
#import <IOSurface/IOSurface.h>
#include <fcntl.h>
#include <unistd.h>

static const char help[] = R"(Usage: umeshu-player [--game-dir DIR] [--exe PATH] [options]
  --runtime-dir DIR       Runtime containing wine/bin, FEX, MoltenVK and display
  --backend PATH          Default: umeshu-backend beside this executable
  --prefix-root DIR       Default: ~/Library/Application Support/Umeshu/Prefixes
  --prefix-id ID          Override the game's prefix identifier
  --extra-arg ARG         Append one game argument, repeatable
  --title TEXT            Window title
  --icon PATH             Dock icon
  --codepage auto|932|936|950|utf8
  --upscaler off|fsr1|anime4k_fast
  --dedither              Enable adaptive de-dithering before upscaling
  --style none|crt|lcd|warm_paper
  --scaling fit|integer|stretch|fill
  --fps N                 0 or 15..120
  --damage-overlay        Highlight changing tiles
  --fast-forward-toggle   Click to toggle Ctrl instead of holding the button
  --width N --height N    Initial size in points (960 x 600)
  --self-test             Run offscreen checks and print JSON
  --help, -h              Show this help
With no game argument the player opens a file chooser.
)";

static NSArray *filters() {
    return @[ @"off", @"fsr1", @"anime4k_fast" ];
}
static NSArray *styles() {
    return @[ @"none", @"crt", @"lcd", @"warm_paper" ];
}
static NSArray *scales() {
    return @[ @"fit", @"integer", @"stretch", @"fill" ];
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
           @"upscaler" : @"off"} mutableCopy];
    NSArray *strings = @[
        @"game-dir", @"exe", @"runtime-dir", @"backend", @"prefix-root", @"prefix-id", @"title", @"icon",
        @"codepage", @"upscaler", @"scaling", @"style"
    ];
    for (NSUInteger i = 1; i < args.count; ++i) {
        NSString *arg = args[i];
        if ([arg isEqual:@"--help"] || [arg isEqual:@"-h"]) return [@{@"help": @YES} mutableCopy];
        if ([arg isEqual:@"--extra-arg"]) {
            if (++i >= args.count) return nil;
            if (!opts[@"extra_args"]) opts[@"extra_args"] = [NSMutableArray array];
            [opts[@"extra_args"] addObject:args[i]];
            continue;
        }
        if (![arg hasPrefix:@"--"]) return nil;
        NSString *key = [arg substringFromIndex:2];
        if ([@[ @"self-test", @"damage-overlay", @"fast-forward-toggle", @"dedither" ] containsObject:key]) {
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
        ![styles() containsObject:opts[@"style"]] ||
        (![opts[@"codepage"] isEqual:@"auto"] && !locales()[opts[@"codepage"]]))
        return nil;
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

static int selfTest() {
    NSString *dir = sessionDirectory();
    NSString *config = [dir stringByAppendingPathComponent:@"display.conf"];
    auto host = umeshu_macos_host_new(32, 16);
    CALayer *layer = [CALayer layer];
    int32_t rect[4]{}, x, y;
    uint8_t pixels[32 * 16 * 4]{};
    auto present = [&] { return umeshu_macos_host_present_rgba(host, pixels, 32, 16, 32, nullptr, 0); };
    auto parsed = parse(@[@"player", @"--extra-arg", @"--help", @"--extra-arg", @"two words"]);
    bool ok = [parsed[@"extra_args"] isEqual:@[@"--help", @"two words"]] &&
              !parse(@[@"player", @"--extra-arg"]) && dir && host && umeshu_macos_host_attach_layer(host, (__bridge void *)layer) &&
              umeshu_macos_host_set_view_size(host, 128, 128, 2, rect) && rect[1] == 32 &&
              umeshu_macos_host_map_pointer(host, 64, 64, &x, &y) && x == 16 && y == 8 && present() == 1 &&
              present() == 0;
    pixels[0] = 255;
    pixels[3] = 255;
    ok = ok && present() == 1 && layer.contents;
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
    ok = ok && live && umeshu_macos_host_set_dedither_enabled(host, 1) &&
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
        @"live_config" : @(live)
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

struct DisplaySettings {
    uint32_t mode = 0, style = UMESHU_DISPLAY_STYLE_NONE;
    BOOL hud = NO, dedup = YES, dedither = NO;

    bool apply(UmeshuMacHost *host) const {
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

@implementation Player {
    UmeshuMacHost *_host;
    NSWindow *_window;
    UmeshuMetalView *_gameView;
    NSString *_dir, *_config;
    NSPipe *_control;
    NSTask *_task;
    NSMenu *_upscalers, *_scaling, *_styles;
    NSMenuItem *_damageItem, *_dedupItem, *_deditherItem, *_fastItem;
    FastButton *_fastButton;
    DisplaySettings _display;
    NSUInteger _scale;
    BOOL _running, _quitting;
    uint32_t _epoch;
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
        item.state = item.tag == _display.mode;
    for (NSMenuItem *item in _scaling.itemArray)
        item.state = item.tag == NSInteger(_scale);
    for (NSMenuItem *item in _styles.itemArray)
        item.state = item.tag == _display.style;
    _deditherItem.state = _display.dedither;
    _dedupItem.state = _display.dedup;
    _damageItem.state = _display.hud;
    BOOL fast = _gameView.fastForwardHeld;
    _fastItem.state = fast;
    _fastButton.contentTintColor = fast ? NSColor.systemYellowColor : NSColor.whiteColor;
}

- (BOOL)applyDisplay:(DisplaySettings)next {
    // Publish display.conf atomically only after the host accepts all settings.
    if (next.apply(_host)) {
        int rc = umeshu_macos_write_display_config_ex(_config.fileSystemRepresentation, next.mode,
                                                     next.dedup, next.hud, next.dedither, next.style);
        if (!rc) {
            _display = next;
            [self refresh];
            return YES;
        }
        fprintf(stderr, "display.conf: %s\n", strerror(-rc));
    }
    if (!_display.apply(_host)) fprintf(stderr, "display: failed to restore previous settings\n");
    [self refresh];
    NSBeep();
    return NO;
}

- (void)upscale:(NSMenuItem *)sender {
    auto next = _display;
    next.mode = sender.tag;
    [self applyDisplay:next];
}
- (void)style:(NSMenuItem *)sender {
    auto next = _display;
    next.style = sender.tag;
    [self applyDisplay:next];
}
- (void)dedither:(id)sender {
    auto next = _display;
    next.dedither = !next.dedither;
    [self applyDisplay:next];
}
- (BOOL)applyScaling:(NSUInteger)scale {
    if (!umeshu_macos_host_set_scaling_mode(_host, uint32_t(scale), nullptr)) {
        fprintf(stderr, "display: failed to apply scaling mode\n");
        NSBeep();
        return NO;
    }
    _scale = scale;
    [self refresh];
    return YES;
}
- (void)scale:(NSMenuItem *)sender {
    [self applyScaling:sender.tag];
}
- (void)damage:(id)sender {
    auto next = _display;
    next.hud = !next.hud;
    [self applyDisplay:next];
}
- (void)deduplicate:(id)sender {
    auto next = _display;
    next.dedup = !next.dedup;
    [self applyDisplay:next];
}
- (void)fast:(BOOL)enabled {
    _gameView.fastForwardHeld = enabled;
}
- (void)toggleFast:(id)sender {
    [self fast:!_gameView.fastForwardHeld];
}
- (void)menuWillOpen:(NSMenu *)menu {
    umeshu_macos_host_release_held_inputs(_host);
}
- (void)showOptions:(NSButton *)button {
    umeshu_macos_host_release_held_inputs(_host);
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
    _dedupItem = [self item:@"Skip Unchanged Frames" menu:game action:@selector(deduplicate:) key:@"d"];
    _damageItem = [self item:@"Damage HUD" menu:game action:@selector(damage:) key:@"h"];
    [game addItem:NSMenuItem.separatorItem];
    _fastItem = [self item:@"Fast Forward" menu:game action:@selector(toggleFast:) key:@"f"];
    [game addItem:NSMenuItem.separatorItem];
    [self item:@"Close Game…" menu:game action:@selector(quit:) key:@"w"];
    NSApp.mainMenu = bar;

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
    _fastButton.toggle = [_options[@"fast-forward-toggle"] boolValue];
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

- (BOOL)chooseGame {
    NSString *game = _options[@"game-dir"], *exe = _options[@"exe"];
    if (!game && !exe) {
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
        NSString *full = (!_options[@"game-dir"] || exe.isAbsolutePath)
                             ? absolute(exe)
                             : absolute([game stringByAppendingPathComponent:exe]);
        NSString *base = [game stringByAppendingString:@"/"];
        if (![full hasPrefix:base] || full.length <= base.length) {
            fprintf(stderr, "--exe must be within --game-dir\n");
            _status = 2;
            return NO;
        }
        _options[@"exe"] = [full substringFromIndex:base.length];
    }
    _options[@"game-dir"] = game;
    return YES;
}

- (void)launch:(NSString *)socket {
    NSString *bin = NSBundle.mainBundle.executablePath.stringByDeletingLastPathComponent;
    NSString *backend = _options[@"backend"] ?: [bin stringByAppendingPathComponent:@"umeshu-backend"];
    NSString *prefix = _options[@"prefix-root"] ?: @"~/Library/Application Support/Umeshu/Prefixes";
    NSString *runtime = runtimeDir(_options);
    NSDictionary *env = @{@"UMESHU_HOST_SOCKET" : socket, @"UMESHU_DISPLAY_CONFIG_FILE" : _config};
    NSMutableDictionary *settings = [@{
        @"env_overrides" : env,
        @"upscaler" : _options[@"upscaler"],
        @"scaling" : _options[@"scaling"],
        @"fast_forward_mode" : _options[@"fast-forward-toggle"] ? @"toggle" : @"hold"
    } mutableCopy];
    settings[@"prefix_id"] = _options[@"prefix-id"];
    settings[@"extra_args"] = _options[@"extra_args"];
    settings[@"executable"] = _options[@"exe"];
    settings[@"text_locale"] = locales()[_options[@"codepage"]];
    settings[@"frame_rate_cap"] = _options[@"fps"];
    NSData *json = [NSJSONSerialization dataWithJSONObject:settings options:0 error:nil];
    NSString *text = [[NSString alloc] initWithData:json encoding:NSUTF8StringEncoding];
    NSMutableDictionary *environment = [NSProcessInfo.processInfo.environment mutableCopy];
    [environment addEntriesFromDictionary:env];
    environment[@"UMESHU_RUNTIME_DIR"] = runtime;
    _task = [NSTask new];
    _task.executableURL = [NSURL fileURLWithPath:absolute(backend)];
    _task.arguments = @[
        @"launch", @"--game-dir", _options[@"game-dir"], @"--runtime-dir", runtime, @"--prefix-root",
        absolute(prefix), @"--settings-json", text
    ];
    _task.environment = environment;
    _control = [NSPipe pipe];
    fcntl(_control.fileHandleForWriting.fileDescriptor, F_SETNOSIGPIPE, 1);
    _task.standardInput = _control;
    _running = YES;
    NSTask *task = _task;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        @autoreleasepool {
            NSError *error = nil;
            int status = 1;
            if ([task launchAndReturnError:&error]) {
                [task waitUntilExit];
                status = task.terminationStatus;
            } else fprintf(stderr, "umeshu-backend: %s\n", error.localizedDescription.UTF8String);
            dispatch_async(dispatch_get_main_queue(), ^{
                self->_running = NO;
                self.status = status;
                if (self->_quitting) [NSApp replyToApplicationShouldTerminate:YES];
                else [NSApp terminate:self];
            });
        }
    });
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    [NSApp activate];
    if (![self chooseGame]) {
        [NSApp terminate:self];
        return;
    }
    uint32_t w = [_options[@"width"] unsignedIntValue], h = [_options[@"height"] unsignedIntValue];
    DisplaySettings initial;
    initial.mode = [filters() indexOfObject:_options[@"upscaler"]];
    initial.style = [styles() indexOfObject:_options[@"style"]];
    initial.dedither = [_options[@"dedither"] boolValue];
    NSUInteger scale = [scales() indexOfObject:_options[@"scaling"]];
    initial.hud = [_options[@"damage-overlay"] boolValue];
    _dir = sessionDirectory();
    _config = [_dir stringByAppendingPathComponent:@"display.conf"];
    NSString *socket = [_dir stringByAppendingPathComponent:@"host.sock"];
    _host = umeshu_macos_host_new(w, h);
    int rc = umeshu_macos_host_start_socket(_host, socket.fileSystemRepresentation, w, h, 60000);
    if (rc || ![self applyDisplay:initial] || ![self applyScaling:scale]) {
        if (rc) fprintf(stderr, "host socket: %s\n", strerror(-rc));
        _status = 1;
        [NSApp terminate:self];
        return;
    }
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, w, h)
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                    NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    _window.title = _options[@"title"] ?: [_options[@"game-dir"] lastPathComponent];
    if (_options[@"icon"]) {
        NSImage *icon = [[NSImage alloc] initWithContentsOfFile:absolute(_options[@"icon"])];
        if (icon) NSApp.applicationIconImage = icon;
    }
    _gameView = (__bridge_transfer UmeshuMetalView *)umeshu_macos_host_create_view(_host, w, h);
    _window.contentView = _gameView;
    [self controls];
    [_window center];
    [_window makeKeyAndOrderFront:self];
    [_window makeFirstResponder:_window.contentView];
    [self launch:socket];
}

- (void)applicationDidBecomeActive:(NSNotification *)note {
    if (_host) umeshu_macos_host_send_lifecycle(_host, UMESHU_LIFECYCLE_RESUME_FOREGROUND, ++_epoch);
}
- (void)applicationWillResignActive:(NSNotification *)note {
    umeshu_macos_host_release_held_inputs(_host);
    if (_host && !_quitting)
        umeshu_macos_host_send_lifecycle(_host, UMESHU_LIFECYCLE_PREPARE_BACKGROUND, ++_epoch);
}
- (void)windowDidResignKey:(NSNotification *)notification {
    [self fast:NO];
}
- (BOOL)windowShouldClose:(NSWindow *)sender {
    [NSApp terminate:self];
    return NO;
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    if (!_running) return NSTerminateNow;
    if (_quitting) return NSTerminateLater;
    NSAlert *alert = [NSAlert new];
    alert.messageText = @"Quit the game?";
    alert.informativeText = @"Any unsaved progress will be lost.";
    [alert addButtonWithTitle:@"Quit"];
    [alert addButtonWithTitle:@"Cancel"];
    umeshu_macos_host_release_held_inputs(_host);
    if ([alert runModal] != NSAlertFirstButtonReturn) return NSTerminateCancel;
    if (!_running) return NSTerminateNow;
    _quitting = YES;
    umeshu_macos_host_send_lifecycle(_host, UMESHU_LIFECYCLE_REQUEST_SHUTDOWN, ++_epoch);
    // The backend owns the Wine child, prefix lock and wineserver cleanup.
    NSError *error = nil;
    NSData *stop = [@"{\"cmd\":\"stop\"}\n" dataUsingEncoding:NSUTF8StringEncoding];
    if (![_control.fileHandleForWriting writeData:stop error:&error])
        fprintf(stderr, "backend stop: %s\n", error.localizedDescription.UTF8String);
    return NSTerminateLater;
}
- (void)applicationWillTerminate:(NSNotification *)notification {
    umeshu_macos_host_free(_host);
    _host = nullptr;
    if (_dir) [NSFileManager.defaultManager removeItemAtPath:_dir error:nil];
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
        NSApplication *app = NSApplication.sharedApplication;
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        Player *player = [Player new];
        player.options = opts;
        app.delegate = player;
        [app run];
        return player.status;
    }
}
