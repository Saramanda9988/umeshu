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
| `apps/mobile/` | Android 应用 `:mobile`（`io.umeshu.mobile`），用于运行执行探针和导出设备报告 |
| `android/umeshu/` | Android 运行时库 `:umeshu`，提供 Kotlin AAR、JNI 桥接和原生执行探针 |
| `tests/pe-probe/` | x86 与 x64 Windows 控制台探针源码 |
| `tools/` | 宿主验证、Android 构建与上游源码管理脚本 |
| `upstream/` | 上游版本与补丁，Wine 的 Android 适配位于 `upstream/wine/patches/` |
| `docs/` | 设计、阶段目标与验收方法 |

## 开发验证

在 macOS 或 Linux 上运行宿主检查，需要 Python 3、Rust、Clippy 与系统 C 编译器。检查涵盖工作区编译、静态检查、Rust 测试，以及使用公开 C 头文件生成握手消息并交给 Rust 解码的测试。

```sh
python3 tools/verify.py host
```

开发机另有支持 x86 和 x64 的桌面 Wine 与 wineserver 时，可在临时 prefix 中验证这两种程序的执行环境。

```sh
python3 tools/verify.py wine
```

每次运行都会打印本次 `result.json` 的位置，报告目录保存各条命令的标准输出和错误输出。通过返回 0，断言失败、命令错误或超时返回 1，缺少所需命令返回 2。GitHub Actions 的 Linux 与 macOS 作业使用同一宿主检查入口。Android 窗口、游戏和功耗按[阶段计划](docs/stage.md)独立验收。

## Android 构建

从仓库根目录构建两种 PE 探针、ARM64 宿主库和调试版 APK。工具链版本、安装命令和报告导出方法见 [Android 构建与真机验证](android/README.md)。

```sh
python3 tools/build_android.py pe-probes --out-dir target/pe-probe
python3 tools/build_android.py rust-android
(cd android && ./gradlew :umeshu:assembleDebug :mobile:assembleDebug)
```

## 许可

Umeshu 使用 [AGPL-3.0](LICENSE)。组件版本与许可见[上游清单](upstream/versions.toml)。
