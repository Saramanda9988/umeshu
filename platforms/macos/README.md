# Umeshu for macOS

> Last updated: 2027-01-02 17:37 +08:00

Build on Apple Silicon with macOS 14 or later, Apple Clang, Rust and Make. The player also needs Vulkan headers from `brew install vulkan-headers` or `VULKAN_SDK/include`. Run these commands from the repository root.

```sh
make -C platforms/macos/umeshu framework
make -C platforms/macos/umeshu player-app
make -C platforms/macos/umeshu host-test
```

All products and the Cargo cache for this build are under `target/macos-platform/`. Add `RELEASE=1` for optimized Rust builds. An unset, blank or `-` value for `CODESIGN_IDENTITY` selects ad-hoc signing for local development.

## Desktop downloads

Verify the filename and SHA-256 against `SHA256SUMS.txt`. Double-click the default `.tar.xz` in Finder or run `/usr/bin/tar -xf <archive>`. Keep the extracted folder together and open `UmeshuPlayer.app` inside it. The same instructions work for older `.tar.gz` releases.

The release job produces one archive. Its `macos_archive` input accepts `xz` (default), `gz` for older clients or `zst` for clients with Zstandard. To extract a `.tar.zst`, run `zstd -dc --long=27 <archive> | /usr/bin/tar -xf -`. The XZ and Zstandard formats use a 128 MiB dictionary or window to compress similar files across architectures. All formats restore the same files.

For local builds, use the pinned Zstandard library when linking DXMT with LLVM 15. Build it for the same minimum macOS version as the runtime.

```sh
export MACOSX_DEPLOYMENT_TARGET=26.4
python3 tools/upstream.py fetch --component zstd
make -C upstream/src/zstd/lib -j3 libzstd.a
export DXMT_ZSTD_STATIC="$PWD/upstream/src/zstd/lib/libzstd.a"
```

The Wine PE bridge loads `winemetal.so` and native ARM64 DXMT uses `winemetal.dylib`. Both load one copy of the AIR converter and LLVM from `runtime/dxmt/libdxmt_airconv.dylib`. Keep the three files together. WineMetalGL remains a separate OpenGL implementation.

After `python3 tools/build_macos.py bundle`, run the following command. The packager extracts the archive and checks file hashes, modes, symlinks and code signatures before replacing the destination.

```sh
python3 tools/archive_macos.py --format xz --output target/umeshu-desktop-macos-arm64.tar.xz
```

## Runtime permissions

Host presentation uses the game's own shared buffers and a private Unix socket. Input comes from the focused view or the explicit automation controller. Neither operation needs system-wide keyboard monitoring or desktop capture.

The framework supports macOS 14 and later. The bundled ad-hoc Wine loader targets macOS 26.4 or later. All Apple Silicon builds use native 16 KiB host pages and preserve 4 KiB Windows guest pages. Standard builds without a provisioning profile use relocated shared data and a WoW64 guest window. The fixed Windows address layout requires the Apple-granted `com.apple.developer.cross-architecture-support` entitlement. A fixed-address failure at `0x7ffe0000` means the guest could not reserve its shared data page.

For formal signing, use the same `CODESIGN_IDENTITY` for Wine, the player, runtime libraries and packaging. Set `PROVISIONING_PROFILE` to the file authorizing the Wine app before running the generated build script. Only `wine.app` embeds this profile and receives the restricted entitlement. Verify Windows startup separately with `PATH="$PWD/target/macos-runtime/wine/bin:$PATH" python3 tools/verify.py wine`. The backend's `info.ready` field checks component availability. A successful `wine --version` only confirms that the loader can print a version.

