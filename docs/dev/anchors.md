# 关键文件落点（Anchors）

> 最后更新：2027-01-03 00:12 +08:00
> 路径均相对仓库根目录。先查本表定位职责，再读对应领域规范与源码。

## Rust Workspace（`crates/`）

| 职责 | 路径 | 所属领域规范 |
| --- | --- | --- |
| Workspace 依赖、lints 与 release profile | `Cargo.toml` | [workflow.md](workflow.md) |
| 游戏目录扫描、PE/版本资源/引擎/封包/编码/光盘镜像识别、配置迁移 | `crates/umeshu-profile/src/`（`detect.rs`、`engine.rs`、`version_resource.rs`、`types.rs`、`migrate.rs`） | [core-and-host.md](core-and-host.md) |
| 统一字体解析（SFNT/TTC）、Windows/VN/Unity 别名目录、轻量 TTC 虚拟别名合成与字体注册表规划 | `crates/umeshu-font/src/`（`sfnt.rs`、`catalog.rs`、`ttc.rs`、`plan.rs`） | [core-and-host.md](core-and-host.md) |
| 跨平台启动规划、图形通路、字体/区域/驱动适配、覆盖合并、校验与 Schema | `crates/umeshu-launch/src/`（`lib.rs`、`graphics/`、`fonts.rs`、`locale.rs`、`overrides.rs`、`validate.rs`、`schema.rs`） | [core-and-host.md](core-and-host.md) |
| 宿主会话、视口/触控几何、结构化诊断接收与归类、`PrefixStore`、离线注册表、模板/暂存、共享模块链接、受管光盘挂载与 GM.DLS | `crates/umeshu-host/src/`（`session.rs`、`geometry.rs`、`diagnostics.rs`、`diagnostic_wire.rs`、`prefix_store.rs`、`wine_registry.rs`、`prefix_ops.rs`、`prefix_links.rs`、`disc_image.rs`、`gm_dls.rs`、`transport.rs`、`paths.rs`） | [core-and-host.md](core-and-host.md) |
| 宿主 C ABI 头文件（含 `umeshu_host_diagnostics_{open,read}`） | `crates/umeshu-host/include/umeshu_host.h` | [core-and-host.md](core-and-host.md) |
| macOS 桌面后端 CLI 与 NDJSON 常驻服务（`umeshu-backend`，含 `--diagnostic-events` 与结构化诊断输出） | `crates/umeshu-cli/src/`（`main.rs`、`rpc.rs`、`runner.rs`、`probe.rs`、`store.rs`、`overrides.rs`、`registry.rs`） | [core-and-host.md](core-and-host.md) |
| 客体地址转换、实例代次、共享页分类与双实例测试 | `crates/umeshu-guest/src/lib.rs`、`crates/umeshu-guest/include/umeshu_guest.h`、`upstream/wine/include/umeshu_guest.h`、`crates/umeshu-guest/tests/` | [protocol-and-inproc.md](protocol-and-inproc.md) |
| 32 位 Direct3D 客体指针、纹理映射和缓冲区锁定 | `crates/umeshu-guest/include/umeshu_guest_bridge.hpp`、`umeshu_guest_d3d8.hpp`、`umeshu_guest_d3d8_tokens.h`、`umeshu_guest_d3d10.hpp`、`crates/umeshu-guest/tests/d3d_dispatch.cpp` | [graphics-and-display.md](graphics-and-display.md) |
| 跨进程 v2 线协议（含 `UMESHU_FEATURE_FRAME_RELEASE`）与独立结构化诊断数据报协议（Rust + C/C++ 头文件 + 握手与 Wine 镜像同步测试） | `crates/umeshu-protocol/src/`（`lib.rs`、`diagnostic.rs`）、`crates/umeshu-protocol/include/`（`umeshu_protocol.h`、`umeshu_diagnostic.h`、`umeshu_diagnostic_unix.h`、`umeshu_diagnostic_d3d.hpp`）、`crates/umeshu-protocol/tests/c_handshake.rs` | [protocol-and-inproc.md](protocol-and-inproc.md) |
| 零堆分配跨进程用户态 `ntsync` 与共享内存一次性等待定时器（ABI v2：`memfd` + futex） | `crates/umeshu-sync/src/`（含 `timer.rs`）、`crates/umeshu-sync/include/umeshu_sync.h`、`crates/umeshu-sync/tests/timer_abi.{c,rs}` | [protocol-and-inproc.md](protocol-and-inproc.md) |
| 原生 DirectSound 混音、NEON 重采样与归一化 | `crates/umeshu-audio/src/`、`crates/umeshu-audio/include/umeshu_audio.h` | [protocol-and-inproc.md](protocol-and-inproc.md) |
| 原生 SoundFont MIDI 合成（OxiSynth + 有界队列） | `crates/umeshu-midi/src/`、`crates/umeshu-midi/include/umeshu_midi.h` | [protocol-and-inproc.md](protocol-and-inproc.md) |
| 原生 ARM64 视频解码（`AMediaCodec`/AHB）与 NEON 色彩转换 | `crates/umeshu-media/src/`（含 `color.rs`）、`crates/umeshu-media/include/umeshu_media.h` | [protocol-and-inproc.md](protocol-and-inproc.md) |
| 8×8 分块变化跟踪、多区域脏区债务、去抖动/复古风格着色器、Vulkan 显示核心、Present Layer 与 macOS 宿主呈现共享发送器/离屏交换链 | `crates/umeshu-display/src/`、`crates/umeshu-display/shaders/`、`crates/umeshu-display/cpp/`（含共享的 `frame_pacer.hpp`、`damage_regions.hpp`、`macos_frame_sender.hpp`、`macos_host_present.hpp`、`umeshu_vk_layer.cpp`）、`crates/umeshu-display/include/umeshu_display.h` | [graphics-and-display.md](graphics-and-display.md) |
| Android 原生 ARM64 OpenGL（EGL/Zink）桥接、WGL 状态机与帧率控制 | `crates/umeshu-gl/src/`、`crates/umeshu-gl/include/umeshu_gl.h` | [graphics-and-display.md](graphics-and-display.md) |
| macOS WineMetalGL 与 Apple OpenGL 离屏呈现、WGL 测试 | `upstream/wine/dlls/win32u/opengl.c`、`upstream/wine/dlls/winemac.drv/`（`opengl.c`、`umeshu_opengl.c`、`umeshu_wmgl.c`、`umeshu_host.c`）、`tests/macos-host/cgl.c`、`tests/wgl-probe/build.sh`、`tests/scenarios/wgl_swap_*.json` | [platforms-and-bindings.md](platforms-and-bindings.md) |
| 32 位 x86 D3D8–D3D11/DXGI/Direct2D 互操作 COM 代理、Wine builtin PE 桥接与 ARM64 原生 DXVK Unix 后端 | `crates/umeshu-dxvk/`（`src/lib.rs`、`include/`、`pe/`、`unix/`、`tests/`） | [graphics-and-display.md](graphics-and-display.md) |
| macOS ARM64 原生 DXMT 绑定（32 位 x86 D3D8–D3D11/DXGI/Direct2D COM 代理、`dxmt_native.dll`、原生 DXMT 动态库与独立测试后端、宿主呈现与 `test_host_present_e2e`） | `crates/umeshu-dxmt/`（`src/lib.rs`、`include/`、`pe/`、`unix/`、`tests/`） | [graphics-and-display.md](graphics-and-display.md) |

