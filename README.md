# Umeshu

Umeshu 的目标是在 Android、Linux 和 macOS 上，从游戏目录启动带汉化补丁的 32 位 Windows 视觉小说和 64 位轻量 Unity 游戏。Android 面向采用高通骁龙与 Adreno GPU 的 ARM64 设备，首批测试使用骁龙 8 Gen 2 与 8 Gen 3，覆盖多个品牌。

三端共享游戏识别、启动配置和兼容性样本。Android 原型采用面向 Bionic 构建的 Wine、FEX 和单个 SurfaceView。Linux 先用 x86-64 Wine 建立桌面对照，macOS 先在 Apple Silicon 上验证可用的 Wine 构建。项目目前有 Rust 组件与单元测试，三端的游戏运行仍待验收。[运行时设计](docs/design.md) · [实施与验收](docs/stage.md)

## 仓库结构

| 位置 | 职责 |
| --- | --- |
| `crates/umeshu-host` | 宿主会话、视口与触控坐标 |
| `crates/umeshu-profile` | 游戏指纹、PE 位数与启动配置 |
| `crates/umeshu-protocol` | 游戏与宿主之间的消息定义及匹配的 C 头文件 |
| `crates/umeshu-wsi` | 实验用 Vulkan 层，研究共享缓冲呈现 |
| `crates/umeshu-sync` | 实验用 Wine 用户态同步 |
| `upstream/` | 上游版本与补丁 |
| `docs/` | 设计、阶段目标与验收方法 |

计划中的 `android/` 放置 Kotlin AAR 与测试应用，`tools/` 放置上游构建和打包脚本。现有 Wine 驱动的适配维护在 `upstream/wine/patches/`，目录随首份补丁创建。

## 桌面检查

在仓库根目录运行 `cargo build` 构建三个默认组件。全工作区检查包含两个实验包。

```sh
cargo check --workspace
cargo clippy --workspace
cargo test --workspace
```

## 许可

Umeshu 使用 [AGPL-3.0](LICENSE)。组件版本与许可见[上游清单](upstream/versions.toml)。
