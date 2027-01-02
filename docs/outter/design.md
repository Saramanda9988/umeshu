# Umeshu 运行时设计

> 最后更新：2027-01-02 17:37 +08:00

Umeshu 面向 Android ARM64 和 macOS Apple Silicon ARM64，目标是从游戏目录启动带汉化 DLL 的 32 位视觉小说和使用 D3D11 的 64 位轻量 Unity 游戏。游戏管理器（如 LunaBox）负责游戏库、界面与元数据，Umeshu 负责识别游戏、生成启动方案、管理 prefix、监管会话并呈现画面。

## 各平台的执行环境

| 目标环境 | 执行 Windows 程序 | 窗口与图形 |
| --- | --- | --- |
| Android，ARM64 骁龙与 Adreno | Wine Unix 侧面向 Bionic；32 位经新式 WoW64 + FEX，64 位经 ARM64EC + FEX | 单个 `SurfaceView`；GDI / `cnc-ddraw` 走共享内存脏区呈现，D3D9 / D3D11 经 DXVK + `libumeshu_vk_loader.so` 走 Turnip 或系统 Vulkan 交换链 |
| macOS，Apple Silicon ARM64 | 随包提供原生 ARM64 Wine 与 FEX，分别通过 WoW64 和 ARM64EC 执行 x86 和 x64 游戏 | 默认宿主呈现（`UMESHU_MACOS_PRESENT=host` + `UMESHU_HOST_SOCKET`）：`winemac.drv`、`umeshu-dxmt` / `winemetal` 与 `VK_LAYER_UMESHU_display` 经离屏通路输出到 `UmeshuMacHost` / `UmeshuMetalView`；支持 `--presentation wine`（`UMESHU_MACOS_PRESENT=wine`）回退传统 Wine 窗口；`winecoreaudio.drv` 输出音频 |

**Windows 模块的执行方式。** FEX 按指令架构转译游戏与 DLL 中的 x86 或 x64 代码。32 位游戏优先经 x86 代理调用 ARM64 图形库。64 位游戏优先加载 ARM64EC 图形 DLL，其 ARM 指令在处理器上原生执行。兼容包缺少相应组件时，加载 x64 DLL 仍需 FEX。Android 使用 DXVK，macOS 默认使用 DXMT。

**macOS 自包含运行时。** 后端从 `UMESHU_RUNTIME_DIR` 选择随包 Wine 和 `wineserver`。普通签名包使用重定位共享页，WoW64 在高地址预留客体窗口。Wine 使用原生 16 KiB 宿主页，Windows 客体页为 4 KiB。固定共享页仍需 Apple 的 `com.apple.developer.cross-architecture-support` 授权。

**共享前缀模板。** 发布构建以同一版本 Wine 生成一份基础注册表与目录结构。宿主为每个游戏创建独立的可写前缀，配套安装平台驱动、系统模块与 FEX，并禁用 Wine 自动更新。游戏存档和用户配置归各自的前缀所有。