Use `python3 tools/build_macos.py wine-plan` for a standard package. Without a provisioning profile, this build uses the [MetalSharp-Wine loader compatibility setting](https://github.com/metalsharp/MetalSharp-Wine/blob/7fab485ba39bce79260ac83e6035a3bc0d9ad0c9/docs/STATUS.md) to preserve `x18` across scheduling on the tested Apple M2 with macOS 27.2.1. Wine also checks the thread ABI at startup. Use `--guest-experimental` only for isolated development builds.

Keep the `.umeshu-guest-relocated` file (or `.umeshu-guest-experimental` for development builds) in the Wine installation alongside `bin` and `lib`. For a marked `wine.app` without an embedded provisioning profile, the desktop backend defaults to `UMESHU_SHARED_DATA_MODE=relocated` and `UMESHU_GUEST32_MODE=window`. This includes 64-bit programs that launch 32-bit helpers. Explicit settings take precedence. When invoking Wine outside the backend, set both variables manually. See [guest probes](../../tests/guest-probe/README.md) for tests of the default settings.

Release builds pass `--prefix-template target/prefix-template/prefix-template.tar.xz` to `tools/build_macos.py bundle`. The build specializes the common ARM64 template for macOS under `runtime/wine/prefix-template`. If the template is unavailable, the backend can run a quiet `wineboot --init` once to cache a local template for the bundled Wine version. The backend prepares a private prefix from the template and disables automatic Wine updates for managed prefixes. This keeps Wine from replacing the staged FEX translators during subsequent launches. An explicit prefix reset still triggers initialization. See [Wine verification](../../tests/guest-wine/README.md) for the thread, memory and PE probes.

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

The embedded view maps mouse and keyboard events into the game client area. Call `[window makeFirstResponder:view]` after attaching it. The view releases held keys when focus changes. For a custom fast-forward control, set `view.fastForwardHeld` and observe `view.onFastForwardChanged`. The standalone player binds Command-F to fast-forward, Command-D to frame deduplication, Command-H to the damage overlay, and Command-W to closing the game. The embedding app owns its own menu shortcuts.

For scripted input, `umeshu_macos_host_send_input_checked` returns zero on successful transport delivery, `-ENOTCONN` when no eligible window exists, and `-EAGAIN` while the session is in the background or closing. Verify the result with a subsequent game observation. The original `umeshu_macos_host_send_input` retains its best-effort behavior.

Keep the host alive until the producer stops. Call `umeshu_macos_host_free(host)` on the main thread. For an existing view or offscreen rendering, pass a dedicated content layer to `umeshu_macos_host_attach_layer`, then supply backing pixels and scale with `umeshu_macos_host_set_view_size`.

Submit complete RGBA frames or accessible nonplanar BGRA or RGBA IOSurfaces. Keep input unchanged until presentation returns. The compositor compares 8×8 tiles with adaptive passthrough, maintains four BGRA output surfaces, submits only changed frames by default, and supports de-dithering (`umeshu_macos_host_set_dedither_enabled`), retro display styles (`umeshu_macos_host_set_display_style`: `none` / `crt` / `lcd` / `warm_paper`), and cross-thread held-input release (`umeshu_macos_host_release_held_inputs` / `-[UmeshuMetalView releaseHeldInputs]`). The CPU fallback uses the same damage planner and effects. Without IOSurface services it presents a Core Graphics bitmap.

On-demand capture (`umeshu_macos_host_capture_rgba`, `umeshu_macos_host_capture_png`) reads the current composited frame (including active popups) with zero overhead when not called, returning the frame counter, dimensions and surface generation (`umeshu_macos_host_get_generation`). Opt-in manual input recording is available via `umeshu_macos_host_set_input_callback`, and strict automation input delivery via `umeshu_macos_host_send_input_checked`.

## Launch the player

Open `UmeshuPlayer.app` to choose a game, or start the executable from a launcher such as LunaBox.

```sh
player=target/macos-platform/UmeshuPlayer.app/Contents/MacOS/umeshu-player
"$player" --help
"$player" --self-test
"$player" --runtime-dir "/path/to/runtime" --game-dir "/path/to/game" \
  --exe novel.exe --prefix-id novel --codepage 932 --upscaler fsr1 --fps 60
```

By default `umeshu-player` uses host presentation (`--presentation host`), setting `UMESHU_MACOS_PRESENT=host` and `UMESHU_HOST_SOCKET` for the game session. Pass `--presentation wine` to fall back to traditional Wine-owned macOS windows (`UMESHU_MACOS_PRESENT=wine`, `UMESHU_HOST_SOCKET` unset). Game arguments can be repeated with `--arg ARG` (or `--extra-arg ARG`).

`--width` and `--height` control the initial AppKit window size in points. In interactive mode the host and backend use the startup screen’s backing pixels and maximum refresh rate. Both platforms use the landscape screen dimensions with a minimum of 1920 × 1080 pixels for automatic sizing. Headless and automation sessions default to 1920 × 1080 at 60 Hz. Use `--virtual-desktop 1280x720` to specify a size, or set `{"virtual_desktop":{"width":1280,"height":720}}` in the automation settings file. The command-line value takes precedence. The game can render at its own resolution.

Use `--no-dedup` to display each frame and `--fast-forward-mode hold` or `--fast-forward-mode toggle` to set the initial fast-forward behavior. The Game menu can change both during play.

In a DXMT host session, `--fps` sets the initial limit. The **Frame Rate Limit** submenu sends `set_fps` to the backend and updates the selection on `fps_updated`. The presets are 30, 45, 60, 90, 120 and unlimited. This setting controls the production of frames. The virtual desktop refresh rate still describes the screen.

The player launches `umeshu-backend launch ... --diagnostic-events`, forwarding raw NDJSON events (`preparing`, `launched`, `diagnostic`, `exited`) on stdout. On early backend failures before an `exited` event is emitted, stderr JSON `error.diagnostics` is parsed for structured error reporting.

The build packages the backend and display layer. The standard desktop bundle includes ARM64 Wine, FEX, DXMT and WineMetalGL. The Vulkan fallback also requires DXVK, MoltenVK and a Vulkan loader. An explicit runtime takes precedence over `UMESHU_RUNTIME_DIR`. The player also searches bundle resources and a `runtime/` beside the binary or app. With `--game-dir`, relative executables resolve inside that directory.

The Game menu and floating controls update a per-session file (`umeshu_macos_write_display_config_ex`: `upscaler`, `dedup`, `damage_overlay`, `dedither`, `style`) for `VK_LAYER_UMESHU_display`. That layer performs 2× upscaling and effects, checking settings at most once per second. The host displays the received resolution. Quitting requests a backend stop and waits for Wine cleanup.

## OpenGL

For host presentation, a package with `runtime/winemetalgl/libwinemetalgl.dylib` uses WineMetalGL by default. This applies to x86 and x64 games and to launchers that create an OpenGL context after showing a GDI window. Set `UMESHU_MACOS_OPENGL` to `apple` or `winemetalgl` in the game's `env_overrides` to select a backend. A per-game setting takes precedence over a process environment setting. Explicit WineMetalGL selection requires host presentation and a packaged core. An older runtime without the core defaults to Apple OpenGL. Apple OpenGL offers 2.1 Legacy and up to 4.1 Core. Use `--presentation wine` for a Cocoa window with Apple OpenGL. In this mode host capture and automated input report `blocked`.

Wine supplies its built-in `opengl32` and translates 32-bit addresses. The ARM64 driver uses Wine-managed pages for buffers mapped by the game. Remove any old per-game override that forces a third-party `opengl32.dll` before testing, or select a fresh prefix. The WineMetalGL backend requires neither MoltenVK nor a Windows OpenGL replacement.

WineMetalGL renders into a private Metal surface. On a back-buffer swap or a front-buffer flush the GPU finishes a BGRA frame in page-aligned memory. The driver copies and converts it to RGBA in a host slot. This synchronizes the CPU and GPU and copies one frame per submission. The Apple backend uses a CGL framebuffer and a private IOSurface. Both use the same host input and capture controls. Check the `umeshu-wgl: WineMetalGL renderer` startup line in the game session's `stderr.log` for the device and context version. A Metal compositor alone does not identify the game's renderer. Initialization failures produce `graphics_failed`. Presentation errors produce `present_failed`.

Build the ARM64 core with `python3 tools/build_macos.py winemetalgl` before packaging. On Apple Silicon, set `LLVM_MINGW` to the LLVM-MinGW installation and `BUNDLE` to the absolute directory of a built desktop package. From the repository root, run

```sh
sh tests/guest-probe/build.sh
sh tests/wgl-probe/build.sh
python3 tests/guest-probe/macos_matrix.py --defaults --groups wgl wmgl
python3 -m tools.scenarios matrix target/harness/guest-macos/matrix.json \
  --driver macos --player-bin "$BUNDLE/UmeshuPlayer.app/Contents/MacOS/umeshu-player" \
  --runtime-dir "$BUNDLE/runtime" --manifest target/harness/guest-macos/manifest.json
```

The matrix checks rendering, input, and process exit on both architectures, including a 3.1 compatibility request, immediate mode, GLSL, client arrays, buffer offsets and persistent mapping. These tests cover selected OpenGL features. They do not certify the complete OpenGL specification. Run `python3 tests/macos-host/run.py` to exercise CGL independently with simulated Win32 callbacks.

## Producer contract and frame release

Rendering inside the host view and receiving forwarded input require a producer implementing the v2 protocol on `UMESHU_HOST_SOCKET` (for example, the Umeshu macOS Wine driver under `UMESHU_MACOS_PRESENT=host`). For embedding, start the listener in a private directory and pass `UMESHU_MACOS_PRESENT=host`, `UMESHU_HOST_SOCKET` and `UMESHU_DISPLAY_CONFIG_FILE` through the backend settings' `env_overrides`.

After handshake, use the generation from `SURFACE_DELIVERED`. Register RGBA8888 slots with format 1 and one shared file descriptor. For Vulkan IOSurface slots, set `ahb_format` to `0x494F5346`, put the IOSurface ID in `stride_pixels` and attach zero descriptors. The host must already have permission to look up the surface. An ID alone grants no cross-process access.

The host advertises `UMESHU_FEATURE_FRAME_RELEASE` (`1u << 2`) in `HandshakeAck.feature_flags`. Producers that opt in by setting `UMESHU_ROLE_FLAG_FRAME_RELEASE` (`0x80000000u`) in `Handshake.client_role` have that bit stripped before normal role dispatch and receive a `SurfaceAck` (`state = UMESHU_SURFACE_ACK_FRAME_PRESENTED`, `frame_number = frame_digest`, matching `window_id` and `surface_generation`, `status_code = 0` on success/dedup or negative errno on failure/discard) after every `FRAME_PRESENT` finishes reading or is discarded (including deferred GDI timeout, replacement, slot re-registration, resize and window destruction). Legacy clients without the role flag receive no extra acks.

## Native automation protocol

The player keeps its AppKit window hidden until the host presents its first frame. Unattended automation uses the offscreen compositor and leaves the foreground app active. Manual input recording with `--record-inputs` uses a visible window when an Aqua session is available. Pass `--headless` to force offscreen rendering.

Run the player under a managed private directory `DIR` with the following command.

```sh
"$player" --automation /path/to/private/run \
  --game-dir "/path/to/game" --exe novel.exe \
  --runtime-dir "/path/to/runtime" --prefix-root "/path/to/prefixes" \
  [--arg ...]
```

- **Request / Response**: The controller atomically writes one JSON object to `DIR/request.json` (e.g. `{"id":1,"cmd":"click","x":40,"y":80}`). The player atomically claims and removes `DIR/request.json` before executing and atomically writes `DIR/response.json` with matching `id`, boolean `ok`, optional `error`, and command results. The controller deletes `DIR/response.json` after reading.
- **Supported `cmd` values**:
  - `move`, `mouse_down`, `mouse_up`, `click` (`x`, `y`, optional `button`: `"left"`/`"right"`/`"middle"` or `1..3`, optional `hold_ms` for `click`)
  - `wheel` (`x`, `y`, `delta`)
  - `key_down`, `key_up`, `key` (`code`: Windows VK `1..255`, optional `hold_ms` for `key`)
  - `text` (`text`: UTF-8 string sent as `UMESHU_INPUT_UNICODE_CHAR` scalars)
  - `capture` (atomically writes `DIR/frame.png` on demand, returns `frame`, `width`, `height`, `generation`, `path` and `source: "macos_compositor"`)
  - `stats` (returns presentation mode, `generation`, compositor frame/tile counters and `metal_active`. When `UMESHU_AUDIO_METRICS=1`, `audio_samples` and `audio_underruns` appear only when measured.)
  - `stop` (releases held inputs, sends lifecycle shutdown and stops `umeshu-backend` without prompting)

The player reads an optional `DIR/settings.json` only in automation mode. Supply a regular JSON file up to 1 MiB containing a `GameSettings` object, including any game environment overrides such as `{"env_overrides":{"WINEDEBUG":"-all"}}`. Explicit command-line options override the executable, arguments, prefix identity, display, locale and FPS settings. The player and backend own their socket, display file, runtime and storage locations. The backend reads the merged settings through `--settings-file` from a private session directory removed at shutdown. A malformed file produces `host.settings.invalid` in `result.json` before launch.

- **Session artifacts in `DIR`**:
  - `DIR/settings.json` (optional input): regular JSON object merged into backend settings (with CLI options taking precedence)
  - `DIR/events.ndjson`: raw NDJSON event stream from `umeshu-backend launch --diagnostic-events` (`preparing.log_dir` contains `stdout.log` and `stderr.log`)
  - `DIR/inputs.ndjson`: opt-in manual `UmeshuMetalView` input recording enabled via `--record-inputs DIR/inputs.ndjson`, using the same command schema plus relative `at_ms`
  - `DIR/result.json`: terminal `exited` JSON object containing `exit_code`, `abnormal`, and `diagnostics` (populated from stdout `exited` or parsed from stderr `error.diagnostics` on early failure)

## Verification

With the Wine submodule initialized, `python3 tests/macos-host/run.py` builds the framework and tests the macdrv socket, GDI updates, input and buffer releases across processes. This test uses synthetic GDI pixels and Win32 callbacks. It records PNG frames under `target/harness`. The same test runs as part of `host-test`.

`host-test` checks the compositor, frame release acks, on-demand capture, input mapping/recording, v2 transport, presentation modes, diagnostic forwarding and the automation protocol. Restricted environments may use connected Unix socket pairs and report skipped IOSurface or named-socket checks. On a GPU host, verify that the self-test JSON reports `iosurface: true` and `metal_active: 1`.

```sh
codesign -v target/macos-platform/UmeshuPlayer.app
make -C platforms/macos/umeshu clean
```
