# Umeshu Agent 地图

> 最后更新：2027-01-02 17:37 +08:00
> 这是一份**地图**，不是手册。先读这里，按任务所属领域按需跳转 [docs/dev/](docs/dev/) 下的专题约束文档。

## 项目概况

Umeshu 是主要面向 ARM64 平台的 Proton-like Windows 兼容层（基于 Wine 与 FEX），针对视觉小说及同类游戏优化，作为嵌入式库或独立插件供游戏管理器（如 LunaBox）调用。

- **Android**：面向 Android 13+、高通骁龙与 Adreno GPU 的 ARM64 设备，按系统与驱动能力选择后端（核心支持为骁龙 8 Gen 2 和 8 Gen 3），采用 Bionic Wine + FEX + 单一全量 AAR / 独立插件 APK。
- **macOS**：面向 Apple Silicon ARM64 设备，采用 Umeshu 自打包的原生 ARM64 Wine + FEX + DXMT（Metal 原生 D3D8–D3D11/DXGI，通过 `umeshu-dxmt` 原生桥与 ARM64EC PE 运行），OpenGL 使用 ARM64 原生 WineMetalGL，保留系统 OpenGL 选项。MoltenVK 与 `umeshu-display` 可提供 Vulkan 兼容支持，用户无需预装 Wine 或 Rosetta。支持默认宿主呈现（`UMESHU_MACOS_PRESENT=host` + `UMESHU_HOST_SOCKET` 接入 `UmeshuMacHost` / `UmeshuMetalView`）与传统 Wine 窗口回退（`UMESHU_MACOS_PRESENT=wine`）。普通签名包采用重定位共享页与 WoW64 客体窗口。Wine 使用原生 16 KiB 宿主页并保留 Windows 4 KiB 客体页语义。固定共享页仍需 Apple `com.apple.developer.cross-architecture-support` 授权。

## 仓库结构

| 目录 | 内容 |
| --- | --- |
| `crates/` | 15 个 Rust workspace crate：规划与宿主（`umeshu-profile`、`umeshu-font`、`umeshu-launch`、`umeshu-host`、`umeshu-cli`）、协议与进程内组件（`umeshu-guest`、`umeshu-protocol`、`umeshu-sync`、`umeshu-audio`、`umeshu-midi`、`umeshu-media`）、图形与显示（`umeshu-display`、`umeshu-gl`、`umeshu-dxvk`、`umeshu-dxmt`） |
| `platforms/android/` | Android 运行时 AAR（`platforms/android/umeshu/`：Kotlin 壳、AIDL、分进程 C++ `host/` / `vk_loader/` / `probe/`、内置运行时包） |
| `platforms/macos/` | macOS 嵌入式 `UmeshuRuntime.framework`（C ABI + `UmeshuMetalView`）与独立播放器 `UmeshuPlayer.app` |
| `apps/` | `apps/mobile/`（Android 验证应用，含仅 Debug 构建的 `AutomationActivity`）与 `apps/plugin-android/`（独立 AIDL 插件 APK） |
| `bindings/` | 面向外部框架的绑定包（`flutter/`、`mygo/`、`react-native/`） |
| `.github/workflows/` | 宿主与各框架绑定按变更文件分别执行检查，`release.yml` 负责发布打包 |
| `upstream/` | `upstream/wine`（git submodule，fork 分支 `umeshu-12.0`）、`upstream/mesa`（git submodule，fork 分支 `umeshu-26.3.0`）、`upstream/dxmt`（git submodule，fork 分支 `umeshu-0.81`）、`upstream/winemetalgl`（git submodule，fork 分支 `main`）、`upstream/versions.toml` 与其余上游补丁目录 `upstream/<名称>/patches/` |
| `tools/` | 验证（`verify.py` 含 `host`/`wine`/`scenario`）、跨平台场景自动化框架（`tools/scenarios/`）、构建打包（`build_android.py`、`build_macos.py`、`build_prefix_template.py`、`archive_macos.py`）、DXMT 共享编译器（`dxmt_airconv.py`）、上游同步（`upstream.py`）、Wine 裁剪（`wine_prune.py`）与着色器生成（`compile_display_shaders.py`） |
| `tests/` | Python 单测、公开场景示例（`tests/scenarios/`）、x86/x64 PE/GDI/DXVK/诊断探针（`tests/diagnostic-probe/`）、macOS 跨进程宿主联测（`tests/macos-host/`）、MIDI 与运行时包测试 |
| `docs/dev/` | 面向 Agent 与贡献者的开发规范（只写约束、规则与边界，不写实现教程） |
| `docs/outter/` | 面向外部用户与游戏管理器接入方的说明文档（架构概览、接入指南） |
| `docs/iterate/` | 文档架构元说明，用于定期审计与演进仓库文档体系 |
| `docs/todo/` | 远期功能构想与待办规划（**默认忽略**：除非用户明确要求，严禁读取或据此执行改动） |