## 平台宿主

| 职责 | 路径 | 所属领域规范 |
| --- | --- | --- |
| Android 运行时 AAR Kotlin API 壳、会话、结构化诊断收集（`DiagnosticCollector.kt`）、钩子、视图与输入控制 | `platforms/android/umeshu/src/main/kotlin/io/umeshu/runtime/` | [platforms-and-bindings.md](platforms-and-bindings.md) |
| Android AIDL 契约（Surface 交付与插件服务） | `platforms/android/umeshu/src/main/aidl/io/umeshu/runtime/` | [platforms-and-bindings.md](platforms-and-bindings.md) |
| Android 宿主 JNI、Vulkan 呈现适配器与 zstd 包流解码 | `platforms/android/umeshu/src/main/cpp/host/`、`.../java/io/umeshu/runtime/BundleInputStream.java` | [platforms-and-bindings.md](platforms-and-bindings.md) |
| Android 游戏进程内 Vulkan ICD 加载器与 WSI 垫片 | `platforms/android/umeshu/src/main/cpp/vk_loader/umeshu_vk_loader.cpp` | [graphics-and-display.md](graphics-and-display.md) |
| Android 原生执行探针 | `platforms/android/umeshu/src/main/cpp/probe/exec_probe_main.c` | [platforms-and-bindings.md](platforms-and-bindings.md) |
| macOS 嵌入式 Framework（C ABI + `UmeshuMetalView`，含按需截图/输入录制）、合成器与独立播放器（`--presentation` / `--automation`） | `platforms/macos/umeshu/`（`include/umeshu_macos.h`、`src/`、`tests/`、`Makefile`） | [platforms-and-bindings.md](platforms-and-bindings.md) |
| Android 验证示例应用（含仅 Debug 构建的 `src/debug/` `AutomationActivity` 与 `src/testDebug/`）与独立 AIDL 插件 APK | `apps/mobile/`、`apps/plugin-android/` | [platforms-and-bindings.md](platforms-and-bindings.md) |
| 外部框架语言绑定（Flutter / MyGo / React Native） | `bindings/flutter/umeshu/`、`bindings/mygo/umeshu/`、`bindings/react-native/umeshu/` | [platforms-and-bindings.md](platforms-and-bindings.md) |

## 上游、工具链与测试

