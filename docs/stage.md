# Umeshu 实施与验收

Umeshu 首版在 Android ARM64 和 macOS Apple Silicon ARM64 上使用相同样本验收，覆盖带汉化补丁的 32 位视觉小说和使用 D3D11 的 64 位轻量 Unity 游戏。Android 面向骁龙与 Adreno 设备，在单个 `SurfaceView` 中显示游戏。macOS 使用自包含运行时和原生窗口。组件版本以 [versions.toml](../upstream/versions.toml) 为准，架构与技术取舍见[运行时设计](design.md)，管理器接入见[插件接入指南](plugin-integration.md)。

## 仓库职责与当前基线

| 位置 | 当前内容 | 职责 |
| --- | --- | --- |
| `crates/umeshu-profile` | PE 位数、7 类常见引擎、编码、代理 DLL、随包字体与光盘镜像识别，旧配置迁移 | 输出只读 `GameFacts` 与用户 `GameSettings`（均带 `schema_version`） |
| `crates/umeshu-launch` | 跨平台启动规划器、声明式覆盖（`LaunchOverrides`）、校验器与 `SettingsSchema` | 合并 `GameFacts`、`GameSettings`、`DeviceCaps`，产出无分支可落地的 `LaunchPlan` |
| `crates/umeshu-protocol` | v2 跨进程控制协议与同步维护的 C 头文件 | 定义握手、窗口几何、输入、生命周期、Surface 交付与确认消息 |
| `crates/umeshu-host` | 宿主会话、视口与触控映射、`PrefixStore`、离线 Wine 注册表修补、prefix 模板/暂存操作与共享模块符号链接 | 通过 Rust 接口与 C ABI 同时供桌面端 `umeshu-cli` 与 Android JNI 复用 |
| `crates/umeshu-cli` | 桌面后端可执行程序 `umeshu-backend`（CLI + NDJSON `serve`） | 供 macOS 游戏管理器探测环境、准备 prefix 与监管游戏进程 |
| `crates/umeshu-audio` | 原生 DirectSound 混音、NEON 重采样与浮点归一化 | 通过 Wine Unix 侧提升 2D/视觉小说音频混音效率并消除爆音 |
| `crates/umeshu-midi` | 基于 OxiSynth + `TimGM6mb.sf2` 的原生 MIDI 合成库 | 供 `wineaaudio`（winmm）与 `dmsynth`（DirectMusic）离线/低延迟合成 |
| `crates/umeshu-media` | 原生 ARM64 视频解码（`AMediaCodec` / 零拷贝 AHB）与色彩空间转换 | 配合裁剪版 FFmpeg 供 `winedmo` / `winegstreamer` 播放游戏影片 |
| `crates/umeshu-sync` | 零堆分配跨进程 `memfd` + futex 用户态 `ntsync` | 供 `wineserver` 与 `ntdll.so` 在缺少 `/dev/ntsync` 时降低同步开销 |
| `crates/umeshu-gl` | 原生 ARM64 OpenGL（EGL / Mesa Zink）桥接、WGL 上下文状态机与帧率控制 | 供桌面 OpenGL 游戏在 Android 上直译至 Vulkan 呈现 |
| `crates/umeshu-display` | Rust 分块变化跟踪与帧规划、Vulkan 计算核心和共享着色器 | 为 Android 的 `HostVulkanPresenter` 和 macOS 的 Vulkan Present Layer 提供静止帧跳过与 2 倍增量超分辨率处理 |
| `dxvk-native/` | 32 位 x86 COM 代理（`d3d8`–`d3d11` / `dxgi`）与 ARM64 原生 DXVK Unix 后端 | 降低 32 位 Direct3D 游戏转译开销并提供宿主模拟验证测试 |
| `platforms/android/umeshu/` | 单一全量运行时 AAR（`io.umeshu:umeshu-runtime`）：瘦身 Kotlin API 壳、钩子、AIDL、分进程 C++（`cpp/{host,vk_loader,probe}`）与内置运行时包 | 提供 `UmeshuRuntime`、`UmeshuSurfaceView` 与 `UmeshuGameActivity` |
| `platforms/macos/umeshu/` | 嵌入式 `UmeshuRuntime.framework` 与独立播放器 `UmeshuPlayer.app` | 提供 C ABI 和 `UmeshuMetalView`，支持独立运行或由管理器启动 `umeshu-player` |
| `apps/plugin-android/`、`apps/mobile/`、`bindings/flutter/umeshu/` | 独立 AIDL 插件 APK、Android 示例应用、Flutter 插件 | 分别服务第三方 Android 管理器、开发真机验收与 LunaBox 手机端 |
| `upstream/`、`tests/`、`tools/` | `upstream/wine` 子模块、其余上游版本清单与补丁、x86/x64 PE/GDI/DXVK/MIDI 探针与 Python 单测、验证与打包脚本 | 维护上游版本固定、Wine 裁剪、`verify.py` 宿主校验与 Release CI 打包 |

