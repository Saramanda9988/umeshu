# Umeshu

> Plum wine — a flavor of Wine.

> [!IMPORTANT]
> Umeshu is under active development. APIs, configuration formats and supported games may change without notice.

Umeshu is a Windows compatibility layer tuned for visual novels (galgames) and lightweight 2D games, in the spirit of Proton: it builds on a dedicated Wine fork (`upstream/wine` submodule) and integrates FEX, DXVK and cnc-ddraw at pinned upstream versions, generating a launch plan for each game. It targets 32-bit x86 and 64-bit x86-64 Windows games on Android, Linux and macOS, with Android support focused on ARM64 devices with Qualcomm Snapdragon SoCs and Adreno GPUs.

## Features

- **Ready to play**: no Wine desktop, file manager or container setup; launching a game takes you straight into it
- **Low power**: dirty-region presentation, frame-rate throttling, user-space sync to cut multi-process overhead, and native audio/video playback
- **Built for game managers**: loaded as a runtime plugin by game managers and launchers, driven by a structured launch plan, with stable C ABI headers
- **Launch lifecycle hooks**: modify the environment before and after launch; Umeshu adapts to all kinds of fan translation patches rather than individual games
- **Locale, fonts and disc images**: per-game code page and region, font mapping, and disc image detection

## How it works

```mermaid
flowchart LR
    M["Game manager"] -->|"detect / plan / launch / hooks"| R["Umeshu runtime"]
    R -->|"LaunchPlan"| W["Wine + FEX + DXVK / cnc-ddraw"]
    W -->|"dirty regions / swapchain"| V["Host game view"]
```

## Repository layout

| Path | Purpose |
| --- | --- |
| `crates/umeshu-profile` | Game fingerprinting, PE bitness, translation patch detection and user settings |
| `crates/umeshu-launch` | Combines game facts, user settings and device capabilities into a validated launch plan |
| `crates/umeshu-cli` | Desktop backend executable `umeshu-backend` for Linux and macOS game managers |
| `crates/umeshu-host` | Host sessions, viewport scaling and touch coordinates |
| `crates/umeshu-protocol` | Messages between the game process and the host, with matching C headers |
| `crates/umeshu-sync` | User-space ntsync implementation |
| `crates/umeshu-audio` | Native DirectSound mixing, resampling and normalization |
| `crates/umeshu-midi` | Native SoundFont MIDI synthesis for winmm and DirectMusic |
| `crates/umeshu-media` | Native ARM64 video decoding and color conversion |
| `crates/umeshu-wsi` | Early shared-buffer presentation experiment, no longer in the production path |
| `android/umeshu/` | Android runtime library `:umeshu`: Kotlin AAR, hook interfaces, JNI bridge and Vulkan presentation |
| `android/umeshu-wine-native/` | Optional Android AAR containing the Wine Unix executables and native dependencies |
| `apps/plugin-android/` | Standalone Android backend APK `:plugin-android` (`io.umeshu.plugin`) for third-party game managers |
| `bindings/flutter/umeshu/` | Flutter plugin `umeshu` that calls the runtime AAR and launches the shared game Activity; iOS reports unsupported |
| `apps/mobile/` | Android sample app `:mobile` (`io.umeshu.mobile`), the first consumer of the runtime API |
| `tests/` | x86 and x64 console probes and a Win32 GDI window probe |
| `tools/` | Host verification, Android build and upstream source management scripts |
| `upstream/` | `upstream/wine` Git submodule (Umeshu Wine fork) plus pinned upstream versions (`versions.toml`) and patches for Mesa and other components |
| `docs/` | Design, milestones and acceptance methods |

## Plugin & Manager Integration

LunaBox Mobile embeds the runtime AAR through the Flutter plugin in `bindings/flutter/umeshu`. Third-party Android managers discover and bind the standalone plugin APK. LunaBox Desktop runs `umeshu-backend` over NDJSON on Linux and macOS. [Plugin integration guide](docs/plugin-integration.md)

## Development

Host checks run on macOS or Linux and require Python 3, Rust, Clippy and a system C compiler. They cover workspace builds, lints, Rust tests, and a test that encodes a handshake with the public C header and decodes it in Rust.

```sh
python3 tools/verify.py host
```

If a desktop Wine and wineserver supporting both x86 and x64 are available, you can also verify both execution environments in a temporary prefix.

```sh
python3 tools/verify.py wine
```

Each run prints the location of its `result.json`; the report directory keeps the stdout and stderr of every command. The exit code is 0 on success, 1 on assertion failure, command error or timeout, and 2 when a required command is missing. The Linux and macOS GitHub Actions jobs use the same host check entry point.

## License

Umeshu is licensed under [AGPL-3.0](LICENSE). Component versions and licenses are listed in the [upstream manifest](upstream/versions.toml).