| 职责 | 路径 | 所属领域规范 |
| --- | --- | --- |
| Wine、Mesa、DXMT 与 WineMetalGL fork 子模块（`umeshu-12.0` 含共享 `umeshu_bridge.h`、`winemac.drv/umeshu_host.c`、诊断头文件与 `wine_arm64_entitlements.plist`；`umeshu-26.3.0`；`umeshu-0.81` 含 `winemetal/unix/umeshu_host_present.{h,cpp}`，WineMetalGL 的 `main` 分支含 `include/winemetalgl/driver.h`） | `upstream/wine`、`upstream/mesa`、`upstream/dxmt`、`upstream/winemetalgl` | [upstream-and-build.md](upstream-and-build.md) |
| 上游组件版本、提交号、校验和与许可清单 | `upstream/versions.toml` | [upstream-and-build.md](upstream-and-build.md) |
| 上游补丁目录（FEX / DXVK / FreeType / FFmpeg 等，含 FEX 诊断补丁） | `upstream/<名称>/patches/` | [upstream-and-build.md](upstream-and-build.md) |
| 宿主、Wine 与场景自动化统一验证入口、DXVK↔DXMT 对齐评测工具 | `tools/verify.py`、`tools/eval_dxmt_parity.py` | [workflow.md](workflow.md) |
| 跨平台场景自动化、视觉对比、结构化诊断断言、矩阵、基线与性能评测框架 | `tools/scenarios/`（详见 `tools/scenarios/README.md`） | [workflow.md](workflow.md) |
| macOS 共享 AIR 编译器、桌面归档与发布验证 | `tools/dxmt_airconv.py`、`tools/archive_macos.py`、`tests/test_runtime_builds.py`、`tests/test_archive_macos.py` | [upstream-and-build.md](upstream-and-build.md) |
| Android 运行时文件排序、压缩与流式解码验证 | `tools/build_android.py`、`tests/test_android_bundle.py`、`tests/runtime-bundle/BundleStreamTest.java` | [upstream-and-build.md](upstream-and-build.md) |
| Android 与 macOS 共用的基础前缀模板、构建和打包（含 `build_macos.py fex`、`build_macos.py winemetalgl` 与代码签名校验）、共享 FFmpeg 配置与设备报告采集脚本 | `tools/build_android.py`、`tools/build_macos.py`、`tools/build_prefix_template.py`、`tools/ffmpeg_config.py` | [upstream-and-build.md](upstream-and-build.md) |
| 上游拉取与 pin 校验、Wine 裁剪与 NLS 同步、着色器编译生成 | `tools/upstream.py`、`tools/wine_prune.py`、`tools/compile_display_shaders.py` | [upstream-and-build.md](upstream-and-build.md) |
| 真机差异对比与 PC 只读游戏串流调试工具 | `tools/diff_compare.py`、`tools/pc_game_bridge.py` | [workflow.md](workflow.md) |
| Python 单元与场景测试、公开场景示例、Windows 诊断探针、macOS 跨进程驱动↔框架联测、PE/GDI/DXVK/MIDI/运行时包探针 | `tests/`（含 `tests/scenarios/`、`tests/test_scenarios*.py`、`tests/diagnostic-probe/`、`tests/macos-host/run.py`） | [workflow.md](workflow.md) |
| GHCR OCI 预编译组件内容指纹计算、推送、拉取与校验工具 | `tools/prebuilt_store.py`、`tests/test_prebuilt_store.py` | [upstream-and-build.md](upstream-and-build.md) |
| 宿主验证、独立组件预编译（GHCR OCI）与发布打包 | `.github/workflows/host.yml`、`.github/workflows/prebuilt-{shared,android,macos}.yml`、`.github/workflows/release.yml` | [upstream-and-build.md](upstream-and-build.md) |
| 框架绑定验证 | `.github/workflows/` 下的 `flutter.yml`、`mygo.yml`、`react-native.yml` | [platforms-and-bindings.md](platforms-and-bindings.md) |

## 文档分层目录

| 目录 | 面向读者 | 规则 |
| --- | --- | --- |
| `AGENTS.md`、`CLAUDE.md` | 参与开发的 Agent | 精简路由地图与全局铁律；`CLAUDE.md` 仅做重定向 |
| `docs/dev/` | 参与开发的 Agent / 贡献者 | 按领域拆分的约束、边界、落点与自检规范，不写具体做法 |
| `docs/outter/` | 外部用户、游戏管理器接入方 | 架构总览（`design.md`）与接入指南（`plugin-integration.md`） |
| `docs/iterate/` | 维护文档架构的 Agent / 维护者 | 仅保留单篇架构与演进审计说明（`doc-architecture.md`） |
| `docs/todo/` | 仅在用户显式指派时读取 | 存放未立项的远期功能规划；**除非用户明确要求，所有 Agent 必须忽略该目录中的全部内容** |
