# Umeshu 运行时设计

Umeshu 面向 Android、Linux 和 macOS，目标是从游戏目录启动带汉化 DLL 的 32 位视觉小说和使用 D3D11 的 64 位轻量 Unity 游戏。LunaBox 负责游戏库和元数据，Umeshu 管理启动配置、会话和存档。

## 各平台的执行环境

| 首批验证环境 | 执行 Windows 程序 | 窗口与图形 |
| --- | --- | --- |
| Android，ARM64 骁龙与 Adreno | Wine 的 Unix 侧面向 Bionic；两种位数分别接入 FEX | 单个 SurfaceView；GDI 使用窗口缓冲，D3D 使用 DXVK，按 Vulkan 特性与格式选择驱动 |
| Linux，x86-64 | 使用发行版 Wine 与 WoW64，x86 指令由处理器执行 | 复用 Wine 的 Wayland 或 X11 驱动，先验证 GDI，再验证 DXVK 与系统 Vulkan |
| Linux，AArch64，后续验证 | 评估原生 Wine 与 FEX 的 WoW64、ARM64EC 模块；Unix 库采用目标发行版的 ABI | 沿用 Linux 窗口驱动，按设备验证 Vulkan |
| macOS，Apple Silicon | 在支持 Rosetta 的系统上先验证面向 x86-64 macOS 的 Wine 构建；32 位 PE 另需该构建支持 WoW64 | 从 Wine 的 macOS 窗口驱动与 CoreAudio 起步；Unity 的 D3D11 后端单独选型，DXVK 与 MoltenVK 的特性匹配列入试验 |

