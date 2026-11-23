# Umeshu 运行时设计

Umeshu 让玩家在 Android 上选择游戏目录，以全屏方式游玩 Windows 原版视觉小说和轻量 Unity 游戏。首批目标是带汉化 DLL 的 32 位视觉小说，以及使用 D3D11 的 64 位 Unity 游戏。硬件范围为搭载骁龙 8 Gen 2 或 8 Gen 3 的小米与 Redmi 手机。LunaBox 负责游戏库和元数据，Umeshu 负责执行游戏和呈现画面。

**首版采用原生 ARM64 Wine、两个 FEX 翻译模块和一个游戏 SurfaceView。** 复用 CPU 翻译是原有设计；本次调整将 Android 窗口交给绘图进程使用，让系统负责缓冲队列与最终合成。这样可以省去宿主应用逐帧接收图像的工作。整机功耗、帧耗时与输入延迟仍需真机测量。[Android SurfaceView 架构](https://source.android.com/docs/core/graphics/arch-sv-glsv)

## 执行环境

| 游戏程序 | Wine 与 FEX 的分工 | 首批兼容性检查 |
| --- | --- | --- |
| 32 位 x86 PE | 新式 WoW64 衔接 64 位 Wine。FEX 的 `libwow64fex.dll` 执行 x86 游戏代码及 i386 PE 模块 | 汉化启动器拉起游戏子进程，加载同位数代理 DLL，显示译文并读写存档 |
| 64 位 x86-64 PE | ARM64EC 是允许 ARM 原生模块与 x64 模块互调的 ABI。FEX 的 `libarm64ecfex.dll` 执行 x64 代码，编译为 ARM64EC 的 Wine 模块执行 ARM 指令 | Unity 加载原生插件，完成场景切换并播放音频；涉及函数入口的补丁逐款测试 |

Wine 的 Unix 侧面向 Android Bionic。上述组合可省去 x86 Linux 根文件系统。FEX 提供两种 PE 模块的构建方法，Android 打包仍需验证 Wine 版本、交叉工具链、依赖和装载位置。64 位 DXVK 可试编 ARM64EC 版本，以同版本 x64 DLL 作对照；32 位 D3D 游戏使用与进程兼容的 i386 DLL。Proton 的组件集成可供参照，首版以仓库固定的上游版本构建。[FEX 构建与 ABI 说明](https://wiki.fex-emu.com/index.php/Development:ARM64EC) · [上游版本清单](../upstream/versions.toml)

Android 应用持有 View、输入焦点和会话状态。每个会话有独立的原生游戏进程与 wineserver，Wine 负责 Windows 子进程。游戏进程与 ART 隔离；在目标系统检查 32 位地址空间、实际页大小、APK 原生可执行文件的启动方式以及 HyperOS 前后台管理。游戏导入使用 SAF 和应用私有目录，每款游戏单独管理 prefix 与存档。

## 一个游戏视图如何显示画面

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

默认使用 Wine 支持的同步机制，以 wineserver 等待作为对照。采样显示同步等待或忙等占用显著后，再分别试验用户态 ntsync、按游戏启用的计时调控。同步实验须通过多对象等待、互斥体持有者退出及跨进程清理测试。GPU 帧摘要只能在渲染后识别重复图像，自身也消耗算力。自建 AHardwareBuffer 交换链、宿主合成、超分和 ADPF 均以具体样本和测量结果决定是否引入。

`umeshu-profile` 根据 PE 位数、引擎文件和汉化特征生成配置。保留编码、字体替代、启动参数及代理 DLL 加载顺序。后续支持按游戏和补丁版本覆盖引擎通用规则，优先处理实际样本中的冲突。音频首版要求语音、音乐与音频焦点恢复正确；评估现有后端，按需接入 AAudio。视频按样本区分 DirectShow、Media Foundation 和游戏自带解码器，先验证 Wine 可复用的媒体实现，再判断是否需要 FFmpeg 或 MediaCodec。

Umeshu 采用 AGPL-3.0。上游组件按各自许可分发，修改以补丁存放于 `upstream/<名称>/patches/`。首期范围限于上述 Android 设备、视觉小说和轻量 Unity 游戏。实施顺序与验收方法见[阶段计划](stage.md)。
