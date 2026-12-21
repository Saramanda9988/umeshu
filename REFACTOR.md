# Umeshu 重构计划：后端接口、配置分层与启动钩子

本文记录把 Umeshu 从"自带界面的 Android 原型"整理为"可被其他游戏管理器嵌入的运行时后端"的方案。目标形态类似 [hitode](https://github.com/hitode-project/hitode) 一类管理器所需的运行时：管理器负责游戏库与设置界面，Umeshu 负责识别、准备 Wine 环境、启动游戏和呈现画面。

本文只描述方向与分步计划，不改变 [AGENTS.md](AGENTS.md) 中的约束。每一步落地前仍按 [docs/stage.md](docs/stage.md) 验收。

## 1. 现状

### 1.1 三条图形路径的代码分布

DXVK 与 cnc-ddraw 都是上游组件，版本固定在 `upstream/versions.toml`，由 CI 编译为 PE DLL 后作为 APK 资源打包，仓库内没有它们的源码改动。与它们相关的代码分三层：

| 层 | 位置 | 内容 | 是否与 Android 相关 |
| --- | --- | --- | --- |
| 决策 | `crates/umeshu-profile` | 游戏指纹、PE 位数、引擎识别、`GraphicsPath`（GDI / cnc-ddraw / DXVK）、DLL 覆盖 | 否 |
| 落地 | `platforms/android/umeshu/.../PrefixManager.kt`、`GameSession.kt`、`DeviceProbe.kt`（`StagedRuntime`） | 组装 Wine 环境变量、复制 DLL、在 prefix/运行时目录写 `dxvk.conf` 与 `ddraw.ini`、帧率控制文件（`UMESHU_TARGET_FPS_FILE`）、`TU_DEBUG`、字体配置、虚拟桌面分辨率与刷新率、启动进程 | 大部分否 |
| 呈现 | `platforms/android/umeshu/src/main/cpp/vk_loader/umeshu_vk_loader.cpp`、`host/host_jni.cpp`，Wine 补丁 `0008`、`0010`，Mesa 补丁 `0001` | Turnip ICD 加载与 Android WSI、线性 AHardwareBuffer 交换链、原生 ARM64 `clock_nanosleep` 帧率控制（读取 `UMESHU_TARGET_FPS_FILE`）、SurfaceControl 呈现 | 是 |

### 1.2 当前基线与存在的问题

第 0 步已落地：线性 AHB 与 `TU_DEBUG=sysmem,noubwc` 已验证本机、投屏及前后台切换无黑格；DXVK 路径已实现原生 ARM64 `clock_nanosleep` 帧率控制器（通过 `UMESHU_TARGET_FPS_FILE` 支持运行期实时切换 `60 / 45 / 30` FPS）；`PrefixManager` 已不再把 `ddraw.ini` 回写到游戏目录 `gameDir`。在此基线上，当前架构仍存在以下问题：

1. **落地层与平台无关，却写在 Kotlin 中。** "给定游戏事实、用户设置与设备能力，算出环境变量、文件、分辨率与参数"属于纯计算，Linux 与 macOS 也需要同样的逻辑。写在 Kotlin 里既无法复用，也违背 AGENTS.md 中"与 Android 无关的逻辑保持可在桌面上测试"的要求。
2. **策略分散且部分硬编码。** `ddraw.ini` 默认值、`TU_DEBUG=sysmem,noubwc`、`FEX_TSOENABLED`、字体映射、虚拟桌面尺寸与窗口模式等仍分散写死在 `PrefixManager.kt` 与 `GameSession.kt` 中，管理器无法按游戏传入分辨率（`virtual_desktop` / `game_resolution`）、窗口模式或覆盖项。
3. **配置被解析两次。** Rust 侧 `LaunchProfile` 生成 `winedlloverrides`，Kotlin 侧 `GameProfile.fromJson` 又按自己的默认值重新推导一遍，`PrefixManager.buildWineEnv` 再合并一次，三处默认值容易不一致。
4. **配置没有版本号。** `library.json` 中保存的配置结构一变，旧数据就可能被静默按默认值读出。
5. **识别结果与用户设置混在一起。** `GameProfile` 同时包含自动识别的事实（位数、引擎）、代理 DLL 与图形 DLL，以及用户可调项（编码、Turnip 偏好），还残留了未生效的 `busy_wait_throttle`，管理器无法分辨哪些字段应当展示为设置项。
6. **实验代码与正式实现重叠（已清理）。** 早期实验 Vulkan 层 `crates/umeshu-wsi` 与 `umeshu_vk_loader.cpp` 职责重叠，已移除。

### 1.3 分层判断

- 呈现层留在 `platforms/android/`，这是合适的。
- **不**为 DXVK、cnc-ddraw 各建一个 crate，它们的配置逻辑各只有几十行，单独成包过薄。
- 落地层（含显示分辨率、刷新率与运行期控制规划）整体下沉到 Rust（`umeshu-launch`），按图形路径与职责分模块。

## 2. 目标架构

```mermaid
flowchart TD
    M["管理器（apps/mobile 或第三方）"] -->|"识别 / 设置 / 启动 / 运行期调整 / 钩子"| API["umeshu Android API（AAR）"]
    API -->|JNI| L["umeshu-launch（Rust）"]
    L --> P["umeshu-profile：GameFacts"]
    L --> S["GameSettings + DeviceCaps（含 display）"]
    L -->|"LaunchPlan"| X["执行器（Kotlin）：暂存文件、写配置、启动进程"]
    X --> W["Wine + FEX + DXVK / cnc-ddraw"]
    W -->|"umeshu-protocol"| H["呈现层：host_jni + umeshu_vk_loader"]
    H --> SF["SurfaceFlinger"]
```

### 2.1 crate 划分

| crate | 职责 | 变化 |
| --- | --- | --- |
| `umeshu-profile` | 游戏指纹与识别结果 | 输出带 `schema_version` 的只读 `GameFacts`，拆分代理 DLL 与图形 DLL，移出用户可调项与未使用的 `busy_wait_throttle` |
| `umeshu-launch`（新增） | 合并 `GameFacts`、`GameSettings` 与 `DeviceCaps`（含显示分辨率与刷新率），生成 `LaunchPlan`；内部分为 `graphics/gdi.rs`、`graphics/cnc_ddraw.rs`、`graphics/dxvk.rs`、`display.rs`、`fonts.rs`、`locale.rs` | 承接 `PrefixManager.kt` 中的计算逻辑，统一推导虚拟桌面、游戏分辨率、窗口模式与 `max_refresh_mhz` |
| `umeshu-protocol` | 游戏进程与宿主之间的消息 | 不变；钩子不进入线协议；握手继续携带显示尺寸与 `max_refresh_mhz` |
| `umeshu-host` | 宿主会话、视口与触控坐标 | 支持 `Fit` / `Integer` / `Stretch` 缩放模式及运行期动态切换 |
| `umeshu-wsi` | 实验 Vulkan 层 | 已移除；Android 生产呈现保留 `umeshu_vk_loader.cpp` |
| `umeshu-sync` | 实验用户态同步 | 不变 |

`platforms/android/umeshu` 保留：JNI 桥接、`LaunchPlan` 执行器、运行时资源暂存、`SurfaceView`、`host_jni.cpp`、`umeshu_vk_loader.cpp`。

## 3. 配置分层

配置拆为三类输入与一类输出，全部带 `schema_version`，以 JSON 跨语言传递。

| 类型 | 来源 | 可变性 | 职责 |
| --- | --- | --- | --- |
| `GameFacts`（识别结果） | `umeshu-profile` 扫描目录 | 只读，可重新识别 | 记录游戏目录静态事实与推荐默认值（见 3.1） |
| `GameSettings`（用户设置） | 管理器保存 | 可写，缺省时取默认值 | 记录用户与管理器传入的运行、分辨率、画面、音频、输入与高级项（见 3.2） |
| `DeviceCaps`（设备能力） | 运行时探测 | 只读 | 记录平台、宿主架构、屏幕与刷新率、Vulkan/Turnip、字体与页大小（见 3.3） |
| `LaunchPlan`（启动方案） | `umeshu-launch` 生成 | 输出，可被钩子修改并重新校验 | 供执行器无分支落地的完整方案（见 3.4） |

### 3.1 `GameFacts`（识别结果 v1）

`umeshu-profile` 只产出可重复推导的客观事实与推荐值，不包含用户偏好：

```text
GameFacts {
  schema_version
  primary_executable          // 推荐主程序相对路径
  executables: [{             // 目录内候选可执行文件（供管理器切换主程序）
    path, arch, score, tags
  }]
  arch                        // x86 / x64
  engine                      // kirikiri / siglus / bgi / artemis / cat_system2 / unity_mono / unity_il2cpp / generic_windows
  detected_locale             // ja_jp_sjis / zh_cn_gbk / zh_tw_big5 / utf8
  recommended_graphics        // gdi / cnc_ddraw / dxvk
  proxy_dlls: [string]        // 游戏目录自带的代理/汉化/插件 DLL（与图形路径 DLL 分离）
  bundled_fonts: [string]     // 游戏目录内附带的字体文件相对路径
  bundled_configs: [string]   // 目录内检测到的既有配置（如 ddraw.ini / dxvk.conf），只读参考，不写回 gameDir
  disc_images: [string]       // 检测到的光盘镜像候选（.iso / .cue / .mds 等）
}
```

### 3.2 `GameSettings`（用户设置 v1）

字段对照常见管理器的单游戏设置页，并支持完整分辨率、窗口模式与运行期热调配置：

| 分组 | 字段 | 取值 | 运行期热调 | 现状 |
| --- | --- | --- | --- | --- |
| 运行 | `executable` | 相对游戏目录路径（缺省取 `GameFacts.primary_executable`） | 否 | 已有（原混在识别结果中） |
| 运行 | `working_dir` | 相对游戏目录的工作目录（缺省为主程序所在目录） | 否 | 原固定为主程序目录 |
| 运行 | `prefix_id` | Wine prefix 标识（缺省按游戏隔离，也支持复用） | 否 | 原按游戏 ID 固定 |
| 运行 | `text_locale` | `ja_jp_sjis` / `zh_cn_gbk` / `zh_tw_big5` / `utf8` | 否 | 已有，缺繁体 |
| 运行 | `disc_images` | 光盘镜像列表 | 否 | 未实现 |
| 运行 | `extra_args` | 启动参数字符串列表 | 否 | 已有 |
| 画面 | `virtual_desktop` | `auto` 或 `{ width, height }`（缺省按 `DeviceCaps.display` 与 `game_resolution` 推导） | 否 | 原写死或粗略推导 |
| 画面 | `game_resolution` | `auto` 或 `{ width, height }`（传入期望游戏输出分辨率，与虚拟桌面协同） | 否 | 未统一传入 |
| 画面 | `window_mode` | `virtual_desktop` / `borderless` / `windowed` / `fullscreen` | 否 | 原固定虚拟桌面 |
| 画面 | `scaling` | `fit` / `integer` / `stretch` | 是 | `umeshu-host` 已实现三种模式与热切换 |
| 画面 | `upscaler` | `off` / 具体滤镜 | 待定 | 未实现 |
| 画面 | `frame_rate_cap` | `null`（默认）/ `0`（不限帧）/ `15..=120` | 是（DXVK） | DXVK 已实现原生 ARM64 `clock_nanosleep` pacer（`UMESHU_TARGET_FPS_FILE`，支持 `60/45/30` 实时切换） |
| 画面 | `graphics_override` | `auto` / `gdi` / `cnc_ddraw` / `dxvk` | 否 | 仅自动 |
| 字体 | `font_map` | `MS Gothic` / `MS Mincho` / 中文字体 → 字体文件或 `auto` | 否 | 部分实现（`configureFonts`） |
| 字体 | `font_smoothing` | `game` / `on` / `off` | 否 | 未实现 |
| 音频与输入 | `audio_driver` | `auto` / `aaudio` / `opensles` / `pulse` / `null` | 否 | 原按平台写死 |
| 音频与输入 | `touch_mode` | 触控映射模式（如绝对触控 / 触控板） | 是 | 原单一模式 |
| 音频与输入 | `orientation` | `auto` / `landscape` / `portrait` / `sensor_landscape` | 是 | 原由 Activity 固定 |
| 音频与输入 | `fast_forward_mode` | `hold` / `toggle` | 是 | 未实现 |
| 高级 | `turnip` | `auto` / `on` / `off` | 否 | 原按可用性自动开启 |
| 高级 | `turnip_debug` | `auto` 或自定义字符串（`auto` 在 Adreno 7xx 上展开为 `sysmem,noubwc`） | 否 | 原硬编码 `sysmem,noubwc` |
| 高级 | `fex_tso` | 布尔 | 否 | 已有 |
| 高级 | `fex_x87_reduced_precision` | 布尔 | 否 | 未接出 |
| 高级 | `dll_overrides` | 附加/覆盖的 `WINEDLLOVERRIDES` 列表 | 否 | 原仅内部推导 |
| 高级 | `env_overrides` | 附加/覆盖的环境变量键值对 | 否 | 未接出 |
| 高级 | `dxvk_conf_overrides` | 附加到生成 `dxvk.conf` 的键值表 | 否 | 原硬编码 |
| 高级 | `wine_debug` | `WINEDEBUG` 字符串 | 否 | 原固定静默 |

- **从 v1 移除 `busy_wait_throttle`**：旧版 `LaunchProfile` 中预留的 `busy_wait_throttle` 未在任何运行时路径中使用，v1 正式移除；迁移旧 `library.json` 时忽略该字段。
- **分辨率推导约定**：管理器可同时或单独传入 `virtual_desktop`、`game_resolution` 与 `window_mode`。当字段为 `auto` 时，`umeshu-launch` 结合 `DeviceCaps.display`（屏幕像素尺寸与 `max_refresh_mhz`）与游戏图形路径计算出稳定的 `LaunchPlan.display`，并确保 `virtual_desktop` 足以容纳 `game_resolution`。
- **设置项描述（`SettingsSchema`）**：除字段本身外，`umeshu-launch` 导出一份设置项描述（字段名、类型、可选值、默认值、分组、是否支持运行期热调 / 需要重启生效），管理器可按描述渲染设置界面，不必针对 Umeshu 写死。

### 3.3 `DeviceCaps`（设备能力 v1）

```text
DeviceCaps {
  schema_version
  platform                    // android / linux / macos
  host_arch                   // arm64 / x86_64
  soc                         // SoC / CPU 型号标识
  gpu                         // GPU 型号标识（例如 Adreno 740）
  kgsl_accessible             // 是否可访问 /dev/kgsl-3d0
  display: {
    width, height             // 当前宿主显示像素尺寸
    density_dpi               // 像素密度
    max_refresh_mhz           // 最高刷新率（毫赫，例如 120000），供握手与默认帧率规划
    supported_refresh_mhz: [u32]
  }
  available_components: {     // 已安装/暂存的运行时组件及版本（wine / fex / dxvk / cnc_ddraw / turnip）
    <name>: { version, present }
  }
  system_vulkan: {            // 系统 Vulkan 驱动能力
    available, api_version, driver_name, driver_version
  }
  turnip_vulkan: {            // Turnip ICD 可用性与驱动信息
    available, api_version, driver_name, driver_version
  }
  system_fonts: [{            // 设备可用系统字体列表，供 font_map = auto 匹配
    family, path
  }]
  page_size                   // 宿主内存页大小（4096 / 16384）
}
```

### 3.4 `LaunchPlan`（启动方案 v1）

```text
LaunchPlan {
  schema_version
  prefix_id
  arch                                         // x86 / x64，决定 FEX 翻译器
  surface_backend                              // gdi_window_surface / vulkan_swapchain
  use_turnip                                   // 最终是否启用 Turnip
  command: [wine 参数]
  working_dir
  env: { 键: 值 }                               // WINEDLLOVERRIDES、LC_ALL、DXVK_*、UMESHU_VULKAN_*、TU_DEBUG、WINEDEBUG ...
  prefix_env_paths: { 键: prefix 内相对路径 }   // 由执行器结合 prefix/运行时根路径展开（如 DXVK_CONFIG_FILE、UMESHU_TARGET_FPS_FILE）
  stage_files: [{                              // DXVK DLL、ddraw.dll、xtajit 等
    asset_id, target_in_prefix, mode: copy | symlink_or_copy
  }]
  write_files: [{                              // dxvk.conf、ddraw.ini 等，全部写入 prefix/运行时目录，不写回 gameDir
    target_in_prefix, contents
  }]
  registry: [{ path, name, value }]            // 字体替换、字形平滑、虚拟桌面与窗口模式项
  pre_commands: [wine 内命令]                   // 例如 regedit 导入
  display: {
    virtual_desktop: { width, height }
    game_resolution: { width, height }?
    window_mode                                // virtual_desktop / borderless / windowed / fullscreen
    max_refresh_mhz
    scaling                                    // fit / integer / stretch
    upscaler
    orientation
  }
  live_controls: {
    target_fps_file                            // 运行期写入目标帧率的文件路径（对应 UMESHU_TARGET_FPS_FILE）
    initial_fps_cap                            // null / 0 / 15..=120
    scaling_mode                               // fit / integer / stretch
  }
  font_stamp_key                               // 字体配置摘要，用于执行器跳过未变更的重复字体初始化
  warnings: [{ code, message }]                // 降级或冲突告警（如 Turnip 不可用回退、配置回退）
}
```

执行器只按 `LaunchPlan` 操作文件系统和进程，不再包含任何"如果是 DXVK 就……"的判断，也不再向 `gameDir` 写入生成配置。

## 4. 生命周期钩子

### 4.1 阶段

| 阶段 | 时机 | 管理器可做的事 |
| --- | --- | --- |
| `onDetected` | 识别完成 | 修正主程序、编码等识别结果 |
| `beforePrefixInit` | 新建或升级 prefix 前 | 指定 prefix 标识、预置文件 |
| `afterPrefixInit` | wineboot 完成后 | 导入注册表、安装运行库 |
| `beforeLaunch` | 生成 `LaunchPlan` 后、启动进程前 | 修改环境变量、分辨率/显示项、DLL 覆盖、注入文件、追加预执行命令 |
| `afterLaunch` | 游戏进程已启动 | 记录进程 ID、开始计时 |
| `onFrame` / `onLifecycle` | 首帧、前后台切换 | 更新界面状态 |
| `onExit` | 进程退出 | 读取退出码与日志目录 |

### 4.2 两种接入方式

- **嵌入模式（优先）**：管理器直接引用 AAR，钩子是 Kotlin 回调，`beforeLaunch` 接收并返回 `LaunchPlan`。
- **独立进程模式（后续）**：管理器是另一个 App，通过 Binder 服务或声明式 Intent 调用。此时钩子采用**声明式数据**（额外环境变量、DLL、文件、预执行命令），不做跨进程回调。这样启动延迟可控，权限边界也清楚。

### 4.3 约束

- 钩子运行在管理器或宿主进程中，**不进入游戏进程**。对游戏进程的干预（文本提取、区域模拟等）只能通过"暂存 DLL + DLL 覆盖"实现，与 AGENTS.md 中"游戏进程内代码不安装信号处理器、不引入带运行时的依赖"的要求一致。
- 钩子属于 API 层，不进入 `umeshu-protocol`，因此不需要递增 `PROTOCOL_VERSION`。
- `beforeLaunch` 修改后的 `LaunchPlan` 必须重新通过 `umeshu-launch` 的校验，例如可执行文件路径不得越出游戏目录、`target_in_prefix` 不得越出 prefix、DLL 覆盖与分辨率取值合法。

## 5. 对外接口与运行时分发

### 5.1 AAR 接口草案

```kotlin
interface UmeshuRuntime {
    fun deviceCaps(): DeviceCaps
    fun settingsSchema(): SettingsSchema
    fun detect(gameDir: File): Result<GameFacts>
    fun plan(facts: GameFacts, settings: GameSettings): Result<LaunchPlan>
    fun prepare(plan: LaunchPlan, hooks: UmeshuHooks): Result<Unit>
    fun launch(plan: LaunchPlan, surface: UmeshuSurfaceView, hooks: UmeshuHooks): GameHandle
}

data class LiveSettingsPatch(
    val frameRateCap: Int? = null,      // 0 = 不限帧，15..=120 = 目标帧率（DXVK 写入 UMESHU_TARGET_FPS_FILE）
    val scaling: ScalingMode? = null,   // FIT / INTEGER / STRETCH（更新宿主视口与触控映射）
)

interface GameHandle {
    val pid: Int?
    fun updateLiveSettings(patch: LiveSettingsPatch): Result<Unit>
    fun stop()
    fun state(): GameState
}
```

- `updateLiveSettings(...)` 只接收支持运行期热更新的字段（如 DXVK 帧率上限与视口缩放模式），直接作用于正在运行的会话而不重启 Wine 进程；需要重启才能生效的设置仍通过修改 `GameSettings` 并重新 `plan` / `launch` 应用。
- `apps/mobile` 改为这套接口的第一个使用者，不再直接调用 `PrefixManager` 或 `GameSession`。

### 5.2 运行时包

Wine 已经与 APK 分开下载。将 Wine、DXVK、Turnip、FEX 统一为带版本清单的运行时包：

- 清单记录组件版本（对应 `upstream/versions.toml`）、补丁列表、文件哈希与最低 API 版本。
- 管理器可以按清单下载、校验并安装运行时包，不必重新打包 APK。
- APK 只保留必须随 APK 签名分发的原生库（JNI、Turnip、loader），其余组件均可替换。

## 6. 分步计划

每一步独立提交，都能单独回退。涉及 Rust 或协议头文件的步骤运行 `python3 tools/verify.py host`。

| 步骤 | 状态 | 内容 | 验收 |
| --- | --- | --- | --- |
| 0 | 已完成 | 合入线性 AHB、`TU_DEBUG=sysmem,noubwc`、原生 ARM64 `clock_nanosleep` 帧率控制（`UMESHU_TARGET_FPS_FILE`，支持 `60/45/30` 实时切换），以及 `PrefixManager` 不再向 `gameDir` 写回 `ddraw.ini` | 小米 13 上 `sislove` 本机、投屏与前后台切换无黑格（日志 `ubwc=0`）；运行期帧率切换生效 |
| 1 | 进行中 | 在 Rust 中定义带 `schema_version` 的 `GameFacts` 与 `GameSettings` v1（含 `virtual_desktop` / `game_resolution` / `window_mode` 等字段，移除 `busy_wait_throttle`）；`umeshu-host` 落地 `Fit` / `Integer` / `Stretch` 缩放模式；`library.json` 迁移旧数据；Kotlin 只读取，不再推导默认值 | 桌面单元测试覆盖旧数据迁移、默认值与三种缩放模式；设备上已有游戏可正常启动 |
| 2 | 待开始 | 新增 `umeshu-launch`，结合 `DeviceCaps`（含 `display` 与 `max_refresh_mhz`）生成 `LaunchPlan`（含 `display`、`live_controls`、`prefix_env_paths`、`stage_files`、`font_stamp_key`、`warnings`）；`PrefixManager` 改为执行器；分辨率、窗口模式、帧率、Turnip 参数、`ddraw.ini` 与 `dxvk.conf` 均由设置项驱动 | 桌面测试比对三条图形路径与不同分辨率输入生成的 `LaunchPlan`；设备上 GDI、cnc-ddraw、DXVK 各验证一款游戏 |
| 3 | 待开始 | 公开嵌入模式 AAR 接口（`UmeshuRuntime`、`GameHandle.updateLiveSettings`）与钩子，`apps/mobile` 改用新接口 | `apps/mobile` 中不再直接引用 `PrefixManager`；用一个示例钩子注入环境变量并在日志中验证；运行期切换缩放与帧率上限生效 |
| 4 | 待开始 | 运行时包清单、下载与校验 | 在未打包 Wine 的 APK 上，通过清单安装运行时后可启动游戏 |
| 5 | 待开始 | 按需补齐其余设置项与进阶能力：繁体编码、字形平滑、快进键、光盘镜像、超分辨率，以及评估独立进程 Binder 服务 | 每项附最小输入与可观察结果 |

## 7. 已确认决策与后续事项

### 7.1 已确认决策

1. **序列化依赖**：仅在宿主侧 crate（`umeshu-profile`、`umeshu-launch`）引入 `serde` 与 `serde_json` 用于带 `schema_version` 的配置和 `LaunchPlan` 序列化。游戏进程内代码（`umeshu-sync`、Wine 驱动）及线协议 `umeshu-protocol` 不引入任何序列化或运行时依赖，保持零运行时约束。
2. **`umeshu-wsi` 的去留**：保留 `platforms/android/umeshu/src/main/cpp/vk_loader/umeshu_vk_loader.cpp` 作为 Android 生产 Vulkan ICD 与 WSI 呈现实现；早期实验 crate `crates/umeshu-wsi` 已移除，不再维护双轨实现。
3. **prefix 归属与存储位置**：Wine prefix 必须位于支持 POSIX 符号链接的应用私有存储目录中，由 Umeshu 统一管理创建、升级与清理（不将 prefix 放在不支持 symlink 的共享存储，也不向 `gameDir` 回写 `ddraw.ini` 等生成文件）。
4. **接入方式优先级**：优先完成嵌入式 AAR 接口与钩子（第 1–3 步）并由 `apps/mobile` 落地验证；独立进程 Binder 服务与多会话支持延后至 AAR 接口稳定后再实施。

### 7.2 后续事项

1. **桌面平台执行器**：Linux 与 macOS 的执行器复用同一套 `umeshu-launch` 与 `LaunchPlan`，待第 2–3 步稳定后按宿主架构分别适配与验证。