Rosetta 翻译 Intel Mac 程序，Windows PE 的装载和 Win32 API 仍由 Wine 提供。Apple 公布自 macOS 28 起，仅为部分依赖 Intel 框架的旧游戏保留 Rosetta 功能，因此该方案用于限定系统版本的验证。面向后续系统的 Wine 与翻译器组合作为独立研究项。MoltenVK 将一部分 Vulkan 接口映射到 Metal，验证时需核对所选 DXVK 版本的必要特性。[Apple 的 Rosetta 支持范围](https://support.apple.com/en-us/102527) · [MoltenVK 项目说明](https://github.com/KhronosGroup/MoltenVK)

**共享范围。** 游戏识别和汉化规则描述主程序、PE 位数、DLL 加载顺序、编码及字体。宿主再结合 CPU、Wine 构建和设备能力选择执行与图形后端。FEX 内存序选项仅用于启用 FEX 的会话，Turnip 选项属于 Android 驱动选择。每个平台独立管理 Wine prefix 和本机依赖，共用游戏样本及存读档验收方法。桌面首版使用 Wine 自身的游戏窗口；Android 的 Surface、Binder 与生命周期由 Android 宿主负责。

## Android 原生构建与设备范围

Bionic 提供 Android 的 C 库和动态链接器。为了把 Wine 作为 APK 的原生组件运行，先以固定版本 Wine 的 Android 支持为起点，用 NDK 构建并验证 ARM64 Unix 加载器、wineserver、驱动及其宿主侧依赖。遇到缺失接口或装载差异时，先查可复用的 Android 补丁，再将实际需要的修改按组件保存。FEX 的 Windows DLL 与 DXVK 的 PE DLL 分别使用 Windows 目标工具链。Linux 和 macOS 各自使用本机的系统库及装载器。另一种 Android 方案是附带 glibc 用户空间运行 Wine，它需要另行解决系统库、图形与输入互通；当前优先验证 NDK 构建。[Android Bionic 说明](https://android.googlesource.com/platform/bionic/+/refs/heads/main/README.md) · [FEX 构建说明](https://wiki.fex-emu.com/index.php/Development:ARM64EC)

Android 以 ARM64 骁龙设备为目标，首批在多个品牌上采样 8 Gen 2 和 8 Gen 3。记录 SoC、GPU、系统 API 级别、内核页大小、Vulkan 驱动与实际支持的特性。品牌和型号用于标识测试记录，后端依据实际能力选择。其他骁龙代际按同一套样本逐项验证，再列入兼容清单。

**Wine 与运行时体积。** Android 上 PE 映像一律经 `pread` 读入匿名内存，不共享文件页，因此 PE 以 512 字节文件对齐链接；winegcc 默认给 ARM64 和 ARM64EC 模块按 64 KiB 填充磁盘上的各段。wineboot 会把内置模块复制进每个 prefix，这项设置同时减小运行时目录与每个 prefix。模块裁剪通过 `tools/wine_prune.py` 维护的白名单与自动 `IMPORTS` 传递闭包在 `configure` 阶段关闭所有游戏会话无关的模块（同时启用 `--disable-win16`、`--disable-po` 关闭 16 位模块与 49 语种资源目录，不删除上游源码目录）；VC6–VS2008 旧版 CRT 仅构建 `i386`（`--enable-<mod>=i386`），`shell32`/`user32` 图标资源精简为 16×16 单帧，NLS 仅保留区域/排序/规范化及常用 ANSI/CJK/OEM 代码页，缺失模块由 wine.inf 的伪 DLL 安装跳过。Wine 默认以 `-Os` 编译，FFmpeg 启用 `--enable-small`，FreeType、DXVK（仅保留 `d3d9`/`d3d11`/`dxgi`）与 Turnip 使用 `minsize`/`MinSizeRel`，Rust 发布产物启用 `opt-level = "s"` 与符号裁剪（`strip = "symbols"` + `llvm-strip`），FEX 保持 `-O3` 运行性能并仅做 `llvm-strip`。保留 ARM64EC 以支持 x64 游戏；把 x64 部分拆成按需安装的扩展包，待设备验证本轮裁剪后另行评估。

**prefix 共享模块。** wineboot 会把每个内置模块完整复制进 prefix，每款游戏各有一个 prefix，副本随游戏数量成倍增加。prefix 初始化后，宿主把 `drive_c/windows` 中与 `WINE_DLL_DIR` 模块逐字节相同的文件换成指向共享模块的符号链接，并删除指向已不存在模块的旧链接。Wine 每次更新 prefix 都会改写 `.update-timestamp`，下次启动时宿主再链接一次。游戏和安装程序常会覆盖 `system32` 中的文件，因此 wineserver 以写方式打开指向 `WINE_DLL_DIR` 的链接前，先换成私有副本；宿主只在 wineserver 带有这项保护的标记时才建立链接。fakedll 遇到内容与内置模块一致的文件时只读比较、保留链接，不再重写。各游戏的 prefix 仍分别用自己的区域设置运行 wineboot，宿主钩子不变；共用的预制模板要按区域设置区分，另行评估。经链接修改的文件时间、只读属性和扩展属性落在共享模块上，内容写入不受影响。

## Android 上的两种游戏位数

| 游戏程序 | Wine 与 FEX 的分工 | 首批兼容性检查 |
| --- | --- | --- |
| 32 位 x86 PE | 新式 WoW64 衔接 64 位 Wine。FEX 的 `libwow64fex.dll` 执行 x86 游戏代码及 i386 PE 模块 | 汉化启动器拉起游戏子进程，加载同位数代理 DLL，显示译文并读写存档 |
| 64 位 x86-64 PE | ARM64EC 是允许 ARM 原生模块与 x64 模块互调的 ABI。FEX 的 `libarm64ecfex.dll` 执行 x64 代码，编译为 ARM64EC 的 Wine 模块执行 ARM 指令 | Unity 加载原生插件，完成场景切换并播放音频；涉及函数入口的补丁逐款测试 |

在 Wine 中使用 FEX 的 PE 模块可省去 x86 Linux 根文件系统。FEX 提供两种 PE 模块的构建方法，Android 打包仍需验证 Wine 版本、交叉工具链、依赖和装载位置。64 位 DXVK 可试编 ARM64EC 版本，以同版本 x64 DLL 作对照；32 位 D3D 游戏使用与进程兼容的 i386 DLL。Proton 的组件集成可供参照，首版以仓库固定的上游版本构建。[FEX 构建与 ABI 说明](https://wiki.fex-emu.com/index.php/Development:ARM64EC) · [上游版本清单](../upstream/versions.toml)

Android 应用持有 View、输入焦点和会话状态。每个会话有独立的原生游戏进程与 wineserver，Wine 负责 Windows 子进程。游戏进程与 ART 隔离；在目标系统检查 32 位地址空间、实际页大小、APK 原生可执行文件的启动方式以及各厂商系统的前后台管理。游戏导入使用 SAF 和应用私有目录，每款游戏单独管理 prefix 与存档。

## Android 游戏视图

```mermaid
flowchart LR
    UI["应用 · SurfaceView"] -->|"创建或重建时交付 Surface"| W["绘图进程 · ANativeWindow"]
    G["GDI 或 cnc-ddraw 的 GDI 后端"] -->|"更新变化区域"| W
    D["D3D9 或 D3D11"] --> DX["DXVK"]
    DX --> WV["winevulkan 与 Wine Android 显示驱动"]
    WV -->|"Android Vulkan surface 与交换链"| W
    W --> Q["系统 BufferQueue"]
    Q --> SF["SurfaceFlinger"]
```

**窗口交付是首要验证项。** SurfaceView 提供的 Surface 代表缓冲队列的生产端。宿主持有 View，实际绘图进程需要取得本进程有效的 ANativeWindow 引用。API 34 起可通过 Binder 的 AParcel 传递原生窗口；普通 Unix socket 传递的文件描述符不能代表这个 Binder 对象。原型需验证在应用权限内，宿主如何同 exec 启动的进程建立 Binder 连接并交付窗口。Android 13 需单独验证，可先评估 Wine 现有窗口代理的 GDI 支持；Vulkan 需要驱动能够使用的真实窗口。无法取得时，记录受影响的系统与后端，再评估共享缓冲呈现。[Android NDK 原生窗口接口](https://developer.android.com/ndk/reference/group/a-native-window)

**二维游戏。** 从 Wine 的 `wineandroid.drv` 复用窗口表面与脏区计算。GDI 有变化时锁定窗口缓冲，按 `ANativeWindow_lock` **返回的**矩形更新像素并提交，该矩形可能比调用时请求的范围大。首次显示和窗口重建时重绘整幅画面。DirectDraw 先试用 cnc-ddraw 的 GDI 后端，记录静止画面期间整屏更新的来源，再决定是否修改主表面跟踪。软件绘制仍可能复制像素。[Wine 11 窗口表面实现](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/wineandroid.drv/window.c) · [NDK 脏区约定](https://developer.android.com/ndk/reference/group/a-native-window#anativewindow_lock)

**三维游戏。** DXVK 将 D3D 转为 Vulkan。补齐 Wine Android 显示驱动的 `pVulkanInit`、表面创建与销毁，以及 Win32 与 Android 表面扩展的映射。用 `vkCreateAndroidSurfaceKHR` 从窗口建立 VkSurfaceKHR，由选定驱动管理标准交换链。先测系统 Vulkan 驱动，再用同一程序比较固定版本的 Turnip，检查 DXVK 所需特性、纹理格式、呈现和耗电。保留在特定游戏上选用 Turnip 的能力。[Wine 11 窗口系统 Vulkan 接口](https://github.com/wine-mirror/wine/blob/wine-11.0/dlls/win32u/vulkan.c) · [Khronos Android 表面扩展](https://docs.vulkan.org/refpages/latest/refpages/source/VK_KHR_android_surface.html)

**窗口与输入。** 单 View 约束的是 Android 游戏画面的数量；Windows 侧保留 HWND、焦点和窗口所有权。先显示主窗口客户区。启动器移交主窗口或模态对话框取得焦点时，切换当前可交互窗口，关闭后恢复。需要同时可见的子窗口或弹窗列入兼容样本。每次仅允许一个生产者占用队列，GDI 与 Vulkan 切换时须解除原有连接，必要时重新创建 Surface。显示与触控共用等比缩放和黑边坐标计算，键盘及后续 IME 输入发给当前焦点窗口。

**生命周期。** Activity 前后台与 Surface 有各自的生命周期。宿主为每次窗口交付分配代号。销毁时协调绘图线程停止提交，释放旧交换链和窗口引用，丢弃迟到的旧代事件；重建后恢复窗口、交换链与输入映射。切后台还要暂停音频、停止游戏工作，恢复后再接受输入。测试覆盖 Surface 丢失、旋转、锁屏和游戏异常退出。[SurfaceView 生命周期](https://source.android.com/docs/core/graphics/arch-sv-glsv)

## 宿主与协议

Kotlin 外壳负责 SurfaceView、系统回调、SAF 与输入。Rust 宿主负责会话监管、视口计算与控制通信。协议 v1 包含握手、窗口几何、输入、生命周期和性能报告；已有的缓冲注册与帧提交消息保留给共享缓冲实验。标准呈现时，GPU 同步由交换链和 Android 缓冲队列处理。窗口代号、交付及释放确认的消息格式应在实现时统一定义于 `umeshu-protocol`，同步维护 C 头文件，遇到不兼容变更时递增 `PROTOCOL_VERSION`。

## 功耗与兼容性

阅读静止文本时，先分辨游戏是否重复绘制、是否提交新帧，以及线程是否持续轮询时钟。GDI 场景优先利用脏区跳过提交；D3D 场景先用游戏或 DXVK 的帧率限制。无触摸期间仍可能播放动画或语音。只有在实际内容与时序允许时才降低目标帧率，并记录输入到显示的延迟。屏幕刷新率请求与游戏帧率是两个独立控制量，需记录面板实际刷新率。[Android 刷新率接口](https://developer.android.com/ndk/reference/group/a-native-window#anativewindow_setframerate)

Android 缺少内核 `/dev/ntsync` 驱动，Wine 11 的 `inproc_sync` 路径在 `wineserver` 与 `ntdll.so` 中通过运行时 `dlopen("libumeshu_sync.so")` 接入用户态 `umeshu-sync`（共享 `memfd` + 跨进程 futex，零堆分配、不安装信号处理器、不改 `server/protocol.def`），将事件、信号量、互斥体等待与唤醒留在用户态完成；可通过 `UMESHU_SYNC=0` 回退至经典 wineserver 等待作为对照（宿主机存在 `/dev/ntsync` 时默认优先使用内核驱动，设为 `UMESHU_SYNC=1` 可强制对照用户态实现）。同步实现须覆盖多对象原子等待（`WaitAll`/`WaitAny`）、互斥体持有者退出遗弃（`EOWNERDEAD`）及异常进程退出清理。GPU 帧摘要只能在渲染后识别重复图像，自身也消耗算力。自建 AHardwareBuffer 交换链、宿主合成、超分和 ADPF 均以具体样本和测量结果决定是否引入。

`umeshu-profile` 根据 PE 位数、引擎文件和汉化特征生成配置。保留编码、字体替代、启动参数及代理 DLL 加载顺序。后续支持按游戏和补丁版本覆盖引擎通用规则，优先处理实际样本中的冲突。音频首版要求语音、音乐与音频焦点恢复正确；评估现有后端，按需接入 AAudio。视频按样本区分 DirectShow、Media Foundation 和游戏自带解码器，先验证 Wine 可复用的媒体实现，再判断是否需要 FFmpeg 或 MediaCodec。

Android 的 winmm 与 DirectMusic 在 Wine Unix 侧通过 `dlopen` 使用 `libumeshu_midi.so`。`python3 tools/upstream.py fetch --component timgm6mb` 校验紧凑型 General MIDI 音色库 `TimGM6mb.sf2` 与 GPL-2.0 许可声明，由 `runtime-bundle` 打入单一 AAR/APK。运行时自动解压并通过 `UMESHU_MIDI_SOUNDFONT` 传递路径（同时兼容手动覆盖安装的 `.sf2`/`.sf3`）。每个句柄在创建时独立解码一份音色库，所有通道组复用这份音色库，句柄销毁时释放。crates.io 的 OxiSynth 0.1.0 在处理 note-on 时可能在音频回调中分配内存。每个通道组有独立的 16 个 MIDI 通道和主音量，消息经有界队列进入音频回调。

Umeshu 采用 AGPL-3.0。上游组件按各自许可分发：Wine 在独立 fork 中维护并以 git submodule 引入 `upstream/wine`，其余上游组件的修改以补丁存放于 `upstream/<名称>/patches/`。三端优先验证视觉小说和轻量 Unity 游戏。实施顺序与验收方法见[阶段计划](stage.md)。
