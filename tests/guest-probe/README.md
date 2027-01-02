# Guest Address-Space Probes (A2 / B2 / C1)

> 最后更新：2027-01-02 17:37 +08:00

用于验证 Umeshu 客体地址空间设计（`UMESHU-GUEST.md` 阶段 A2、B2、C1）的独立 Windows x86 / x64 可执行探针与场景套件。

## 构建

构建产物默认输出至 `target/harness/guest-pe/`，同时生成 `target/harness/guest-pe/manifest.json` 并校验全部 PE 头、重定位目录与关键指令编码。

```sh
export LLVM_MINGW=/path/to/llvm-mingw
sh tests/guest-probe/build.sh
```

`Makefile` 也接受 `OUT_DIR`、`CC_X86` 和 `CC_X64` 参数。

```sh
make -C tests/guest-probe OUT_DIR="$PWD/target/harness/guest-pe" verify
```

## 构建产物矩阵

| 产物（位于 `target/harness/guest-pe/`） | 架构 | 重定位 | LAA | 首选基址 | 用途 |
| --- | --- | --- | --- | --- | --- |
| `x86/guest_probe_x86.exe` | x86 (`0x014C`) | 有 `.reloc` + `DYNAMIC_BASE` | 否 | `0x00400000` | A2 / C1 标准 32 位探针（恒等 / 窗口 / 重定位模式差分） |
| `x86-laa/guest_probe_x86_laa.exe` | x86 (`0x014C`) | 有 `.reloc` + `DYNAMIC_BASE` | 是 | `0x00400000` | C1 大地址支持（LAA）与 >16 并发线程 TEB/PEB 偏移验证 |
| `x86-noreloc/guest_probe_x86_noreloc.exe` | x86 (`0x014C`) | 无 `.reloc`（`RELOCS_STRIPPED`） | 否 | `0x00400000` | A2 / C1 无重定位表 32 位固定基址样本 |
| `x64/guest_probe_x64.exe` | x64 (`0x8664`) | 有 `.reloc` + `DYNAMIC_BASE` + `HIGH_ENTROPY_VA` | 是 | `0x140000000` | B2 / C1 64 位共享数据页与异常/线程/IPC 验证 |
| `x64-noreloc/guest_probe_x64_noreloc.exe` | x64 (`0x8664`) | 无 `.reloc`（`RELOCS_STRIPPED`） | 是 | `0x140000000` | B2 无重定位表 64 位固定基址样本 |
| `mixed-x64-x86/guest_launcher_x64.exe` | x64 (`0x8664`) | 有 `.reloc` + `DYNAMIC_BASE` | 是 | `0x140000000` | A2 / C1 x64 启动 x86 子进程与跨位数共享节/远程访问 |

## 基础与进阶测试拆分

所有探针成功时打印固定文本标记并以退出码 **`42`** 退出，基础与进阶套件可分别执行：

- **基础套件（`basic`）**：映像/重定位自检、`VirtualAlloc`/`VirtualProtect`/`VirtualQuery` 内存读写与原子操作、`KUSER_SHARED_DATA`（`0x7FFE0000`）常量与动态寄存器间接读取、非对齐与 SSE2 16 字节页内读取、时间单调递增与 Win32 API 对照、单线程 TEB/PEB 检查，以及 x64 启动 x86 子进程。
  - 固定标记：`GUEST_PROBE_START`、`GUEST_IMAGE`、`GUEST_BASIC_MEMORY_OK`、`GUEST_BASIC_KUSER_OK`、`GUEST_BASIC_THREAD_OK`、`GUEST_BASIC_PASS`（启动器为 `GUEST_LAUNCHER_X64_BASIC_OK child_exit=42`）。
- **进阶套件（`advanced`）**：
  - `exceptions`：VEH 校验 NULL 读写、只读页写入、未提交与 `PAGE_NOACCESS` 越界及跨页异常、16 KiB 块内四种 4 KiB 子页权限（RO / RW / NOACCESS / `PAGE_GUARD` 单次触发）、`KUSER_SHARED_DATA` 常量/动态写保护、页末 `lock cmpxchg`、`0x7FFE1000` 越界、`0x7FFE0FFF` 16 字节跨页读拒绝、页前越界与跨页读拒绝，以及 `ReadProcessMemory` / `WriteProcessMemory` 边界校验。
  - `threads17`：24 个并发工作线程 + 主线程（共 25 个并发存活线程，强制跨越 16 项 TEB 分配块）验证 `FS:[0x04/0x08/0x18/0x20/0x24/0x30/0xC0]`（x86）与 `GS:[0x08/0x10/0x30/0x40/0x48/0x60]`（x64）、`NtCurrentTeb()`、PEB 字段、TLS、以及 `QueueUserAPC` 嵌套回调前后一致性。
  - `ipc`：跨进程命名共享节（`CreateFileMappingA` / `MapViewOfFile` 多页双向通信）、私有页隔离、`VirtualQueryEx` / `ReadProcessMemory` / `WriteProcessMemory` / `VirtualAllocEx` / `VirtualProtectEx` / `VirtualFreeEx`、远程读取/拒写 `0x7FFE0000`，以及子进程 B 退出后并发启动子进程 C 时旧进程句柄访问被拒。
  - 固定标记：`GUEST_ADV_EXCEPTIONS_OK`、`GUEST_ADV_THREADS_OK`、`GUEST_ADV_IPC_OK`、`GUEST_ADV_PASS`（跨位数启动器为 `GUEST_LAUNCHER_X64_IPC_OK child_exit=42`）。

