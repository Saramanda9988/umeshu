# Umeshu 实施与验收

Android 的首个里程碑是在一个 SurfaceView 中游玩带汉化补丁的 32 位视觉小说和使用 D3D11 的 64 位轻量 Unity 游戏。Linux 与 macOS 使用相同的游戏样本，各自通过桌面验收。组件版本以 [versions.toml](../upstream/versions.toml) 为准，技术取舍见[运行时设计](design.md)。

## 仓库职责

| 位置 | 当前内容 | 首次接入时的职责 |
| --- | --- | --- |
| `crates/umeshu-profile` | PE 位数、引擎与汉化特征识别，启动配置与桌面测试 | 生成位数、代码页、DLL 加载顺序和 Unity 参数，供各宿主选择执行环境 |
| `crates/umeshu-protocol` | v1 消息定义、编解码与 C 头文件 | 管理握手、窗口状态、输入和生命周期；统一定义窗口交付所需的控制消息 |
| `crates/umeshu-host` | 等比视口计算和坐标测试，另有尚待接入的 socket 传输源文件 | 监管游戏进程，对接 Android 窗口生命周期、焦点和输入 |
| `crates/umeshu-wsi`、`crates/umeshu-sync` | 实验源文件，尚待接入 Wine | 分别用于验证共享缓冲呈现和用户态同步，按实验单独构建 |
| `upstream/` | 固定版本清单，本地检出的源码供检查与构建 | 对现有 Wine 驱动和其他上游组件的修改均保存为补丁 |
| `tools/` | 桌面验证入口与报告 | 随原型加入构建与打包命令 |
| 计划中的 `android/` | 随首个原型建立 | Kotlin AAR 和测试应用 |

Cargo 默认构建 host、profile 和 protocol。全工作区检查覆盖五个包的当前 crate 入口；实验目录中尚未从入口引用的源文件需要在各自接入时单独验收。

## 如何判断一次修改是否正确

| 要验证的行为 | 输入与通过依据 | 当前执行方式 |
| --- | --- | --- |
| 游戏识别、视口、控制协议 | 已知 PE 头、引擎文件名、屏幕与内容尺寸；分别断言启动配置和坐标。用 C 头文件生成握手字节，在 Rust 端核对版本、消息类型、进程号与角色 | `python3 tools/verify.py host`，也在 Linux 与 macOS CI 执行 |
| 桌面 Wine 的两种位数 | 创建独立 prefix，读取两个 cmd.exe 的 PE 机器类型，分别执行并核对退出码和进程报告的架构 | `python3 tools/verify.py wine`，使用开发机的 Wine，作为比较 Umeshu 启动器时的对照 |
| Android 显示与输入 | 自制小程序按点击位置切换带编号的色块；比较预期色块、触点与帧号，保存重建前后截图、绘图进程号与 Surface 代号 | 待显示原型接入后在骁龙设备运行 |
| 真实游戏与能耗 | 固定存档、操作顺序、游戏和补丁版本；区分启动、标题可交互、语音、存读档和章节完成。设备记录延迟与耗能，人工核验语音中断和操作手感 | 待平台运行时接入，使用本地游戏副本及阶段 2 的测量方法 |

协议检查当前覆盖 C 与 Rust 的握手边界。随新消息接入，添加两端交互对应的测试。桌面 Wine 对照覆盖控制台程序，后续将同一公开样本交给 Umeshu 会话入口，比较启动结果、输出与退出状态。真实游戏素材留在仓库外。