DXMT 将 Direct3D 8–11/DXGI 直接转译为 Metal，DXVK 则将 Direct3D 转换为 Vulkan。`crates/umeshu-display` 的 Vulkan Present Layer `VK_LAYER_UMESHU_display` 由 `libumeshu_display_vk_layer.dylib` 提供：在传统窗口模式下衔接 [MoltenVK](https://github.com/KhronosGroup/MoltenVK) 执行静止帧跳过与 2 倍增量超分；在宿主模式（`UMESHU_MACOS_PRESENT=host`）下改用层内虚拟离屏交换链向宿主提交 1× 原生分辨率 RGBA8888，交由宿主 Metal 合成器统一完成差分、超分与后处理。运行时目录和当前后端的探测范围见[插件接入指南](plugin-integration.md)。

**宿主与分发方式。** 游戏管理器可以在自己的窗口中嵌入游戏视图，也可以启动独立插件，由插件管理游戏窗口。

| 平台模块 | 嵌入模式 | 独立插件模式 |
| --- | --- | --- |
| `platforms/android/umeshu/` | 运行时 AAR 提供 Kotlin 接口和 `UmeshuSurfaceView` | 独立插件 APK 通过 AIDL 接收请求，由 Activity 显示游戏 |
| `platforms/macos/umeshu/` | `UmeshuRuntime.framework` 提供 C ABI 和 `UmeshuMetalView` | `UmeshuPlayer.app` 中的原生播放器 `umeshu-player` 支持独立运行和管理器启动，提供菜单栏和悬浮 HUD |

**共享模块与配置分层。** Android 和 macOS 共用 Rust 实现的游戏识别、启动规划和 prefix 文件管理。

- `umeshu-profile` 扫描游戏目录，输出带 `schema_version` 的只读 `GameFacts`（主程序与候选列表、PE 位数、引擎家族、编码、推荐图形通路、代理 DLL、随包字体、既有图形配置与光盘镜像候选），并定义可序列化的用户设置 `GameSettings`（含旧版配置迁移）。
- `umeshu-font` 统一提供 OpenType/TrueType/TTC `name` 表解析、Windows/Unity/视觉小说字体别名目录、轻量虚拟别名 `.ttc` 合成与缓存，以及同时覆写 GDI `FontSubstitutes` 与 `HKCU\Software\Wine\DirectWrite\Replacements` 的注册表规划。
- `umeshu-launch` 将 `GameFacts`、`GameSettings` 与宿主探测的 `DeviceCaps` 合并为确定性的 `LaunchPlan`（含命令参数、环境变量、`prefix_env_paths`、暂存文件、写入配置、注册表项、显示与呈现参数、运行期控制通道与告警），同时提供声明式覆盖合并（`LaunchOverrides` / `apply_overrides`）、`validate_plan` 与供管理器渲染界面的 `SettingsSchema`。
- `umeshu-host` 承接与平台无关的宿主存储与文件操作：`PrefixStore`（前缀清点、文件锁、重置/删除与存档发现）、离线 Wine v2 注册表修补与后台服务裁剪（`wine_registry`）、模板克隆/目录补齐（含 `AppData/Local/Temp`）/运行时链接/文件暂存与实时帧率控制（`prefix_ops`）、共享模块符号链接（`prefix_links`）、受管光盘镜像挂载与陈旧挂载清理（`disc_image`）、`gm.dls` 准备（`gm_dls`）、视口/触控几何计算以及跨平台结构化诊断接收与归类（`diagnostic_wire` / `diagnostics`），并通过稳定的 C ABI（`umeshu_host.h`）供 Android JNI 与桌面端 `umeshu-cli` 共用。
- `umeshu-display` 通过 C ABI 提供 8×8 分块变化跟踪、自适应 tile-diff 直通、多槽位多区域脏区债务与帧处理计划，Android 使用 `libumeshu_display.so`，macOS 使用 `libumeshu_display.dylib`。Android 的 `HostVulkanPresenter` 与 macOS 的 Vulkan Present Layer / Metal 合成器共用显示规划与着色器语义，支持静止帧跳过、2 倍增量超分辨率（FSR1 / Anime4K Fast）、自适应去抖动（`dedither`）、复古显示风格（`crt` / `lcd` / `warm_paper`）与非破坏性脏区叠加调试。
- 各平台执行器（Android 侧 `platforms/android/umeshu` 的 Kotlin 壳，桌面侧 `umeshu-cli`）仅负责平台资产解压、进程拉起、UI/输入与钩子编排，不再分散硬编码图形或引擎分支，也绝不向游戏目录 `gameDir` 写回生成配置。FEX 内存序、Turnip 参数等仅在对应平台和架构生效；每个平台独立管理 Wine prefix 和本机依赖。

## macOS 宿主呈现、合成与实时显示设置

macOS 原生合成器复用 `umeshu-host` 的视口计算和 `umeshu-display` 的帧处理计划。在 `UmeshuMetalView` 中，`IOSurface` 共享图像缓冲区，Metal 处理图像（含自适应 tile-diff、2 倍超分、去抖动与复古风格，并带同等 CPU 回退路径），`CALayer` 将画面合成到窗口中，支持弹出窗口呈现、按需零常驻开销截图（`umeshu_macos_host_capture_rgba`/`png`）、人工输入观测回调以及跨线程按住按键/快进释放。Android 宿主则在 `SurfaceView` 中通过统一的 `ASurfaceControl` 层级提交 `AHardwareBuffer` 图像。

- **宿主呈现模式（`UMESHU_MACOS_PRESENT=host` + `UMESHU_HOST_SOCKET`，`UmeshuPlayer.app` 默认启用）**：`winemac.drv/umeshu_host.c` 复用与 `wineandroid.drv` 共享的 `umeshu_bridge.h` 接管 GDI、输入转发与窗口路由（导出 `umeshu_macdrv_window_id`）；DXMT / Metal（`crates/umeshu-dxmt` 与 `upstream/dxmt` `winemetal`）与 Vulkan / MoltenVK（`VK_LAYER_UMESHU_display` 虚拟离屏交换链）共用纯 C++ 发送器 `macos_frame_sender.hpp`，通过 v2 可选特性 `UMESHU_FEATURE_FRAME_RELEASE` 协商逐帧释放确认，将 1× 原生 RGBA8888 帧提交给 `UmeshuMacHost` 统一合成。
- **传统窗口回退（`--presentation wine` / `UMESHU_MACOS_PRESENT=wine` 或未设 `UMESHU_HOST_SOCKET`）**：完整保持原 `winemac.drv` 自管 Cocoa 窗口行为。此时 MoltenVK 上启用 `VK_LAYER_UMESHU_display` 可通过会话级 `UMESHU_DISPLAY_CONFIG_FILE`（最多每秒重读一次）在运行期调整静止帧跳过、超分辨率滤镜、去抖动（`dedither`）、复古显示风格（`style`）与变化区域标记，切换超分时通过 `VK_ERROR_OUT_OF_DATE_KHR` 触发交换链重建。

## Android 原生构建、打包与设备范围

Bionic 提供 Android 的 C 库和动态链接器。Wine 在独立 fork（`upstream/wine` 子模块，分支 `umeshu-12.0`）中面向 NDK/Bionic 构建，Mesa 与 DXMT 分别维护于 `upstream/mesa`、`upstream/dxmt` 子模块，FEX 与 DXVK 的 PE DLL 分别采用 Windows 目标交叉工具链构建，其余组件（FreeType、裁剪版 FFmpeg 7.1.6、`cnc-ddraw`）按 [versions.toml](../../upstream/versions.toml) 固定版本并仅以 `upstream/<名称>/patches/` 维护补丁。

**单一全量包结构。** 受 Android 可写目录执行限制，单一运行时 AAR（`io.umeshu:umeshu-runtime`）及独立插件 APK 将全部本机可执行与共享库打入 `jni/arm64-v8a/`（由宿主开启 `extractNativeLibs="true"` 释放到 `nativeLibraryDir`），包括：
- 宿主与游戏进程内 Rust 库：`libumeshu_host.so`、`libumeshu_display.so`、`libumeshu_audio.so`、`libumeshu_midi.so`、`libumeshu_media.so`、`libumeshu_sync.so`、`libumeshu_gl.so`；
- JNI 与图形桥接（`platforms/android/umeshu/src/main/cpp/` 按进程边界分为 `host/`、`vk_loader/`、`probe/`）：`libumeshu_android_jni.so`、`libumeshu_vk_loader.so`、Mesa Turnip（`libvulkan_freedreno.so`）、Mesa Zink 及 ARM64 原生 DXVK 库（`libdxvk_*.so`、`libwine_dxvk_native.so`）；
- Wine Unix 侧及本机依赖：`libwine_unix.so`、`libwineserver.so`、`libwine_*.so`、FreeType 与裁剪版 FFmpeg。

同时将 Wine PE、`libwow64fex.dll`、`libarm64ecfex.dll`、DXVK 的 x32、ARM64EC 与 x64 组件、`cnc-ddraw` 与 MIDI 音色库打包为 `assets/runtime/umeshu-runtime-bundle.zip.zst`（附 `umeshu-runtime-bundle.json` 清单），首次查询状态或启动游戏时由 `RuntimeComponentManager` 按版本戳原子解压到应用私有目录，并保留按组件覆盖安装（如自定义 Turnip 驱动）的能力。Wine 的 `aarch64-unix/winevulkan.so` 在发布构建中重命名为 `libwine_winevulkan.so`，与 `libumeshu_vk_loader.so`、`libvulkan_freedreno.so` 一起放入 APK 的 `jni/arm64-v8a`，由 Android 原生加载器提供 ARM64 执行环境。

Android 以 ARM64 骁龙设备为目标，首批在多个品牌上覆盖骁龙 8 Gen 2 和 8 Gen 3，要求 Android 13（API 33）及以上。运行时探测并记录 SoC、GPU、系统 API 级别、内核页大小（支持 4 KiB / 16 KiB）、`/dev/kgsl-3d0` 可访问性、系统 Vulkan 与 Turnip 能力，按实际能力而非机型白名单选择后端。[Android Bionic 说明](https://android.googlesource.com/platform/bionic/+/refs/heads/main/README.md) · [FEX 构建说明](https://wiki.fex-emu.com/index.php/Development:ARM64EC)

**运行时压缩。** 构建脚本按固定顺序生成 ZIP，文件以 `ZIP_STORED` 方式保存，再将整个 ZIP 压缩为单个 Zstandard 帧，压缩级别为 19。不同 Wine 模块可以共享压缩字典。清单第 2 版中的大小和 SHA-256 均针对压缩后的文件。APK 对 `.zst` 资源使用 `noCompress`。宿主通过 `libumeshu_android_jni.so` 中的解码器将数据流交给 `ZipInputStream`，在临时目录中提取文件。宿主读取至帧末尾并验证 SHA-256 后再替换组件。手动安装的独立组件沿用原有格式。

**Wine 与运行时体积。** Android 上 PE 映像一律经 `pread` 读入匿名内存，不共享文件页，因此 PE 以 512 字节文件对齐链接；winegcc 默认给 ARM64 和 ARM64EC 模块按 64 KiB 填充磁盘上的各段。wineboot 会把内置模块复制进每个 prefix，这项设置同时减小运行时目录与每个 prefix。模块裁剪通过 `tools/wine_prune.py` 维护的白名单与自动 `IMPORTS` 传递闭包在 `configure` 阶段关闭所有游戏会话无关的模块（保留 `winmmbase`、`d2d1`、`oleacc`、`xaudio2_8`、`hhctrl`、`winspool.drv` 等兼容必需模块，启用 `--disable-win16`、`--disable-po` 关闭 16 位模块与 49 语种资源目录，不删除上游源码目录）；VC6–VS2008 旧版 CRT 仅构建 `i386`（`--enable-<mod>=i386`），`shell32`/`user32` 图标资源精简为 16×16 单帧，NLS 仅保留区域/排序/规范化及常用 ANSI/CJK/OEM/Mac 代码页（含 `c_10000.nls`），缺失模块由 wine.inf 的伪 DLL 安装跳过。Wine 默认以 `-Os` 编译，FFmpeg 通过 Android/macOS 共享的 `tools/ffmpeg_config.py` 保留默认解码速度优化并以编解码器/组件白名单控制体积，FreeType、DXVK（核心保留 `d3d9`/`d3d11`/`dxgi` 并按需探测可选 `d3d8`/`d3d10`/`d3d10_1`/`d3d10core`）与 Turnip 使用 `minsize`/`MinSizeRel`，Rust 发布产物启用 `opt-level = "s"`、薄 LTO 与符号裁剪（`strip = "symbols"` + `llvm-strip`），FEX 保持 `-O3` 运行性能并仅做 `llvm-strip`。保留 ARM64EC 以支持 x64 游戏；按需拆分 x64 扩展包待后续设备与体积评估。

**prefix 共享模块。** wineboot 会把每个内置模块完整复制进 prefix，每款游戏各有一个 prefix，副本随游戏数量成倍增加。prefix 初始化后，宿主通过 `umeshu-host` 把 `drive_c/windows` 中与 `WINE_DLL_DIR` 模块逐字节相同的文件换成指向共享模块的符号链接，并删除指向已不存在模块的旧链接。Wine 每次更新 prefix 都会改写 `.update-timestamp`，下次启动时宿主再链接一次。游戏和安装程序常会覆盖 `system32` 中的文件，因此 wineserver 以写方式打开指向 `WINE_DLL_DIR` 的链接前，先换成私有副本；宿主只在 wineserver 带有这项保护的标记时才建立链接。fakedll 遇到内容与内置模块一致的文件时只读比较、保留链接，不再重写。各游戏的 prefix 仍分别用自己的区域设置运行 wineboot，宿主钩子不变；经链接修改的文件时间、只读属性和扩展属性落在共享模块上，内容写入不受影响。

## Android 上的两种游戏位数

| 游戏程序 | Wine 与 FEX 的分工 | prefix 暂存位置与控制 |
| --- | --- | --- |
| 32 位 x86 PE | 新式 WoW64 衔接 64 位 Wine。FEX 的 `libwow64fex.dll` 执行 x86 游戏代码及 i386 PE 模块 | 暂存为 `drive_c/windows/system32/xtajit.dll`；默认开启 `FEX_X87REDUCEDPRECISION=1`（可配置） |
| 64 位 x86-64 PE | ARM64EC 允许 ARM 原生模块与 x64 模块互调。FEX 的 `libarm64ecfex.dll` 执行 x64 代码 | FEX 暂存为 `drive_c/windows/system32/xtajit64.dll`，优先将 ARM64EC DXVK 暂存至 `drive_c/windows/system32` |

Wine 在进程内加载 FEX 的 PE 模块。`FEX_TSOENABLED` 由 `umeshu-launch` 按引擎和用户 `fex_tso` 设置控制（Artemis、Kirikiri、BGI、CatSystem2 默认关闭以降低开销，其余及 Unity 默认开启）。DXVK 按目标架构暂存至 `syswow64`/`system32` 及 `umeshu-overrides`。

Android 应用持有 `SurfaceView`、输入焦点和会话状态。每个会话运行独立的原生游戏进程与私有 `wineserver`，与 ART 进程隔离；prefix 位于支持 POSIX 符号链接的应用私有目录中，每款游戏按 `prefix_id` 隔离管理 prefix 与日志。

## Android 游戏视图与呈现链路

```mermaid
flowchart LR
    UI["应用 · UmeshuSurfaceView"] <-->|"控制 socket (协议 v2)"| BR["wineandroid.drv · umeshu_bridge"]
    G["GDI / cnc-ddraw (GDI 后端)"] -->|"4 槽位共享内存 + 脏区"| HJ["宿主 · host_jni (ANativeWindow)"]
    D["D3D9 / D3D11"] --> DX["DXVK"]
    DX --> VK["winevulkan + libumeshu_vk_loader.so"]
    VK -->|"Turnip / 系统 Vulkan · 线性 AHB"| HP["宿主 · HostVulkanPresenter + VkDisplayCore"]
    HP -->|"原始或处理后的 AHB"| SC["host_jni · ASurfaceControl"]
    HJ --> SF["SurfaceFlinger"]
    SC --> SF
```

**无 JavaVM 桥接与 Surface 交付。** 独立拉起的 Wine 进程不持有 JavaVM。`wineandroid.drv` 中的 `umeshu_bridge.c` 启动时通过环境变量 `UMESHU_HOST_SOCKET` 连接宿主 `host_jni.cpp`，完成协议 v2 握手并接收虚拟桌面尺寸与刷新率。宿主同时保留 API 34+ Binder `AParcel` 与 Java `Surface` 交付接口（供外置渲染器/探针路径使用），正常游戏会话统一通过宿主托管的共享内存/AHB 与 `ASurfaceControl` 通道隔离渲染进程与 `SurfaceView` 生命周期。

**二维游戏（GDI / `cnc-ddraw`）。** `umeshu_bridge.c` 维护 4 槽位持久共享内存环形缓冲并保留不相交脏区矩形（同时将可见顶层客户区约束在虚拟桌面内），仅在内容变化时向宿主发送增量脏区；宿主 `host_jni.cpp` 合并待提交脏区，按统一缩放层级支持的 `Fit`（内容 1:1 分辨率交由 HWC 硬件缩放）、`Integer`（整数倍居中）、`Stretch` 或 `Fill`（等比铺满并裁剪）模式在 `ANativeWindow` / `ASurfaceControl` 上提交像素，并支持运行期热切换缩放模式。DirectDraw 游戏由 `umeshu-launch` 暂存 `cnc-ddraw`（GDI 渲染器），在 prefix 内生成 `ddraw.ini`（默认强制 `singlecpu=false` 避免大核/小核绑死在小核，合并游戏自带 `ddraw.ini` 且不写回 `gameDir`）。

**三维游戏（DXVK / Vulkan / OpenGL）。** `wineandroid.drv` 导出 Vulkan 表面创建与更新接口，结合运行在游戏进程内的轻量 ICD 加载器与 WSI 垫片 `libumeshu_vk_loader.so`（不安装信号处理器、无额外运行时依赖）加载 Mesa Turnip（`libvulkan_freedreno.so`）或系统 Vulkan 驱动（为可变交换链图像附加 `VK_IMAGE_CREATE_EXTENDED_USAGE_BIT` 并加固 `SYNC_FD` 节流）。32 位 x86 Direct3D 8–11 与 Direct2D 互操作游戏优先通过 `crates/umeshu-dxvk/` 的进程内 COM 代理与 WoW64 Unix 桥接直连 ARM64 原生 DXVK（支持 D3D9 平面 4:2:0 锁定布局、`AddDirtyRect` 转发与非阻塞视频镜像上传），减少转译开销；桌面 OpenGL 游戏则经 `libumeshu_gl.so` 与 Mesa Zink 转译到 Vulkan。交换链通过线性 `AHardwareBuffer` 将图像交给宿主。`HostVulkanPresenter` 调用共享显示核心比较相邻帧，宿主按结果跳过静止帧或通过 `ASurfaceControl` 提交原始图像或超分辨率/后处理图像；在 Turnip 路径上 DXVK 默认启用 GMEM/UBWC（并为 Adreno 740 自动配置 `TP_UBWC_FLAG_HINT`），仅 OpenGL/Zink 默认保留 `TU_DEBUG=sysmem,noubwc`，并在 `libumeshu_vk_loader.so` 与 `libumeshu_gl.so` 中通过原生 ARM64 `clock_nanosleep` 周期读取 `UMESHU_TARGET_FPS_FILE`，支持运行期实时切换目标帧率（`0` 不限帧或 `15..=120`）。

**窗口、输入与生命周期。** 单 View 约束 Android 侧游戏画面数量；Windows 侧保留 HWND、焦点和窗口所有权。`umeshu_bridge.c` 跟踪顶层前台窗口并在焦点切换时更新主窗口几何与 `input_epoch`，丢弃旧代输入并避免失焦输入死锁与弹窗误判。宿主为每次窗口附着分配递增代号（generation），Surface 销毁、旋转或退后台时协调释放并在重建后触发整幅重绘。输入侧已实现直点/相对触控板双模式、双指轻点右键与双指滑动滚轮、外接鼠标悬停/滚轮/右键、软键盘与 IME Unicode 字符输入（`UMESHU_INPUT_UNICODE_CHAR` → `KEYEVENTF_UNICODE`）、完整修饰键/功能键映射、按住硬件键跟踪以及 `hold` / `toggle` 快进键（失焦、退后台或切模式自动释放）；切后台暂停音频与音频焦点管理等仍在持续完善。

## 宿主、钩子与协议

- **Kotlin 宿主与生命周期钩子（`platforms/android/umeshu/`）**：对外暴露 `UmeshuRuntime`、`GameHandle`、`UmeshuSessions` 与 `UmeshuGameActivity`。支持嵌入模式（Kotlin `UmeshuHooks`：`onDetected`、`beforePrefixInit`、`afterPrefixInit`、`beforeLaunch`、`afterLaunch`、`onFrame`、`onLifecycle`、`onExit`）与独立插件模式（AIDL 服务 + 声明式 `LaunchOverrides`）。钩子仅运行在管理器或宿主进程中，不进入游戏进程；经 `beforeLaunch` 或 `LaunchOverrides` 修改后的 `LaunchPlan` 均经 Rust `umeshu-launch` 合并与校验。
- **Rust 宿主与桌面执行器**：`umeshu-host` 提供跨平台复用的视口/触控映射、`PrefixStore`、离线 Wine 注册表修补、prefix 模板克隆/文件暂存/共享模块符号链接及 C ABI 桥接；`umeshu-cli`（`umeshu-backend`）复用同一套 `umeshu-profile`、`umeshu-launch` 与 `umeshu-host` 为 macOS 游戏管理器提供 JSON CLI 与 NDJSON 常驻查询服务。
- **跨进程线协议（`umeshu-protocol` v2）与结构化诊断通道**：
  - 图形与输入线协议当前版本为 `UMESHU_PROTOCOL_VERSION = 2`，严格同步维护 Rust 定义、`umeshu_protocol.h` 与 `upstream/wine` 镜像（不引入序列化运行时依赖）。包含握手、缓冲注册与帧提交（含脏区列表）、窗口几何、输入事件、输入活跃度、生命周期控制、性能报告、Surface 交付/释放/确认/生产者切换，以及 macOS 可选逐帧释放协商（`UMESHU_ROLE_FLAG_FRAME_RELEASE` + `UMESHU_FEATURE_FRAME_RELEASE` → `SurfaceAck(FRAME_PRESENTED)`）。后续不兼容布局改动须递增 `PROTOCOL_VERSION`。

### 会话诊断和自动化

宿主在启动私有 wineserver 与游戏前创建 `UMESHU_DIAGNOSTIC_SOCKET`。诊断使用版本 1 的 256 字节 Unix 数据报，与图形连接和 `WINEDEBUG` 相互独立。Wine 和 FEX 可报告进程创建、首个可见窗口、完整 Windows 退出码、依赖加载、未处理异常、地址空间限制与转译错误。图形、音频和媒体组件提供部分故障事件。

`umeshu-host` 根据进程创建序号、父子关系、窗口和退出次序归类故障。可选辅助程序的非零返回值保留为观测事实。启动器退出后，实际游戏子进程的致命异常仍可成为会话主因。用户请求停止时单独记录清理错误。非阻塞数据报和有界事件缓存意味着诊断覆盖有限。[接入指南](plugin-integration.md#会话故障与停止)说明了上层字段及用户界面处理。

**桌面 OpenGL。** Android 的原生桥通过 Zink 和 Vulkan 绘制。macOS 在宿主呈现时优先采用 WineMetalGL，32 位和 64 位游戏均通过 Wine 内置的 `opengl32` 调用 ARM64 核心。Wine 为映射缓冲分配客体可访问的内存。WoW64 负责把窗口内的宿主地址转换成 32 位游戏指针，保留缓冲区偏移的原值。

macOS 在交换后缓冲或刷新前缓冲时等待 Metal 完成离屏绘制，将 BGRA 像素转换为共享内存中的 RGBA，沿用 GDI 的窗口编号、输入与缓冲区释放协议。可通过 `UMESHU_MACOS_OPENGL=apple` 选用 Apple CGL 的离屏帧缓冲。显式选择 Wine 窗口时，WGL 使用 Cocoa 视图。详见[播放器说明](../../platforms/macos/README.md#opengl)。

Android 的原生 DXVK 桥保留 Unix 端的 `DXVK_WSI_DRIVER=Umeshu`。Windows 侧使用自身的窗口系统接口，支持 x64 启动器运行 x86 游戏。

[场景控制器](../../tools/scenarios/README.md)提供 Python 模拟测试和实际播放器控制。[Android 真机验收](../../tests/diagnostic-probe/README.md)包含 27 项自制程序测试。录制人工输入需要显式启用。音频检查按需读取非静音样本计数，测量结果与故障事件分别汇总。

## 功耗、同步与多媒体子系统

**帧率控制、空转抑制与节能。** 2D 场景依靠 GDI 脏区跳过静止帧提交，`cnc-ddraw` 通过 `ddraw.ini` 的 `maxfps` 控帧；3D Turnip 场景由 `libumeshu_vk_loader.so` 内原生 `clock_nanosleep` pacer 按 `UMESHU_TARGET_FPS_FILE` 控帧。macOS 使用 DXVK 的帧率限制器，启动时从 `dxvk.conf` 读取帧率上限。Wine 侧在双端共享实现非客户区/字体度量两级缓存（避免 `GetSystemMetrics` 反复触发 FreeType 测量）、空消息轮询零超时 `NtDelayExecution` 轻量让步，以及忠实于 Windows 节拍的计时器分辨率（`timeBeginPeriod`/`timeEndPeriod` 引用计数、`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` / `NtCreateTimer2` 与普通相对等待定时器 1 ms 下限）。Android 的系统 Vulkan 帧率配置与 `ANativeWindow_setFrameRate` 刷新率请求、分块差分与超分实机功耗评估仍在持续推进。

**用户态同步与定时器（`umeshu-sync` ABI v2）。** Android 缺少内核 `/dev/ntsync` 驱动，Wine 11 的 `inproc_sync` 路径在 `wineserver` 与 `ntdll.so` 中通过运行时 `dlopen("libumeshu_sync.so")` 接入用户态 `umeshu-sync`（共享 `memfd` + 跨进程 futex，零堆分配、不安装信号处理器、不改 `server/protocol.def`），将事件、信号量、互斥体以及相对一次性等待定时器（`KIND_TIMER`，按需到期 + `SLOT_RECHECK` 防丢唤醒 + 与服务端周期/APC/绝对定时器的 `SERVER_OWNER` ↔ `LOCAL_ARMED` 原子交接）留在用户态完成，覆盖多对象原子等待（`WaitAll`/`WaitAny`）、互斥体持有者退出遗弃（`EOWNERDEAD`）与异常进程退出清理。宿主机存在 `/dev/ntsync` 时默认优先使用内核驱动；可通过 `UMESHU_SYNC=0` 在 `wineserver` 与 `ntdll` 双侧回退至经典 wineserver 等待，或设 `UMESHU_SYNC=1` 强制对照用户态实现。

**原生音频（`wineaaudio.drv` / `winecoreaudio.drv` + `umeshu-audio`）。** Android 端使用自研 `wineaaudio.drv` 直接输出至 AAudio，默认采用低延迟模式与 10 ms 数据回调周期（`UMESHU_AUDIO_PERIOD_MS` 可配 5–40 ms，80 ms 环形缓冲余量）、可配采样率（`UMESHU_AUDIO_RATE`）与性能模式（`UMESHU_AUDIO_MODE`），并在 Android 与 macOS 双端平滑 WASAPI 播放时钟。DirectSound 侧在 Wine Unix 层接入原生 ARM64 库 `libumeshu_audio.so`（NEON 160 相位重采样、混音与浮点归一化）并内置 `dsdmo` 实时就地 DSP 效果，降低转译混音开销并消除爆音。Android 音频焦点与切后台自动暂停音频待接入。

**原生 MIDI（`umeshu-midi`）。** Android 的 winmm（`wineaaudio.drv`）与双端 DirectMusic（`dmsynth`）在 Wine Unix 侧通过 `dlopen` 加载 `libumeshu_midi.so`（macOS 通过 `tools/build_macos.py midi` 构建暂存）。`python3 tools/upstream.py fetch --component timgm6mb` 校验紧凑型 General MIDI 音色库 `TimGM6mb.sf2` 与 GPL-2.0 许可声明，随 `runtime-bundle` 打入单一 AAR/APK。运行时自动解压并通过 `UMESHU_MIDI_SOUNDFONT` 传递路径（兼容手动覆盖安装的 `.sf2`/`.sf3`）。每个句柄独立解码音色库并由各通道组复用，消息经有界队列进入音频回调，句柄销毁时释放（已知 OxiSynth 0.1.0 在 note-on 时可能于音频回调中分配内存）。

**原生视频解码（`umeshu-media` + 裁剪版 FFmpeg）。** Wine 的 `winedmo`、`winegstreamer` 与 `quartz` 通过自研 Unix 桥接（`HAVE_UMESHU_MEDIA`）接入原生 ARM64 库 `libumeshu_media.so`（封装 Android `AMediaCodec` 硬件解码、`AImageReader` 零拷贝 AHB 输出与 ARM64 NEON SIMD YUV420→RGBA32 色彩空间转换）以及裁剪版 LGPL FFmpeg 7.1.6（`libavutil` / `libavcodec` / `libavformat`，通过 `tools/ffmpeg_config.py` 同时服务 Android 与 macOS 构建）解封装与软件解码回退，不依赖完整的 Android GStreamer 运行时。

**字体、区域与光盘镜像。** `umeshu-font` 与 `umeshu-launch` 按 `TextLocale`（`ja_jp_sjis` / `zh_cn_gbk` / `zh_tw_big5` / `utf8`）设置 `LC_ALL` 与代码页（含 Android Bionic ntdll 区域回退），自动暂存游戏随包字体、合成 Windows/Unity 轻量虚拟别名 `.ttc`，并将设备系统 CJK / Latin 字体映射同步写入 GDI `FontSubstitutes`、`FontLink\SystemLink` 与 `HKCU\Software\Wine\DirectWrite\Replacements`，支持 `font_map` 与 `font_smoothing`；`umeshu-host` 同时支持受管光盘镜像挂载与残留挂载自动清理。

## 许可与上游管理

Umeshu 采用 AGPL-3.0。上游组件按各自许可分发：Wine、Mesa 与 DXMT 在独立 fork 中维护并以 git submodule 固定在 `upstream/wine`、`upstream/mesa` 与 `upstream/dxmt`，其余上游组件的修改以补丁存放于 `upstream/<名称>/patches/`，版本与校验信息统一记录在 [versions.toml](../../upstream/versions.toml)。
