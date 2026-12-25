<h1 align="center">
  <img src="public/hero.webp" width="100%" alt="Umeshu — Run x86 and x64 Windows games on ARM64 platforms, optimized for visual novels and similar games.">
</h1>

<p align="center"><em>Plum wine — a flavor of Wine.</em></p>

> The character appearing in the picture is Takahara Umi from the game "Summer Pockets"

Umeshu is a Wine-based runtime for x86 and x64 Windows games on Android, Linux and macOS. It focuses on visual novels and lightweight 2D and 3D games.

Point your launcher at a game folder. Umeshu finds the executable, prepares a separate Wine environment and opens the game. Per-game settings let you adjust text encoding, fonts and launch options for fan translations.

> [!NOTE]
> Umeshu is under active development. APIs, settings and game compatibility may change.

## Features

- **Ready to play**: no Wine desktop, file manager or container setup; launching a game takes you straight into it
- **Low power**: dirty-region presentation, frame-rate throttling, user-space sync (`umeshu-sync`) to cut multi-process overhead, and native ARM64 audio/MIDI/video/graphics acceleration
- **Built for game managers**: loaded as a runtime plugin by game managers and launchers, driven by a structured launch plan and declarative overrides, with stable C ABI headers
- **Launch lifecycle hooks**: modify the environment before and after launch; Umeshu adapts to all kinds of fan translation patches rather than individual games
- **Locale, fonts and disc images**: per-game code page and region, font mapping, and disc image detection

## Platforms

| Platform | Target | Runtime |
| --- | --- | --- |
| Android 13+ | ARM64, primarily Snapdragon devices with Adreno GPUs | Bundled Wine and FEX |
| Linux | x86-64 | System Wine |
| macOS | Apple silicon, under testing | Locally installed Wine |

On Android, Umeshu skips unchanged GDI frames while you read. It also supports DirectDraw through cnc-ddraw, Direct3D through DXVK and OpenGL through Mesa Zink.

## Integrate with a launcher

[Releases](https://github.com/Saramanda9988/umeshu/releases) use **Sea** for beta builds and **Umi** for stable builds.

### Android

Embed the [runtime AAR](platforms/android/umeshu/) as the [sample app](apps/mobile/) does, or connect to the [standalone plugin](apps/plugin-android/) over AIDL.

### Linux and macOS

Install Wine and `wineserver` for the game architectures you need. From the repository root, build the backend, check its configuration and inspect a game folder.

```sh
cargo build -p umeshu-cli
./target/debug/umeshu-backend info
./target/debug/umeshu-backend detect "/path/to/game"
```

For a persistent connection, run `umeshu-backend serve` and exchange newline-delimited JSON with the backend.

### Bindings and guides

[Flutter](bindings/flutter/umeshu/) · [React Native](bindings/react-native/umeshu/) · [Go and MyGo](bindings/mygo/umeshu/)

Guides in Chinese · [Launcher integration](docs/plugin-integration.md) · [Android builds](platforms/android/README.md) · [Runtime design](docs/design.md) · [Roadmap](docs/stage.md)

## Development

Run the host checks on Linux or macOS with Python 3.11+, Rust with Clippy, Make, and compilers for C and C++.

```sh
python3 tools/verify.py host
```

Run `python3 tools/verify.py wine` to test x86 and x64 in a temporary Wine environment. Both suites save reports and logs under `target/harness/`.

## License

[AGPL-3.0](LICENSE) · [Third-party versions and licenses](upstream/versions.toml)
