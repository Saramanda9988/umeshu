# 音视频客体地址测试

> 最后更新：2027-01-01 12:28 +08:00

在 Apple Silicon macOS 上准备已配置的 Wine 构建目录。使用本机 ntdll 对象时，测试同时检查原生驱动与 `ntdll.so` 的链接。

```sh
make -C "$WINE_BUILD" dlls/ntdll/ntdll.so
bash tests/guest-media/run.sh --wine-build "$WINE_BUILD"
```

脚本也接受环境变量 `WINE_BUILD`。测试产物默认保存在 `target/harness/guest-media`，通过 `OUT` 可以指定独立目录。

| 可选环境变量 | 用途 |
| --- | --- |
| `LLVM_MINGW` | 使用 i686 编译器检查 PE32 布局 |
| `ANDROID_NDK_HOME` 或 `NDK_CC` | 使用 Android ARM64 编译器检查 ABI |
| `ANDROID_WINE_BUILD` | 配合 NDK 编译器和对应 Android 配置头编译驱动 |
| `FFMPEG_INC` 或 `FFMPEG_PREFIX` | 额外编译启用 FFmpeg 的视频组件 |

测试使用独立程序提供与 ntdll 相同的布局查询接口，验证共享页、地址边界、缓冲区和实例代次。AAudio 宿主测试采用替代设备接口。CoreAudio 设备覆盖情况以日志中的 `audio_stream_tested` 和 `midi_synth_tested` 为准。这些结果与 Windows 进程中的真机播放场景分开记录。