Cargo 工作区包含 11 个生产 crate。当前已完成原阶段 0（Bionic Wine + FEX 执行与跨进程 Surface 交付）、阶段 1A–1C 主干（`wineandroid.drv` 桥接、GDI 脏区、`cnc-ddraw`、DXVK / ARM64 原生 DXVK + Turnip 线性 AHB 呈现、`umeshu-gl` + Mesa Zink、原生 `clock_nanosleep` 帧率控制、AAudio/MIDI/FFmpeg/`umeshu-media`/`umeshu-sync` 接入）、Rust 核心下沉与 `platforms/android/` 目录整理以及全量单包分发骨架；以下 5 个部分为首版剩余待补齐的基础功能与验收项。

## 如何判断一次修改是否正确

| 要验证的行为 | 输入与通过依据 | 执行方式 |
| --- | --- | --- |
| 识别、规划、协议、显示、原生多媒体与同步 | 已知 PE 头、目录特征、设置项、C/Rust 结构体与边界用例；核对 `GameFacts`、`LaunchPlan`、线协议编解码、分块变化与帧规划、混音/MIDI/色彩转换/用户态同步语义 | `python3 tools/verify.py host`（CI 在 Ubuntu Linux 和 macOS 上运行宿主测试） |
| macOS 宿主合成器 | 确认报告中 `macos-host-compositor` 的退出码为 0 | 在 macOS 上且存在 `platforms/macos/umeshu/Makefile` 时，`python3 tools/verify.py host` 执行 `make -C platforms/macos/umeshu host-test` |
| Wine 的 x86 与 x64 探针 | 在临时 prefix 中检查 x86 和 x64 版 `cmd.exe` 的 PE 架构、退出码与进程架构输出 | 将包内的 `wine/bin` 置于 `PATH` 首位后执行 `python3 tools/verify.py wine` |
| Android 探针与显示/输入闭环 | `pe_probe`、`gdi_probe`（x86/x64）；核对色块点击、右键/滚轮、旋转重建、后台恢复与旧代丢弃 | 真机运行 `:mobile` 探针，并用 `python3 tools/build_android.py collect-device` 导出报告 |
| 真实游戏与能耗 | 固定游戏与补丁版本、存档与操作脚本；核对启动、标题可交互、语音/视频、存读档、前后台切换与功耗/帧时序 | 真机样本实测 + 阶段 2 对照记录（真实游戏素材留在仓库外） |

