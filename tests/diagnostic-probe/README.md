# Windows 运行诊断探针

> 最后更新：2026-12-31 16:43 +08:00

## 在 Android 真机验证

准备 LLVM-MinGW、Python 3 和 ADB。手机需要安装包含同版本 Wine、FEX 和原生库的 `io.umeshu.mobile` 调试版。用 `adb devices` 确认设备完成授权，解锁屏幕并让验收应用保持前台。图形测试使用支持 Vulkan 的 Android ARM64 设备，混合架构测试需要 x86 原生 DXVK 桥。

从仓库根目录执行以下命令。将 `LLVM_MINGW` 和 `ANDROID_SERIAL` 设为本机安装目录和设备序列号。

```sh
export PATH="$LLVM_MINGW/bin:$PATH"
sh tests/diagnostic-probe/build.sh
sh tests/story-probe/build.sh
make -C tests/gdi-probe OUT_DIR="$PWD/target/gdi-probe" all
make -C tests/dxvk-probe all mixed-wsi
python3 tests/diagnostic-probe/prepare_matrix.py
python3 tools/verify.py scenario --driver android --serial "$ANDROID_SERIAL" \
  --matrix target/diagnostic-probe/matrix/matrix.json \
  --manifest target/diagnostic-probe/matrix/manifest.json
```

生成器将 27 项验收场景和本机资源清单保存到 `target/diagnostic-probe/matrix`。每项场景使用独立程序副本和 Wine prefix。报告保存在 `target/harness/scenario-*/scenario-run/`，包含逐项结果、图像和运行时诊断。诊断探针使用 `WINEDEBUG=-all`，可以在 `session-report.json` 中核对实际启动环境。

## 诊断判据

构建脚本在 `target/diagnostic-probe/i686` 和 `target/diagnostic-probe/x86_64` 生成两套 Windows 程序。每套包含一个需要特定 DLL 的 EXE 及其导入库，目录中缺少对应 DLL。`wrong-i686` 和 `wrong-x86_64` 目录则各含相同主程序及位数相反的依赖 DLL。

| 输入 | 预期现象 |
| --- | --- |
| `missing.exe` | 主因 `dll_not_found`，模块 `umeshu_probe_missing.dll`，导入方 `missing.exe`，NTSTATUS `0xC0000135`。同一进程还应有 `loader_init_failed`。 |
| 运行 `wrong-*` 中的 `missing.exe` | 主因 `dll_load_failed`，依赖模块状态为 `0xC000007B`。Wine 最终报告的导入失败码仍可能是 `0xC0000135`。 |
| `probe.exe optional` | 应用自行处理可选 DLL 加载失败，退出码为 0。 |
| `probe.exe handled` | 向量化异常处理程序恢复执行，退出码为 0。 |
| `probe.exe unhandled` | 产生 `unhandled_exception`，异常码为 `0xE0424321`。 |
| `probe.exe helper` | 父进程等待子进程并核对其完整退出码 `0x81234567`，父进程返回 0。 |
| `probe.exe handoff` | 父进程启动子进程后返回 0，子进程产生 `unhandled_exception`，会话标记为异常。 |

`process_exited.exit_code` 保存 Windows 原始 32 位值。宿主观察到的 Unix 退出码单独记录。子进程通过 `parent_guest_pid` 关联父进程的 `guest_pid`。

## 非静音样本与欠载

`audio_samples_x86.json` 和 `audio_samples_x64.json` 在同一场景中进行两次独立启动。第一次播放静音，要求非静音样本数为零。第二次播放一秒钟的双声道 PCM 测试信号，要求检测到至少 1000 个非静音声道样本。缺少测量数据时场景标记为 `blocked`。

`assert_audio` 会为本次运行启用 `UMESHU_AUDIO_METRICS=1`。场景另设 `UMESHU_AUDIO_METRICS_MUTE=1`，仅在采样后静音游戏输出，系统音量保持原样。驱动按进程统计非零 PCM 声道样本，`audio_underruns` 记录有过数据的播放缓冲在回调请求时供应不足的次数。该计数包含流末尾补零的情况，不能单独证明设备出现可听见的断音。

## 图形与子进程

两种架构各执行 GDI 操作、剧情存读档、D3D9 和 D3D11 测试。D3D 探针动态加载 DLL，矩阵显式指定 `graphics_override=dxvk` 并检查两次呈现。探针标准输出还提供像素校验值及资源创建与释放次数。

三个额外场景由 x64 主程序启动 x86 子进程。等待子进程的启动器检查 PE 环境与原生 DXVK 桥。立即退出的 `launch64.exe` 分别启动 GDI 和 D3D11 程序。GDI 场景同时要求会话记录控制权移交，D3D11 场景检查子进程仍能启用原生桥。

## 媒体解码器选择

本机专项测试独立于 Android 矩阵。它在 macOS 调用 Wine 的 Unix 端转换器入口，以测试函数模拟原生解码器拒绝输入，使用真实 FFmpeg 完成软件解码器初始化，再从 Unix 数据报套接字检查事件。此测试验证解码器选择和诊断分类，视频播放效果需要另行检查。

将 `WINE_BUILD` 设为本机 Wine 构建目录，要求生成 `config.h` 和媒体相关 IDL 头文件。将 `FFMPEG_PREFIX` 设为仓库指定版本的 FFmpeg 安装目录，至少启用 rawvideo 和 pcm_s16le 解码器。

```sh
mkdir -p target/diagnostic-probe
clang -std=gnu23 -Os -D__WINESRC__ -DWINE_UNIX_LIB -DHAVE_UMESHU_MEDIA=1 -DHAVE_FFMPEG=1 \
  -I"$WINE_BUILD/include" -Iupstream/wine/include -Iupstream/wine/dlls/winegstreamer \
  -I"$FFMPEG_PREFIX/include" tests/diagnostic-probe/media_selection.c \
  -L"$FFMPEG_PREFIX/lib" -lavformat -lavcodec -lavutil -Wl,-dead_strip \
  -o target/diagnostic-probe/media_selection
target/diagnostic-probe/media_selection
```

预期原生 NV12 初始化失败后由 FFmpeg 接管成功，PCM16 初始化成功，输出格式协商失败时均无解码器错误事件。音视频解码器选择失败各产生一条 `media_decoder_failed` 记录，错误码为 `0xC00000BB`。