## 关键词优先级

- **MUST**：必须遵守（违反即视为实现不合格）
- **SHOULD**：强烈建议（有明确原因可偏离，需说明）
- **MAY**：可选

当本文件或专题文档与用户需求冲突时：**以用户需求为准**。

---

## 核心约束（每次任务都适用）

1. **忠于 Windows 原生表现（SHOULD）**：核心原则是尽量忠实还原 Windows 原生行为与时序语义；排查兼容性、性能优化或适配汉化补丁时，优先走符合 Windows 契约的通用实现，避免以违背 Windows 表现的方式堆砌硬编码特判或人为扭曲行为。
2. **以合理性为先的收敛改动**：不做无意义的无关改写或格式化，但在发现重复逻辑、职责错位或抽象不足时，应主动抽离通用实现、提出并实施必要重构，不要为了凑“最小 diff”而堆叠临时补丁；涉及较大重构、跨模块调整或破坏性契约变更时，先与用户讨论确认。
3. **双端非通用逻辑同步修改（MUST）**：对于未能收敛到跨平台共享层的非通用逻辑（如 Android 与 macOS 各自的平台宿主、窗口/输入/合成器、驱动桥接或平台专属分支），修改一端时必须排查另一端是否存在同类问题并同步修复；若因平台架构差异确实不适用，须在汇报中明确说明。
4. **先搜再设计**：新增类型、函数、C ABI 符号或模块前，先通过 [docs/dev/anchors.md](docs/dev/anchors.md) 与源码确认现有实现，优先复用或扩展，确有必要时合理抽象。
5. **上游源码管理（MUST）**：Wine（`https://github.com/Saramanda9988/wine`，分支 `umeshu-12.0`）、Mesa（`https://github.com/Saramanda9988/mesa`，分支 `umeshu-26.3.0`）、DXMT（`https://github.com/Saramanda9988/dxmt`，分支 `umeshu-0.81`）与 WineMetalGL（`https://github.com/Saramanda9988/WineMetalGL`，分支 `main`）在独立 fork 中维护并通过 git submodule 固定在 `upstream/wine`、`upstream/mesa`、`upstream/dxmt` 与 `upstream/winemetalgl`（按需配置 `configure`、Meson 与 CMake 构建目标，保留完整上游源码）；FEX、DXVK、cnc-ddraw、FreeType、FFmpeg 不修改上游源码本身，改动以补丁形式放在 `upstream/<名称>/patches/`，并在 `upstream/versions.toml` 中固定版本。
6. **游戏进程内铁律（MUST）**：运行在游戏进程内的代码（`umeshu-sync`、`umeshu_vk_loader`、Wine 驱动等）不安装信号处理器、不引入带运行时的依赖；`umeshu-sync` 不分配内存。
7. **跨进程协议与诊断唯一真源（MUST）**：跨进程图形/输入消息与独立结构化诊断数据报只在 `umeshu-protocol` 中定义，Rust、C 头文件与 `upstream/wine` 镜像保持严格同步；不兼容的改动递增对应协议版本。
8. **不写回游戏目录（MUST）**：任何规划器、宿主或执行器都不得向用户的 `gameDir` 写回生成配置、补丁或临时文件。
9. **提交信息格式（MUST）**：使用 `<操作>(<模块>): 具体信息` 模板（如 `feat` / `fix` / `perf` / `refactor` / `ci` / `docs` / `chore` / `test`；多模块用逗号分隔，例如 `fix(launch): ...`、`chore(wine): ...`、`docs(agents): ...`），不要省略操作类型直接写 `模块: ...`。
10. **依赖与桌面可测性（SHOULD）**：新增依赖前说明理由；与 Android 无关的逻辑（如 `umeshu-profile`、`umeshu-launch`）保持可在桌面上直接测试。
11. **默认忽略 `docs/todo/`（MUST）**：`docs/todo/` 仅存放未立项的远期规划，除非用户明确指定，否则不得读取、引用或将其中的内容当作当前约束或任务来执行。

