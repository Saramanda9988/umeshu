# Umeshu

> Plum wine — a flavor of Wine.

> [!IMPORTANT]
> Umeshu is under active development. APIs, configuration formats and supported games may change without notice.

Umeshu is a Windows compatibility layer tuned for visual novels (galgames) and lightweight 2D/3D games, in the spirit of Proton: it builds on a dedicated Wine fork (`upstream/wine` submodule) and integrates FEX, DXVK (including an ARM64 native DXVK Unix backend for 32-bit x86 games), Mesa Zink (native OpenGL-on-Vulkan), and cnc-ddraw at pinned upstream versions, generating a deterministic launch plan for each game. It targets 32-bit x86 and 64-bit x86-64 Windows games on Android, Linux and macOS, with Android support focused on ARM64 devices with Qualcomm Snapdragon SoCs and Adreno GPUs.

## Features

- **Ready to play**: no Wine desktop, file manager or container setup; launching a game takes you straight into it
- **Low power**: dirty-region presentation, frame-rate throttling, user-space sync (`umeshu-sync`) to cut multi-process overhead, and native ARM64 audio/MIDI/video/graphics acceleration
- **Built for game managers**: loaded as a runtime plugin by game managers and launchers, driven by a structured launch plan and declarative overrides, with stable C ABI headers
- **Launch lifecycle hooks**: modify the environment before and after launch; Umeshu adapts to all kinds of fan translation patches rather than individual games
- **Locale, fonts and disc images**: per-game code page and region, font mapping, and disc image detection

## How it works

```mermaid
flowchart TB
    subgraph Managers["1. Game Managers"]
        M1["LunaBox Mobile (Flutter plugin -> AAR)"]
        M2["3rd-Party Android Managers (AIDL -> Plugin APK)"]
        M3["Desktop Managers (Linux / macOS -> NDJSON)"]
    end

    subgraph Hosts["2. Platform Hosts & Lifecycle Hooks"]
        AH["Android Host (platforms/android/umeshu) · Kotlin AAR, UmeshuHooks & host_jni"]
        DH["Desktop Backend (umeshu-cli) · umeshu-backend & Host Wine"]
    end

    subgraph Core["3. Shared Rust Core (crates/)"]
        P["umeshu-profile · Scan GameFacts & GameSettings"]
        L["umeshu-launch · Build & Validate LaunchPlan + LaunchOverrides"]
        H["umeshu-host · PrefixStore, Offline Registry, Template & Staging"]
        P --> L --> H
    end

    subgraph Guest["4. Isolated Wine Game Process (No JVM)"]
        W["Wine (upstream/wine) + FEX (WoW64 x86 / ARM64EC x64)"]
        G2D["2D · GDI / cnc-ddraw (4-slot SHM dirty regions)"]
        GD3D["D3D8-11 · DXVK / dxvk-native + vk_loader (Turnip / Vulkan)"]
        GGL["OpenGL · umeshu-gl + Mesa Zink (Vulkan)"]
        NAT["Native Acceleration · umeshu-sync, audio, midi, media & FFmpeg"]
        W --> G2D
        W --> GD3D
        W --> GGL
        W --- NAT
    end

    M1 --> AH
    M2 --> AH
    M3 --> DH

    AH -->|"JNI / C ABI"| P
    AH -->|"JNI / C ABI"| H
    DH --> P
    DH --> H

    H -->|"Prepared Wine prefix + LaunchPlan"| W
    AH <-->|"umeshu-protocol v2 socket (input, lifecycle, surface)"| W
    G2D -->|"ANativeWindow"| AH
    GD3D -->|"Linear AHB -> ASurfaceControl"| AH
    GGL -->|"Linear AHB -> ASurfaceControl"| AH
```

## Repository layout

| Path | Purpose |
| --- | --- |
| `crates/umeshu-profile` | Game fingerprinting, PE bitness, translation patch detection and versioned user settings |
| `crates/umeshu-launch` | Combines game facts, user settings and device capabilities into a validated `LaunchPlan`, plus `LaunchOverrides` and `SettingsSchema` |
| `crates/umeshu-host` | Cross-platform host core & C ABI: viewport/touch mapping, session control, `PrefixStore`, offline Wine v2 registry patching, prefix template/staging ops and shared module symlinking |
| `crates/umeshu-cli` | Desktop backend executable `umeshu-backend` (CLI + NDJSON `serve`) for Linux and macOS game managers |
| `crates/umeshu-protocol` | v2 control messages between the game process and the host, with matching C headers |
| `crates/umeshu-sync` | Zero-allocation user-space `ntsync` implementation (`memfd` + futex) |
| `crates/umeshu-audio` | Native DirectSound mixing, NEON resampling and normalization |
| `crates/umeshu-midi` | Native SoundFont MIDI synthesis (`TimGM6mb.sf2`) for winmm and DirectMusic |
| `crates/umeshu-media` | Native ARM64 video decoding (`AMediaCodec` / zero-copy AHB) and color conversion |
| `crates/umeshu-gl` | Native ARM64 OpenGL (EGL/Mesa Zink) bridge, WGL context state machine and frame pacer |
| `dxvk-native/` | In-process 32-bit x86 COM proxies (`d3d8`–`d3d11`, `dxgi`) and ARM64 native DXVK Unix backend |
| `platforms/android/umeshu/` | All-in-one Android runtime library `:umeshu` (`io.umeshu:umeshu-runtime`): thin Kotlin AAR shell, hooks, AIDL contracts, process-separated C++ (`cpp/host/`, `cpp/vk_loader/`, `cpp/probe/`), native `.so` libs and embedded runtime bundle |
| `apps/plugin-android/` | Self-contained Android backend APK `:plugin-android` (`io.umeshu.plugin`) for third-party game managers |
| `apps/mobile/` | Android sample app `:mobile` (`io.umeshu.mobile`), the first consumer of the runtime API |
| `bindings/flutter/umeshu/` | Flutter plugin `umeshu` that calls the runtime AAR and launches the shared game Activity; iOS reports unsupported |
| `bindings/react-native/umeshu/` | React Native Nitro Module `react-native-umeshu` (`react-native-nitro-modules` + Nitrogen) wrapping the Android runtime AAR; iOS reports unsupported |
| `bindings/mygo/umeshu/` | Zero-CGO Go & [MyGo](https://github.com/egoist/mygo) binding covering desktop `umeshu-backend` NDJSON supervision, MyGo mobile Android plugin (`mygo-plugin.json`), and MyGo web frontend IPC (`@umeshu/mygo`) |
| `tests/` | x86/x64 PE console probes, Win32 GDI & DXVK probes, MIDI probe and Python verification unit tests |
| `tools/` | Host verification, Android build, Wine pruning, prefix template and upstream source management scripts |
| `upstream/` | `upstream/wine` Git submodule (Umeshu Wine fork) plus pinned upstream versions (`versions.toml`) and patches for Mesa, FFmpeg, DXVK and other components |
| `docs/` | Architecture design, plugin integration guide, milestones and acceptance methods |

## Development

Host checks run on macOS or Linux and require Python 3, Rust, Clippy and a system C compiler. They cover workspace builds, lints, Rust tests, `dxvk-native` host tests, Python checks, and C11 header verification against `umeshu-protocol` and `umeshu-host`.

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
