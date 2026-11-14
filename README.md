# Umeshu

在 Android 上直接运行 Windows 视觉小说与轻量 Unity 游戏的运行时。

执行底座复用上游（Wine、FEX-Emu、DXVK），设备层与宿主层自研（显示、呈现、音频、同步、忙等调控、生命周期），目标是“选文件夹 → 开始 → 玩”的体验和较低的功耗。

当前只支持搭载骁龙 8 Gen 2 / 8 Gen 3 的小米 / Redmi 机型（HyperOS）。完整设计见 [docs/design.md](docs/design.md)。

> 项目处于起步阶段，还不能运行任何游戏。

## 仓库结构

| 路径 | 内容 | 语言 |
| :--- | :--- | :--- |
| `crates/umeshu-protocol` | 游戏进程与 App 进程之间的消息定义 | Rust |
| `crates/umeshu-sync` | 用户态 ntsync，链接进 wineserver 与 ntdll | Rust（C ABI） |
| `crates/umeshu-wsi` | Vulkan layer：AHardwareBuffer 交换链、相同帧去重、限速 | Rust |
| `crates/umeshu-host` | App 进程内的会话监管、合成器、输入，经 JNI 暴露 | Rust |
| `crates/umeshu-profile` | 游戏指纹识别与零配置启动参数 | Rust |
| `upstream/` | 上游组件版本清单与补丁 | — |
| `docs/` | 设计文档 | — |

后续阶段会加入：

| 路径 | 内容 | 语言 |
| :--- | :--- | :--- |
| `wine/` | Wine 侧代码：Android 显示驱动、AAudio 音频驱动（构建时放入 Wine 源码树） | C |
| `android/` | Kotlin 外壳：以 AAR 形式提供运行时 API，以及用于测试的示例 App | Kotlin |
| `tools/` | 构建与打包脚本 | Shell / Python |

## 语言选择

- **C**：Wine 内部的驱动与补丁，跟随 Wine 的代码与构建体系。
- **C++**：FEX、DXVK 等上游的补丁。
- **Rust**：自研的独立原生组件，无论运行在游戏进程还是 App 进程中。没有 GC 与运行时，不安装信号处理器，能以 C ABI 嵌入 Wine 与 Vulkan 加载器。
- **Kotlin**：Android 组件（Activity、前台服务、权限、SAF），保持精简。

## 构建

```sh
cargo check --workspace
cargo test --workspace
```

Android 交叉编译（`aarch64-linux-android`，需要 NDK）与上游组件的构建脚本在 Phase 1 加入。

## 协议

[AGPL-3.0](LICENSE)。上游组件各自的协议见 [upstream/versions.toml](upstream/versions.toml)。