单测定位也支持传入单个子项：`memory`、`kuser`、`thread`、`exceptions`、`threads17`、`ipc` 或 `all`。

## 场景校验与运行

校验场景与清单元数据（无需启动 Wine）：

```sh
python3 -m tools.scenarios validate tests/scenarios/guest*.json
python3 tests/guest-probe/verify_pe.py --out-dir target/harness/guest-pe --check-scenarios
```

具备真实运行时后，分别执行基础矩阵或进阶矩阵（或单个场景）：

```sh
# 仅基础测试矩阵
python3 -m tools.scenarios matrix tests/scenarios/guest_matrix_basic.json \
  --driver android --serial "$ANDROID_SERIAL" \
  --manifest target/harness/guest-pe/manifest.json

# 仅进阶测试矩阵
python3 -m tools.scenarios matrix tests/scenarios/guest_matrix_advanced.json \
  --driver macos --player-bin "$PLAYER" --runtime-dir "$RUNTIME" \
  --manifest target/harness/guest-pe/manifest.json
```

## Android 独立进程验证

`android_device.py` 使用授权的 ARM64 Android 13 及以上设备，要求宿主页为 4 KiB。主机需提供 Python 3.11 以上版本、JDK、adb、zstd、Android SDK 和 NDK。请设置 `ANDROID_HOME` 和 `ANDROID_NDK_HOME`，默认使用 SDK 35 和 Build Tools 34.0.0。

工具从参考 APK 提取基础运行资源，用实验版 Wine 和 FEX 替换对应组件。每次在指定设备上安装随机包名的临时调试应用，使用独立 Wine 前缀运行命令行探针，结束后卸载该应用。采集的结构化诊断、退出码与构建摘要保存在 `target/harness/android-guest-*/result.json`。可选参数 `--legacy-fex` 用于验证旧翻译器的拒绝行为。通过 `sh tests/diagnostic-probe/build.sh` 编译音频探针后，可传入 `--audio-probes target/diagnostic-probe`，在应用内部静音并比较同一进程的非零 PCM 采样计数。图形与输入另行执行 Android 宿主场景。

```sh
python3 tests/guest-probe/android_device.py \
    --serial "$ANDROID_SERIAL" --apk "$REFERENCE_APK" \
    --wine "$ANDROID_WINE_BUILD_DIR" --fex "$FEX_DLL_DIR" \
    --probes target/harness/guest-pe --legacy-fex "$OLD_FEX_DLL_DIR"
```

音频探针每次提交一秒双声道 PCM。独立测试将混音频率固定为 48 kHz，AAudio 在系统重采样与应用静音前按声道累计采样数。验收要求同一探针进程的静音计数为零，非静音计数恰为 96,000，所有报告均无欠载。脚本退出码 0 表示通过，1 表示断言失败，2 表示设备条件或授权阻止运行，3 表示执行错误。外部命令失败时，报告另列阶段与命令退出码。

## Android 图形与交互

`android_graphics.py` 根据公开探针场景和客体布局断言生成 C2 矩阵。需事先安装含实验版 Wine 与 FEX、支持 `AutomationActivity` 的独立调试应用，并设置 `ANDROID_SERIAL` 和 `ANDROID_PACKAGE`。生成阶段只访问本机文件。运行阶段由场景执行器在目标应用中建立独立目录，收集诊断与断言报告，然后清理测试目录。

```sh
export PATH="$LLVM_MINGW/bin:$PATH"
make -C tests/gdi-probe
make -C tests/dxvk-probe all mixed-wsi indexed
sh tests/wgl-probe/build.sh
sh tests/story-probe/build.sh
python3 tests/guest-probe/android_graphics.py
python3 -m tools.scenarios matrix target/harness/guest-c2/matrix.json \
    --driver android --serial "$ANDROID_SERIAL" \
    --android-package "$ANDROID_PACKAGE" \
    --android-activity "$ANDROID_PACKAGE/io.umeshu.mobile.AutomationActivity" \
    --manifest target/harness/guest-c2/manifest.json \
    --output-dir target/harness/guest-c2/results
python3 tests/guest-probe/android_graphics.py --check-d3d9 target/harness/guest-c2/results
```