修复行为差异时，先记录最小输入与预期可观察结果，再用相同输入比较修改前后的构建并保留日志或报告。性能与节电改动须同时记录机制计数（如静止阅读期间的提交帧数、CPU 唤醒次数）和同设备耗能数据。场景设计参考 [Hitode 场景约定](https://github.com/hitode-project/hitode/blob/5c261179e24f8f6cdf3d359113b40c43ad5447b9/docs/spec/README.md#scenarios)。

---

## 初版剩余基础功能计划

按对首版可用性的影响分为 5 个部分，优先落地第 1、2 部分，再推进第 3–5 部分。

### 1. 输入与触控交互（代码已落地，待真机验收）

**已实现内容：**
- **右键、滚轮与触控板模式**：`TouchInputController` 与 `UmeshuSurfaceView` 已实现直点模式（`direct`，带短时多指防误触窗口）与相对触控板模式（`trackpad`，单指移动、单击左键、双击按住拖拽），两种模式均支持双指轻点右键、双指上下滑动滚轮及外接鼠标悬停/滚轮/右键，并支持通过 `LiveSettingsPatch` 与悬浮栏运行期切换 `direct` / `trackpad`。
- **软键盘与 IME 文本输入**：`umeshu-protocol`（Rust + C 头文件 + `wineandroid.drv`）已新增 `UMESHU_INPUT_UNICODE_CHAR = 7`（兼容既有 32 字节 `umeshu_input_event_payload` 布局，通过 `KEYEVENTF_UNICODE` 注入含辅助平面代理对在内的完整 Unicode 字符）；`UmeshuSurfaceView` 已实现 `onCreateInputConnection`、软键盘显隐入口（`showSoftKeyboard`/`hideSoftKeyboard`/`toggleSoftKeyboard`），并补齐修饰键、F1–F12、导航/编辑键、小键盘及常用标点映射。
- **视觉小说快进快捷键（`fast_forward_mode`）**：`PresentationPlan`、`LaunchOverrides` 与 `LiveSettingsPatch`（含 Android AAR 与 Flutter 绑定）均已透传 `fast_forward_mode`（`hold` / `toggle`）；`UmeshuGameActivity` 与 `:mobile` 已提供快进按钮（默认映射 `VK_CONTROL`，可配置）与键盘入口，且在切后台、切模式或会话销毁时自动释放按住的按键与鼠标状态。

**真机验收通过依据：**
- 在 GDI 探针与真实 32 位视觉小说中，可稳定触发右键打开菜单、滚轮翻看历史对话，并可在触控直点与触控板模式间热切换；
- 在游戏命名或存档备注框中呼出系统输入法并输入 ASCII 与中文/日文字符，游戏内正确显示；
- `hold` 模式下松手即停、`toggle` 模式下点击启停快进，切后台或退出会话时自动释放按住的按键状态。

---

### 2. 前后台生命周期与音频焦点

**现状。** `UmeshuGameActivity.onPause` 仅通知 `wineandroid.drv` 收到 `UMESHU_LIFECYCLE_PREPARE_BACKGROUND`，后者只将 `foreground = FALSE` 并递增 `input_epoch`；Android 宿主未申请/监听 `AudioManager` 音频焦点，`wineaaudio.drv` 也未接入 `UMESHU_HOST_SOCKET`（协议中的 `UMESHU_ROLE_WINEAAUDIO_DRV` 尚未启用）。

**待实现项：**
- **音频焦点与后台暂停音频**：在 Android 宿主侧接入 `AudioManager` 音频焦点请求与丢失/恢复回调；让 `wineaaudio.drv`（含 MIDI 渲染流）连接 `UMESHU_HOST_SOCKET`（`UMESHU_ROLE_WINEAAUDIO_DRV`）或响应宿主生命周期/焦点状态，在切后台、来电或失去音频焦点时暂停 AAudio 输出，返回前台并重获焦点后无缝恢复，避免爆音或卡死。
- **后台降载 / 暂停游戏工作**：评估并补齐切后台时向目标窗口发送失焦状态及可选的渲染/主循环节流或挂起机制，防止游戏在后台持续空转耗电；恢复前台后重建 Surface 并恢复输入与呈现。

**通过依据：**
- 播放语音与 BGM 期间按 Home 切后台、锁屏或被其他媒体应用抢占焦点时，声音在可感知延迟内静音/暂停；返回游戏后音频与画面正常续播、无爆音和死锁；
- 切后台静止 1 分钟内无多余帧提交，后台 CPU 占用明显下降，恢复前台后可继续正常交互与存读档。

---

### 3. 已声明配置项落地

**现状。** `GameSettings` 与 `SettingsSchema` 中已声明多项基础设置，但部分字段仅停留在规划或序列化层，尚未在执行器与呈现层闭环生效。

**待实现项：**
- **光盘镜像挂载（`disc_images`）**：在 `umeshu-launch`、`PrefixManager`（Android）与 `umeshu-cli`（桌面）中实现 `disc_images` 消费方案，为需要检测光盘的视觉小说在 prefix 内建立可访问的虚拟光驱目录/盘符映射与注册表驱动器类型声明（绝不修改 `gameDir`）。
- **屏幕方向控制（`orientation`）**：在 `UmeshuGameActivity` 与 `LiveSettingsPatch` 中消费 `LaunchPlan.presentation.orientation`（`auto` / `landscape` / `portrait`），启动时设置并支持运行期热切换 `requestedOrientation`。
- **帧率限制与屏幕刷新率请求**：macOS 通过 `dxvk.conf` 中的 `d3d9.maxFrameRate` 和 `dxgi.maxFrameRate` 应用 `frame_rate_cap`。Android 使用系统 Vulkan 时（`turnip=off`）仍需补充相应设置。在 Android 呈现层按目标帧率与面板能力接入 `ANativeWindow_setFrameRate`，实测面板刷新率。
- **超分辨率滤镜（`upscaler`）**：在相同场景对比 `off`、`fsr1` 和 `anime4k_fast`，按[增量呈现与超分辨率方案](../incremental-present-upscaling-plan.md) 核对局部更新画质和功耗。

**通过依据：**
- `umeshu-launch` 单元测试覆盖 `disc_images` 规划与非 Turnip / 桌面端 `dxvk.conf` 帧率写入；
- 真机上切换 `orientation` 立即按指定方向锁定，且 Surface 重建后画面与触控坐标准确；
- 在需要光盘检查的视觉小说样本上挂载镜像后可通过校验进入游戏；在系统 Vulkan / 桌面 DXVK 样本上 `frame_rate_cap = 30/60` 实际生效。

---

### 4. 多窗口与 macOS 自包含运行时验收

**窗口与输入。** Android 的 `wineandroid.drv` 随焦点切换主窗口。使用启动器移交主窗口、独立工具栏、保存确认弹窗和双窗口渲染样本，验证 `umeshu_bridge.c` 对焦点和尺寸变化的处理。关闭弹窗后，主窗口应恢复显示并接收触控和键盘事件。macOS 端还需验证 `virtual_desktop` 配置能转换为 Wine 虚拟桌面参数或注册表项。

**macOS Apple Silicon ARM64。** 在没有预装 Wine 和 Rosetta 的设备上，将 `UMESHU_RUNTIME_DIR` 指向[随包运行时](plugin-integration.md)，通过 `umeshu-backend` 检查组件并启动样本。核对 Wine 与 `wineserver` 均来自包内的原生 ARM64 构建，窗口与音频分别由 `winemac.drv` 和 `winecoreaudio.drv` 提供。

**两种分发方式的验收。** 对照 Android 的嵌入式 AAR 与独立插件 APK，解压 macOS 发布归档，按 `manifest.json` 中的 `framework` 和 `player_app` 检查两个目录。确认框架符号链接有效，播放器保留执行权限。两种模式均使用 `umeshu-host` 与 `umeshu-display`，在相同样本上核对视口和画面更新。Android 使用 `SurfaceView`、`ASurfaceControl` 与 `AHardwareBuffer`，macOS 使用 `CALayer`、`IOSurface` 与 Metal。

| 验收场景 | 通过依据 |
| --- | --- |
| 嵌入框架 | 管理器通过 C ABI 创建 `UmeshuMetalView`，调整窗口大小后画面比例与指针映射正确 |
| 独立播放器 | 分别从 Finder 和管理器启动 `UmeshuPlayer.app`，检查菜单栏与悬浮 HUD，退出后能再次启动 |
| 实时显示设置 | 在 MoltenVK 上启用 `VK_LAYER_UMESHU_display`，游戏运行期间修改 `UMESHU_DISPLAY_CONFIG_FILE` 指定文件中的 `damage_overlay`，观察变化区域标记随设置显示或隐藏 |
| 32 位汉化视觉小说 | WoW64 通过 FEX 的 `libwow64fex.dll` 执行 x86 代码，GDI 与 `cnc-ddraw` 样本正确显示文字及菜单。另用 32 位 Direct3D 样本核对 x32 DXVK |
| 64 位 Unity D3D11 游戏 | ARM64EC 通过 FEX 的 `libarm64ecfex.dll` 执行 x64 代码，ARM64EC DXVK 经内置 MoltenVK 正确显示画面 |
| Vulkan 增量呈现 | 确认 `VK_LAYER_UMESHU_display` 加载包内的 `libumeshu_display_vk_layer.dylib`。静止时跳过重复帧，局部变化时 2 倍增量超分辨率输出与整帧结果一致，调整窗口大小后首帧完整刷新 |

两款游戏均须完成音频播放、键鼠操作、存读档与再次启动。记录 macOS 版本、芯片型号、运行时组件版本、会话日志与样本结果。

---

### 5. 兼容规则扩展与首版验收

**现状。** `umeshu-profile` 目前仅有 7 类引擎的通用启发式识别；`umeshu-sync` 与裁剪版 FFmpeg / `umeshu-media` 已合入代码并进入构建，但跨机型、跨系统版本及阶段 2 量化能耗对照仍待补齐。

**待实现项：**
- **按游戏 / 补丁版本的规则覆盖机制**：在 `umeshu-profile` 或 `umeshu-launch` 中设计轻量、声明式的按游戏指纹/补丁特征覆盖规则层（覆盖编码、DLL 顺序、图形通路、字体或特定环境变量），优先解决真实样本中与通用引擎规则冲突的个案，不把一次性特判硬编码到 Android 执行器中。
- **跨设备与系统版本兼容矩阵**：按目标范围完成多品牌骁龙 8 Gen 2、8 Gen 3 以及 Android 13（API 33）与 Android 14+（API 34+）的真机验证，记录 SoC、Adreno 型号、内核页大小、系统 Vulkan vs Turnip 能力差异及 Surface 交付方式（AParcel / Java Surface / 共享 AHB 回退）。
- **新近合入核心子系统的真机回归**：在真实视觉小说（含 OP/ED 影片、语音、MIDI）和 64 位 Unity 游戏上专项验证 `umeshu-sync`（对比 `UMESHU_SYNC=1` 与 `UMESHU_SYNC=0` 的稳定性与退出清理）以及 FFmpeg / `umeshu-media` 解码与色彩转换。

**通过依据：**
- 至少覆盖 2 个以上品牌的骁龙 8 Gen 2 / 8 Gen 3 设备及 Android 13 样本，保留导出的 `collect-device` 报告、会话日志与异常退出重开记录；
- `umeshu-sync` 开启状态下多款样本长时间运行与异常终止无死锁、无句柄泄漏，对比关闭状态有可复现的同步开销下降或持平表现。

---

## Android 阶段 2：测量与节能

使用同一游戏存档、分辨率、亮度、音量和温度起点，分别测量静止阅读、自动播放含语音文本、Unity 持续动画及后台恢复。对同一时长场景重复测量；固定其余变量，每次只改变一项开关。

| 要判断的问题 | 记录方法与取舍 |
| --- | --- |
| 省了多少电 | 记录整机平均功率或固定时长耗能、测量来源与重复波动；优先使用功率计或设备电量计，CPU 占用仅用于定位原因 |
| 少做了哪些工作 | 用 Perfetto 与帧计数比较绘制次数、队列提交次数、CPU 唤醒、GPU 活跃时间以及面板实际刷新率 |
| 游戏体验是否受影响 | 比较帧间隔中位数与 P95、触摸到首个画面变化的延迟，人工核验语音连续性、动画节奏与热降频 |

优先验证 GDI 脏区、DXVK 帧率限制、屏幕刷新率请求（`ANativeWindow_setFrameRate`）与用户态同步（`umeshu-sync`）。仅在耗能改善超过测量波动、且帧时序与交互满足样本要求时设为默认策略；分块差分与增量超分辨率处理按同一标准评估，ADPF 另行验证。

## Android 与 macOS 回归及管理器接入

每次发布或升级上游组件版本前，分别验证 LunaBox 和第三方管理器的嵌入模式与独立插件模式。

1. `python3 tools/verify.py host` 全部通过（含 `wine_prune.py verify`、全工作区 clippy 与 C ABI / 协议单测）；
2. 在 macOS Apple Silicon ARM64 上按第 4 节验证框架嵌入与独立播放器启动，使用 `umeshu-backend` 完成 x86 和 x64 游戏回归与 Vulkan 呈现检查。
3. Android 在登记设备清单上完成单包 AAR / 插件 APK 的冷启动解压、导入、启动、实时调参（缩放/帧率/触控/方向）、前后台切换与异常退出恢复回归。