---

## 渐进式披露阅读顺序

按任务范围逐层展开，不要一上来通读全部文档：

1. 先读本文件，确认全局铁律与任务所属领域
2. 仅打开下方索引中与当前任务对应的 1–2 篇 `docs/dev/` 规范文档
3. 不确定代码或头文件落点时，查 [docs/dev/anchors.md](docs/dev/anchors.md)
4. 提交和验证前，按 [docs/dev/workflow.md](docs/dev/workflow.md) 执行校验与自检
5. 仅在需要了解整体背景或外部接入契约时，再读 [docs/outter/design.md](docs/outter/design.md) 或 [docs/outter/plugin-integration.md](docs/outter/plugin-integration.md)

---

## 专题规范索引（`docs/dev/`）

| 任务领域 | 覆盖范围 | 读取文档 |
| --- | --- | --- |
| 定位代码、头文件、脚本与测试落点 | 全仓库 | [anchors.md](docs/dev/anchors.md) |
| 变更流程、提交规范、验证矩阵与交付自检 | 全仓库 | [workflow.md](docs/dev/workflow.md) |
| 游戏识别、字体子系统、启动规划、宿主存储与桌面后端 | `umeshu-profile`、`umeshu-font`、`umeshu-launch`、`umeshu-host`、`umeshu-cli` | [core-and-host.md](docs/dev/core-and-host.md) |
| 客体地址、跨进程协议与游戏进程内同步/多媒体组件 | `umeshu-guest`、`umeshu-protocol`、`umeshu-sync`、`umeshu-audio`、`umeshu-midi`、`umeshu-media` | [protocol-and-inproc.md](docs/dev/protocol-and-inproc.md) |
| 增量呈现、着色器、OpenGL、原生 DXVK、DXMT 与 WineMetalGL | `umeshu-display`、`umeshu-gl`、`umeshu-dxvk`、`umeshu-dxmt`、`upstream/winemetalgl`、`vk_loader` | [graphics-and-display.md](docs/dev/graphics-and-display.md) |
| Android / macOS 平台宿主、示例应用与框架绑定 | `platforms/{android,macos}/`、`apps/`、`bindings/` | [platforms-and-bindings.md](docs/dev/platforms-and-bindings.md) |
| 上游源码、Wine 裁剪、构建与发布打包 | `upstream/`、`tools/`、`.github/workflows/` | [upstream-and-build.md](docs/dev/upstream-and-build.md) |

---

## 开发验证与交付要求

- **宿主全量验证**：修改 Rust 组件、协议头文件、着色器、裁剪规则或构建脚本后，运行 `python3 tools/verify.py host`（报告写入 `target/harness/`）。
- **Wine 基线探针与场景自动化**：检查 Wine 执行环境时运行 `python3 tools/verify.py wine`；运行自动化场景、诊断断言或回归矩阵时运行 `python3 tools/verify.py scenario`（或 `python3 -m tools.scenarios ...`，仅 `passed` 计为通过，区分 `failed` / `blocked` / `error`）。
- **行为差异验证**：修复行为差异时，先记录最小输入与预期的可观察结果，再用相同输入比较修改前后的构建；报告应注明通过的场景、测试环境、证据文件，以及仍待设备、正式签名授权或人工确认的项目。
- 详细验证矩阵与交付前清单见 [docs/dev/workflow.md](docs/dev/workflow.md)。
