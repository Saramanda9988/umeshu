# Android 构建与真机验证

`android/umeshu/` 中的 `:umeshu` 模块提供 Kotlin AAR、JNI 桥接和原生执行探针。`apps/mobile/` 中的 `:mobile` 应用（`io.umeshu.mobile`）采集设备信息并运行 native、x86 和 x64 探针。设备需要 Android 13 或更高版本并支持 `arm64-v8a`。首批验收覆盖骁龙 8 Gen 2、8 Gen 3 和至少两个品牌。

## 构建与安装

准备 Python 3.11 或更高版本、JDK 17、Android SDK Platform 35、Build Tools 34.0.0、Platform Tools、NDK 27.2.12479018 和 CMake 3.22.1。设置 `ANDROID_HOME` 指向 SDK。Rust 需要 `aarch64-linux-android` 目标，`tests/pe-probe/` 中的探针需要支持 i686 与 x86_64 的 MinGW-w64 或 llvm-mingw。从仓库根目录运行以下命令。

```sh
python3 tools/build_android.py check-env
python3 tools/build_android.py pe-probes --out-dir target/pe-probe
python3 tools/build_android.py rust-android
(cd android && ./gradlew :umeshu:assembleDebug :mobile:assembleDebug :mobile:assembleRelease)
adb install -r apps/mobile/build/outputs/apk/debug/mobile-debug.apk
adb shell am start -a android.intent.action.MAIN -c android.intent.category.LAUNCHER -p io.umeshu.mobile
```

Gradle 将 `target/pe-probe/` 中的 `pe_probe_x86.exe` 和 `pe_probe_x64.exe` 打入 APK 的 `assets/probes/`。APK 的 `lib/arm64-v8a/` 包含 `libumeshu_host.so`、`libumeshu_android_jni.so` 和可执行的 `libumeshu_exec_probe.so`。未签名的发布包位于 `apps/mobile/build/outputs/apk/release/mobile-release-unsigned.apk`。

## 准备 Wine 与 FEX

运行 x86 和 x64 探针需要面向 Bionic 构建的 ARM64 Wine 和对应的 FEX 翻译模块。GitHub Actions 的 `Release (Sea / Umi)` 工作流（`.github/workflows/release.yml`）可选构建这两个组件。启用 `build_wine` 时，工作流将 Wine 加载器、wineserver 和全部 `aarch64-unix/*.so` 暂存到 `android/umeshu-wine-native/src/main/jniLibs/arm64-v8a/` 后再打包 AAR 与 APK。加载器名为 `libwine_unix.so`，服务端名为 `libwineserver.so`，其余库在原文件名前加 `libwine_`（例如 `libwine_ntdll.so`）。

将匹配的 Wine PE 和数据模块按安装目录结构放在应用私有的 `files/wine/` 下。工作流产出的 `wine-android-arm64-v8a.tar.xz` 只包含 `lib/wine/*-windows/` 和 `share/wine/`；加载器、wineserver、Unix 库、FreeType 与 FFmpeg 只随 APK 的 jniLibs 分发。将 `libwow64fex.dll` 和 `libarm64ecfex.dll` 放入 `files/fex/`，分别用于运行 x86 和 x64 程序。

## 真机验证与导出

在应用中运行执行探针并导出报告。JSON 的 `device` 对象包含设备型号、Android API 级别和 GPU 信息。`execution` 对象记录 `native`、`x86` 和 `x64` 各自的 `outcome`。缺少 Wine、FEX 或 PE 资产时，对应探针报告 `NOT_STAGED`。

从仓库根目录拉取 `/sdcard/Android/data/io.umeshu.mobile/files/reports/` 中的 JSON。命令将报告保存到 `target/harness/` 下带时间戳的目录，并打印每份报告的设备信息和探针结果。连接多台设备时可用 `--serial` 选择设备。

```sh
python3 tools/build_android.py collect-device
```