对于具体缺陷，在修改前后的构建上执行相同场景，保存输入、判定条件和两份运行结果。性能修改还要记录机制对应的计数，例如相同阅读区间的提交帧数；评价节电效果需要同设备的耗能记录。Hitode 采用自制程序与主分支构建比较，对 Umeshu 的场景设计有参考价值。[Hitode 场景约定](https://github.com/hitode-project/hitode/blob/5c261179e24f8f6cdf3d359113b40c43ad5447b9/docs/spec/README.md#scenarios)

## 桌面验证

Linux x86-64 先用现有 Wine 建立对照，记录发行版、Wine 版本、窗口与音频驱动。macOS 首批验证 Apple Silicon，记录系统版本、Wine 构建架构、Rosetta 可用性与图形后端。在各自环境分别启动 32 位与 64 位测试 PE，然后用同一组游戏验证汉化 DLL、显示、音频、输入与存读档。Unity 样本须完成 D3D11 场景切换。Windows 启动器拉起子进程后，检查游戏退出与再次启动。

将通过的宿主架构、系统版本和游戏样本分别登记。Linux AArch64 另行验证原生 Wine 与 FEX，macOS 后续版本独立验证翻译器。桌面验收可以与 Android 原型并行开展。桌面专属代码随首个可运行的宿主入口加入仓库。

## Android 阶段 0　执行与显示原型

**执行试验。** 首批测试覆盖骁龙 8 Gen 2、8 Gen 3 和至少两个品牌，记录 SoC、Adreno 型号、Vulkan 驱动、系统 API 级别、页大小、NDK、Wine 与 FEX 版本及实际加载的模块。先验证 NDK 构建的 Wine Unix 加载器与 wineserver 能在 APK 环境启动，再分别运行输出可核对结果的 x86 和 x64 控制台 PE，检查子进程及所需宿主库的装载。区分启动失败、模块位数错误和翻译异常。

**显示试验。** 宿主创建一个 SurfaceView。由独立原生进程取得生产端，分别用 GDI 所需的 CPU 缓冲接口和 Vulkan 交换链显示有序号的色块。验证触点与画面坐标、生产者切换、旋转后重建、后台恢复及旧代停止提交。API 34 及以上验证 Binder 建连与原生窗口传递；Android 13 单独记录可用方法。如果窗口交付失败，先查明是连接、窗口有效期还是驱动所致，再用共享缓冲实验比较。仅在同进程显示的色块不能验收跨进程呈现。

**通过条件。** 两代目标机均有两种 PE 的输出、绘图进程身份和两种生产者的可见图像记录。标明测试覆盖的 Android 版本、Vulkan 驱动及组合限制。驱动缺失必要特性时，以同一示例比较 Turnip。

## Android 阶段 1　两款游戏

先接入 32 位 GDI 或 DirectDraw 视觉小说。完成游戏导入、prefix 准备、窗口移交、汉化 DLL 加载、点击推进、语音播放和存读档。静止文本期间记录脏区和实际提交次数，重建窗口后确认文字与背景完整。

再以 64 位 Unity 游戏验证 DXVK。先通过 Win32 Vulkan 示例验证 Wine 的 Android 表面适配，再加载 D3D11 游戏，核对实际使用的 DXVK 模块架构、驱动、纹理格式和显示模式。测试启动器、模态窗口、场景切换、连续触控及音频焦点变化。

里程碑 1A：打通 Wine 显示与触控闭环（wineandroid.drv ↔ UmeshuSurfaceView）
在 upstream/wine/patches/ 编写 0003-wineandroid-umeshu-surface-bridge.patch：让独立运行的 Wine 进程（无 JavaVM）通过 Umeshu 控制 socket + Binder AParcel（ANativeWindow）连接宿主 UmeshuSurfaceView，把 Win32 窗口 GDI 画面直接提交到 ANativeWindow，并把宿主传来的 UMESHU_MSG_INPUT_EVENT 注入 Wine 鼠标/点击事件。
在 tests/ 新增一个极简 Win32 GDI 窗口探针（tests/gdi-probe/），先脱离版权游戏验证「真机上 Wine Win32 窗口 → 出图到 UmeshuSurfaceView → 点击响应 → 旋转/后台恢复」。
里程碑 1B：接入 umeshu-profile + 游戏会话管理 + cnc-ddraw + 字体/音频
把 Rust umeshu-profile 通过 JNI 暴露给 :umeshu，实现游戏目录扫描、PE 位数/引擎/汉化 DLL 识别、PrefixManager 与 GameSession 启动监管（含异常退出清理和重开）。
在 apps/mobile 加上选择/导入游戏目录并启动的最小界面，补齐中文字体映射、cnc-ddraw（GDI 后端）和 Wine Android 音频输出。
里程碑 1C：64 位 Unity + DXVK（Vulkan）
补齐 wineandroid.drv Vulkan surface 桥接（vkCreateAndroidSurfaceKHR 走同一 ANativeWindow）与 DXVK 打包，跑通 64 位 Unity 游戏。

**通过条件。** 两款游戏均从 Android 测试应用进入同一个游戏视图，能按正确坐标交互，切至后台再返回后能继续操作。记录一次游戏子进程异常退出后的资源释放与再次启动。保存样本版本、补丁版本和日志，供后续对照。

## Android 阶段 2　测量与节能

使用同一游戏存档、分辨率、亮度、音量和温度起点，分别测静止阅读、自动播放含语音的文本、Unity 持续动画及后台恢复。对同一时长的场景重复测量；固定其他条件，每次只改变一项设置。

| 要判断的问题 | 记录方法与取舍 |
| --- | --- |
| 省了多少电 | 记录整机平均功率或固定时长耗能、测量来源与重复测量的波动；优先使用功率计或设备支持的电量计。CPU 占用只用于定位原因 |
| 少做了哪些工作 | 用 Perfetto 与帧计数比较绘制次数、队列提交次数、CPU 唤醒以及可获得的 GPU 活跃时间，同时记录实际刷新率 |
| 游戏体验是否受影响 | 比较帧间隔中位数与 P95、触摸到首个画面变化的延迟，检查语音连续性、动画节奏与热降频 |

先测 GDI 脏区、DXVK 帧率限制和刷新率请求。观察到明显轮询或同步开销后再启用对应实验。仅在耗能改善超过测量波动、帧时序与交互符合该样本要求时采用新设置。共享缓冲、帧摘要、超分和用户态 ntsync 分别与首版配置比较；记录改善、退化和适用游戏。

## 三端兼容性与 LunaBox 接入

扩大带汉化补丁的视觉小说与轻量 Unity 样本集，按失败样本补充字体映射、IME、影片解码与按游戏覆盖的配置规则。向 LunaBox 提供启动、暂停、恢复、退出及存档目录接口，每次升级使用各端通过验收的样本回归测试。Android 按 SoC、系统及驱动组合扩充设备清单。
