# Umeshu for macOS

> Last updated: 2026-12-29 01:55 +08:00

Build on Apple Silicon with macOS 14 or later, Apple Clang, Rust and Make. The player also needs Vulkan headers from `brew install vulkan-headers` or `VULKAN_SDK/include`. Run these commands from the repository root.

```sh
make -C platforms/macos/umeshu framework
make -C platforms/macos/umeshu player-app
make -C platforms/macos/umeshu host-test
```

All products and the Cargo cache for this build are under `target/macos-platform/`. Add `RELEASE=1` for optimized Rust builds. The app is ad-hoc signed for local testing.

## Embed the framework

Copy `UmeshuRuntime.framework`, `libumeshu_host.dylib` and `libumeshu_display.dylib` together into the app's `Contents/Frameworks/`. Preserve framework symlinks, link UmeshuRuntime and include `@executable_path/../Frameworks` in the app's runpaths.

```objc
#import <UmeshuRuntime/umeshu_macos.h>

UmeshuMacHost *host = umeshu_macos_host_new(1280, 720);
UmeshuMetalView *view = (__bridge_transfer UmeshuMetalView *)
    umeshu_macos_host_create_view(host, 960, 600);
window.contentView = view;
[window makeFirstResponder:view];
```

Keep the host alive until the producer stops. Call `umeshu_macos_host_free(host)` on the main thread. For an existing view or offscreen rendering, pass a dedicated content layer to `umeshu_macos_host_attach_layer`, then supply backing pixels and scale with `umeshu_macos_host_set_view_size`.

Submit complete RGBA frames or accessible nonplanar BGRA or RGBA IOSurfaces. Keep input unchanged until presentation returns. The compositor compares 8×8 tiles with adaptive passthrough, maintains four BGRA output surfaces, submits only changed frames by default, and supports de-dithering (`umeshu_macos_host_set_dedither_enabled`), retro display styles (`umeshu_macos_host_set_display_style`: `none` / `crt` / `lcd` / `warm_paper`), and cross-thread held-input release (`umeshu_macos_host_release_held_inputs` / `-[UmeshuMetalView releaseHeldInputs]`). The CPU fallback uses the same damage planner and effects. Without IOSurface services it presents a Core Graphics bitmap.

## Launch the player

Open `UmeshuPlayer.app` to choose a game, or start the executable from a launcher such as LunaBox.

```sh
player=target/macos-platform/UmeshuPlayer.app/Contents/MacOS/umeshu-player
"$player" --help
"$player" --self-test
"$player" --runtime-dir "/path/to/runtime" --game-dir "/path/to/game" \
  --exe novel.exe --prefix-id novel --codepage 932 --upscaler fsr1 --fps 60
```

The build packages the backend and display layer. Supply a complete ARM64 Wine, FEX, DXVK and MoltenVK runtime with its own `display/` directory for games. An explicit runtime takes precedence over `UMESHU_RUNTIME_DIR`. The player also searches bundle resources and a `runtime/` beside the binary or app. With `--game-dir`, relative executables resolve inside that directory.

The Game menu and floating controls update a per-session file (`umeshu_macos_write_display_config_ex`: `upscaler`, `dedup`, `damage_overlay`, `dedither`, `style`) for `VK_LAYER_UMESHU_display`. That layer performs 2× upscaling and effects, checking settings at most once per second. The host displays the received resolution. Quitting requests a backend stop and waits for Wine cleanup.

## Producer contract and verification

The stock macOS Wine driver owns its windows. Rendering inside the host view and receiving forwarded input require a producer that implements the v2 protocol on `UMESHU_HOST_SOCKET`. For embedding, start the listener in a private directory and pass the socket and `UMESHU_DISPLAY_CONFIG_FILE` through the backend settings' `env_overrides`.

After handshake, use the generation from `SURFACE_DELIVERED`. Register RGBA8888 slots with format 1 and one shared file descriptor. For Vulkan IOSurface slots, set `ahb_format` to `0x494F5346`, put the IOSurface ID in `stride_pixels` and attach zero descriptors. The host must already have permission to look up the surface. An ID alone grants no cross-process access.

`host-test` checks the compositor, input mapping, v2 transport and player CLI. Restricted environments may use connected Unix socket pairs and report skipped IOSurface checks. On a GPU host, verify that the self-test JSON reports `iosurface: true` and `metal_active: 1`.

```sh
codesign -v target/macos-platform/UmeshuPlayer.app
make -C platforms/macos/umeshu clean
```
