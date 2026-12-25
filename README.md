<h1 align="center">
  <img src="public/hero.webp" width="100%" alt="Umeshu — Run x86/x64 Windows games directly on ARM64 platforms, optimized for visual novels and similar games.">
</h1>

<p align="center"><em>Plum wine — a flavor of Wine.</em></p>

> The character appearing in the picture is Takahara Umi from the game "Summer Pockets"

Umeshu is a ready-to-play, Proton-like compatibility layer built on Wine and FEX for game managers and launchers (currently supporting Android and Apple Silicon macOS). Point your launcher at a game folder and play straight away—no Wine desktop, container setup, or manual environment wiring.

Umeshu focuses on two core goals:

1. **Faithful Windows behavior for fan translations**: faithfully reproduce the native Windows behaviors that fan translation patches depend on, adapting to patches broadly rather than hardcoding fixes for individual games.
2. **Low power for long mobile sessions**: keep power draw and heat as low as possible on mobile devices so visual novels and similar games remain comfortable for extended play.

> [!NOTE]
> Umeshu is under active development. APIs, settings and game compatibility may change.

## Features

- **Ready to play**: no Wine desktop, file manager or container setup; launching a game takes you straight into it
- **Patch-friendly Windows compatibility**: per-game code page and region, font mapping, disc image detection, and launch lifecycle hooks for all kinds of fan translation patches
- **Low power**: dirty-region presentation, idle-frame skipping, frame-rate throttling, user-space sync (`umeshu-sync`) to cut multi-process overhead, and native ARM64 audio/MIDI/video/graphics acceleration
- **Built for game managers**: loaded as an embedded runtime or standalone plugin by game managers and launchers, driven by a structured launch plan and declarative overrides, with stable C ABI headers

## Platforms

| Platform | Target | Runtime |
| --- | --- | --- |
| Android 13+ | ARM64 Snapdragon devices with Adreno GPUs | Bundled Wine and FEX |
| macOS | Apple Silicon ARM64 | Bundled Wine, FEX, MoltenVK & `umeshu-display` |

On Android, Umeshu skips unchanged GDI frames while you read. It also supports DirectDraw through cnc-ddraw, Direct3D through DXVK and OpenGL through Mesa Zink.

## Integrate with a launcher

[Releases](https://github.com/Saramanda9988/umeshu/releases) use **Sea** for beta builds and **Umi** for stable builds.

### Android

Embed the [runtime AAR](platforms/android/umeshu/) as the [sample app](apps/mobile/) does, or connect to the [standalone plugin](apps/plugin-android/) over AIDL.

The Android host presents game frames in a `SurfaceView`, using `ASurfaceControl` to submit `AHardwareBuffer` images.

### macOS (Apple Silicon)

Embed [UmeshuRuntime.framework](platforms/macos/umeshu/) (`UmeshuMetalView` via C ABI), launch `UmeshuPlayer.app` as a standalone plugin, or drive the bundled runtime through `umeshu-backend` (CLI / NDJSON).

No system Wine or Rosetta is required. See [macOS builds](platforms/macos/README.md) and the [launcher integration guide](docs/outter/plugin-integration.md#3-桌面端后端插件接入lunabox-桌面端--macos-apple-silicon) for bundle layout, runtime options and CLI usage.

### Bindings and guides

[Flutter](bindings/flutter/umeshu/) · [React Native](bindings/react-native/umeshu/) · [Go and MyGo](bindings/mygo/umeshu/)

Guides · [Launcher integration (ZH)](docs/outter/plugin-integration.md) · [Runtime design (ZH)](docs/outter/design.md) · [Android builds (ZH)](platforms/android/README.md) · [macOS builds](platforms/macos/README.md)

## Development

Run the host checks with Python 3.11+, Rust with Clippy, Make, and C and C++ compilers. CI tests macOS and Ubuntu Linux. On macOS, the harness also runs the native compositor tests when the platform Makefile is present. Install Vulkan headers with `brew install vulkan-headers` for the player build.

```sh
python3 tools/verify.py host
```

The separate `python3 tools/verify.py wine` probe checks x86 and x64 builds of `cmd.exe` in a temporary prefix. It looks up `wine` and `wineserver` on `PATH`, so put the bundle’s `wine/bin/` first when testing it. Both suites save reports and logs under `target/harness/`.

## License

[AGPL-3.0](LICENSE) · [Third-party versions and licenses](upstream/versions.toml)
