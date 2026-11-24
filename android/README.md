# Android 阶段 0 验证

`:umeshu` 提供 Kotlin AAR，`:stage0-app` 在独立的 `:stage0_renderer` 进程测试 CPU 和 Vulkan 对同一个 SurfaceView 的呈现。设备需要 Android 13 以上、`arm64-v8a`。首批验收覆盖骁龙 8 Gen 2、8 Gen 3 和至少两个品牌。

## 构建与安装

准备 JDK 17、Android SDK Platform 35、Build Tools 34.0.0、Platform Tools、NDK 27.2.12479018、CMake 3.22.1。通过 `ANDROID_HOME` 或 `android/local.properties` 的 `sdk.dir` 指定 SDK。构建 PE 样本还需要两种目标的 MinGW-w64 或 llvm-mingw。从仓库根目录运行以下命令。

```sh
make -C tests/stage0-pe
cd android
./gradlew :umeshu:assembleDebug :stage0-app:assembleDebug
adb install -r stage0-app/build/outputs/apk/debug/stage0-app-debug.apk
adb shell am start -n io.umeshu.stage0/.Stage0Activity
```

Gradle 将 `target/stage0-pe/stage0_probe_{x86,x64}.exe` 放入 APK 的 `assets/stage0/`。如需使用 Rust 宿主几何库，可在构建 APK 前从仓库根目录执行 `python3 tools/build_stage0.py rust-android`。APK 安装时提取 JNI 库及可执行的 `libumeshu_stage0_exec_probe.so`。

## 准备执行环境

把适配 Bionic 的 ARM64 Wine 加载器、wineserver 以及 `aarch64-unix/*.so` 原生 Unix 库分别以 `libwine_unix.so`、`libwineserver.so` 和 `libwine_<name>.so`（含 `libwine_ntdll.so`）放到 `stage0-app/src/main/jniLibs/arm64-v8a/` 后重新构建和安装。也会检查应用私有 `files/wine/bin/` 下的 `wine`、`wineserver`，其执行受设备策略约束。将匹配的 Wine PE/数据模块按原目录结构放在 `files/wine/`，并提供 `libwow64fex.dll` 和 `libarm64ecfex.dll`。如需比较 Turnip，可打包 `libvulkan_freedreno.so` 或把驱动及其依赖放入 `files/turnip/`。报告记录可发现的文件、驱动探测结果和实际执行输出。

## 真机验证与导出

1. 对照 HUD 中的宿主与绘图 PID，在不同色块点击，核对预期与确认的编号。API 34 及以上优先交付原生 AParcel，API 33 使用 Java Surface。交付记录包含所用方式与回退原因。
2. 在 CPU、Vulkan 下分别点 **Capture & Export Report**。测试 **Recreate Surface**、横竖屏旋转、切后台再返回。检查旧代 `release` 的 `acknowledged`、下一代首帧和 PNG。比较 Turnip 时选择 Vulkan 并打开 **Turnip**。
3. 点 **Run Exec Probe**，等待 native、x86、x64 三项结果后再次导出。缺少 Wine、FEX 或 PE 资产时，对应项显示 `NOT_STAGED`。每次运行使用独立 prefix，完整 stdout/stderr 位于报告列出的应用私有 `runDir`。
4. 拉取报告及截图。每份 JSON 包含本次会话的交付、生命周期、触点、生产者切换、执行结果和历次截图路径。

```sh
adb pull /sdcard/Android/data/io.umeshu.stage0/files/stage0-reports/ ./stage0-reports/
```