默认生成 23 项。通过 `--groups wgl gdi d3d9 indexed mixed story` 可选择其中部分。GDI 检查点击与按键，WGL 检查前后缓冲像素，D3D9 检查普通及索引绘制、像素读回、设备重置和再次呈现。混合位数场景通过 x64 启动器运行 x86 原生 DXVK 子进程。存档场景使用公开剧情探针并在同一前缀内重启进程。仅 `passed` 计为通过。

`--check-d3d9` 要求矩阵包含 `d3d9`、`indexed` 与 `mixed` 三组，并验证每个场景均通过。工具逐次核查绘制后端、中心和边角颜色、资源引用计数，以及同一后端下普通绘制、索引绘制和混合位数启动的 FNV-1a 摘要一致性。

## macOS 普通签名运行包验证

`macos_matrix.py` 读取本机探针清单，为 Apple Silicon 运行包生成 20 项场景。场景校验实际运行的 Wine 进程通过 `guest_layout` 报告的宿主页大小为 16384 字节，混合位数场景同时检查 x64 父进程和 x86 子进程。首次构建需要设置 `LLVM_MINGW`。将 `BUNDLE` 设为包含 `UmeshuPlayer.app` 和 `runtime` 的运行包目录。

```sh
export PATH="$LLVM_MINGW/bin:$PATH"
sh tests/guest-probe/build.sh
make -C tests/gdi-probe
make -C tests/dxvk-probe x86 x64 d3d11-map
sh tests/wgl-probe/build.sh
sh tests/story-probe/build.sh
python3 tests/guest-probe/macos_matrix.py
python3 -m tools.scenarios matrix target/harness/guest-macos/matrix.json \
    --driver macos --player-bin "$BUNDLE/UmeshuPlayer.app/Contents/MacOS/umeshu-player" \
    --runtime-dir "$BUNDLE/runtime" --manifest target/harness/guest-macos/manifest.json
```

命令行后端在带有 `runtime/wine/.umeshu-guest-relocated` 或实验标记 `.umeshu-guest-experimental` 的临时签名运行包中，为 x86 助手进程默认请求客体窗口，同时重定位共享页。纯 x64 场景只要求 x64 进程报告重定位后的活动布局。混合位数场景还要求 x86 子进程报告活动窗口。D3D8 至 D3D11 探针验证 DXMT 桥模块加载、顶点绘制、像素读回及设备重置或交换链尺寸调整。x64 场景还要求 Wine 在实际加载的图形 DLL 中识别到 ARM64EC 代码页。无人值守测试默认采用离屏窗口。

### WineMetalGL 兼容模式

在支持 Metal 的 Apple Silicon 上，使用包含 `runtime/winemetalgl/libwinemetalgl.dylib` 的运行包和新版 WGL 探针。默认 20 项中保留通用的 `wgl` 组，额外的 `wmgl` 组分别验证 32 位与 64 位游戏。构建和运行命令为

```sh
sh tests/wgl-probe/build.sh
python3 tests/guest-probe/macos_matrix.py --defaults --groups wgl wmgl
python3 -m tools.scenarios matrix target/harness/guest-macos/matrix.json \
    --driver macos --player-bin "$BUNDLE/UmeshuPlayer.app/Contents/MacOS/umeshu-player" \
    --runtime-dir "$BUNDLE/runtime" --manifest target/harness/guest-macos/manifest.json
```

`wmgl` 模拟只声明 OpenGL 3.1 版本的应用，要求 WineMetalGL 返回 4.6 兼容上下文。探针覆盖固定功能绘制、GLSL 1.40 多字符串着色器、客户端顶点、索引数组、非零缓冲区偏移及持久映射。绘制后同时核对程序读取的像素与宿主捕获的画面。每个场景还检查前后缓冲、空格键、退出和 Wine 进程清理。

通过 `UMESHU_MACOS_OPENGL=winemetalgl` 或 `UMESHU_MACOS_OPENGL=apple` 指定后端。Apple OpenGL 仅运行通用 `wgl` 组。启动器将运行包中动态库的绝对位置传给 Wine 驱动的 `UMESHU_WMGL_LIBRARY`。验收依据为实际渲染器和 `WMGL_PASS` 输出，宿主合成器的 Metal 状态仅反映画面呈现。

检验后端默认布局时，清除环境中的两个模式变量，使用以下命令生成默认配置场景，再执行前面的矩阵命令。

```sh
unset UMESHU_GUEST32_MODE UMESHU_SHARED_DATA_MODE
python3 tests/guest-probe/macos_matrix.py --defaults --groups basic mixed
```

场景会核对 `diagnostics.events` 中来自 `wine.virtual` 的 `guest_layout` 活动记录。x86 要求 `guest32_mode=window`，两种架构均要求 `shared_data_mode=relocated`。只有目标进程成功执行、返回预期值 42 且私有服务退出，才计为通过。
