# Android 构建与真机验证

> 最后更新：2027-01-02 12:24 +08:00

`platforms/android/umeshu/` 中的 `:umeshu` 模块提供 Kotlin AAR、JNI 桥接和原生执行探针。`apps/mobile/` 中的 `:mobile` 应用（`io.umeshu.mobile`）采集设备信息并运行 native、x86 和 x64 探针。设备需要 Android 13 或更高版本并支持 `arm64-v8a`。首批验收覆盖骁龙 8 Gen 2、8 Gen 3 和至少两个品牌。

## 构建与安装

准备 Python 3.11 或更高版本、JDK 17、Android SDK Platform 35、Build Tools 34.0.0、Platform Tools、NDK 27.2.12479018 和 CMake 3.22.1。设置 `ANDROID_HOME` 指向 SDK。Rust 需要 `aarch64-linux-android` 目标，`tests/pe-probe/` 中的探针需要支持 i686 与 x86_64 的 MinGW-w64 或 llvm-mingw。从仓库根目录运行以下命令。

```sh
python3 tools/upstream.py fetch --component zstd
python3 tools/build_android.py check-env
python3 tools/build_android.py pe-probes --out-dir target/pe-probe
python3 tools/build_android.py rust-android
(cd platforms/android && ./gradlew :umeshu:assembleDebug :mobile:assembleDebug :mobile:assembleRelease)
adb install -r apps/mobile/build/outputs/apk/debug/mobile-debug.apk
adb shell am start -a android.intent.action.MAIN -c android.intent.category.LAUNCHER -p io.umeshu.mobile
```

Gradle 将 `target/pe-probe/` 中的 `pe_probe_x86.exe` 和 `pe_probe_x64.exe` 打入 APK 的 `assets/probes/`。APK 的 `lib/arm64-v8a/` 包含 `libumeshu_host.so`、`libumeshu_android_jni.so` 和可执行的 `libumeshu_exec_probe.so`。未签名的发布包位于 `apps/mobile/build/outputs/apk/release/mobile-release-unsigned.apk`。

## 准备全量运行时单包

Android 和 macOS 从同一份基础 Wine 前缀模板生成各自的运行包。Android 宿主为每个游戏单独配置前缀，使用 `wineandroid.drv` 与 `wineaaudio.drv`。64 位游戏优先加载 `dxvk-arm64ec`，缺少有效的混合映像时可使用 `dxvk-x64`。32 位游戏优先经 x86 代理调用 ARM64 图形库。

打包运行时需要 `zstd` 命令。发布构建使用 [versions.toml](../../upstream/versions.toml) 指定的版本。首次从旧版 ZIP 迁移时，请重新运行 `runtime-bundle` 打包步骤，确保清单和 `.zip.zst` 文件来自同一次构建。Android 宿主的 JNI 库包含解码器，使用 AAR 的应用无需另行安装解码库。

构建工具按 Wine PE 文件的内容相似度排列 ZIP 条目，以便 Zstandard 在 8 MiB 窗口内利用相邻模块的重复数据。每个文件均完整保存，FEX、DXVK 和前缀模板各自保留原有顺序。压缩参数为 `-19 --long=23 --single-thread --check`，其中 `23` 对应 JNI 流式解码器允许的最大窗口。单独指定 `--long` 会扩大窗口，导致现有解码器拒绝加载。

比较 APK 体积时，请在两次构建前分别运行 `(cd platforms/android && ./gradlew :mobile:clean :plugin-android:clean)`，并保持探针及原生库的输入一致。Gradle 增量打包可能在调试 APK 中保留旧资源占用的空白区域。核验内容时请比对 APK 内运行包的 SHA-256 与同目录清单中的 `sha256`。

运行 x86 和 x64 游戏及探针需要面向 Bionic 构建的 ARM64 Wine 与 FEX 翻译模块。GitHub Actions 的 `Release (Sea / Umi)` 工作流（`.github/workflows/release.yml`）会将所有原生 `.so`（Rust、Wine Unix 加载器/wineserver/Unix 库、FreeType、FFmpeg、Turnip、Zink 与 ARM64 原生 DXVK）暂存到 `platforms/android/umeshu/src/main/jniLibs/arm64-v8a/`，并调用 `python3 tools/build_android.py runtime-bundle` 将 Wine PE、FEX（`libwow64fex.dll`、`libarm64ecfex.dll`）、DXVK、cnc-ddraw 和 MIDI 音色库打包为单一归档 `assets/runtime/umeshu-runtime-bundle.zip.zst` 嵌入 `:umeshu` AAR 与 APK 中。

应用首次查询后端就绪状态或启动游戏时，`RuntimeComponentManager.ensureBundledRuntimeInstalled()` 会自动按版本戳一次性解压该内置归档至私有目录（`wine/`、`fex/`、`runtime/`），实现开箱即用，无需手动组装组件。

## 真机验证与导出

在应用中运行执行探针并导出报告。JSON 的 `device` 对象包含设备型号、Android API 级别和 GPU 信息。`execution` 对象记录 `native`、`x86` 和 `x64` 各自的 `outcome`。缺少 Wine、FEX 或 PE 资产时，对应探针报告 `NOT_STAGED`。

从仓库根目录拉取 `/sdcard/Android/data/io.umeshu.mobile/files/reports/` 中的 JSON。命令将报告保存到 `target/harness/` 下带时间戳的目录，并打印每份报告的设备信息和探针结果。连接多台设备时可用 `--serial` 选择设备。

```sh
python3 tools/build_android.py collect-device
```
