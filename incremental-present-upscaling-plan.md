# Umeshu GPU 损伤检测、静止帧跳过与增量超分实施方案

第一阶段用 GPU 比较相邻画面的 8×8 像素分块，跳过静止帧，并向合成器报告变化区域。第二阶段复用同一张脏区位图和输出缓冲池，按滤镜的采样范围扩展脏区，只对受影响的分块重新计算超分辨率画面。

## 1. Android 与 macOS 的呈现架构

`crates/umeshu-display/` 负责与平台无关的计算。Rust 的 `OutputPoolDamageTracker` 规划每帧的计算和复制范围，C++ 的 `umeshu_display::VkDisplayCore` 执行 Vulkan 1.1 Compute 任务。平台的窗口系统集成层负责取得图像、同步缓冲区和提交画面。

```mermaid
flowchart TB
    DX["dxvk-native 或 PE DXVK"] --> JNI["host_jni.cpp · present_ahb_frame"]
    GL["OpenGL 经 umeshu-gl 和 Mesa Zink"] --> JNI
    JNI -->|"AHardwareBuffer 与 SYNC_FD"| ADAPTER["Android WSI · HostVulkanPresenter"]
    MAC["macOS · x32 或 ARM64EC DXVK"] --> LAYER["Vulkan Present Layer · VK_LAYER_UMESHU_display"]
    LAYER --> MVK["随包 MoltenVK"] --> METAL["Metal"]
    subgraph DISPLAY["crates/umeshu-display"]
        CORE["umeshu_display::VkDisplayCore · Vulkan 1.1 Compute"]
        CORE <-->|"umeshu_display.h"| RUST["Rust · OutputPoolDamageTracker"]
        SH["8 个 GLSL 450 计算着色器"] -->|"SPIR-V"| CORE
    end
    ADAPTER <-->|"Vulkan 图像与帧处理结果"| CORE
    ADAPTER -->|"静止帧"| SKIP["跳过提交"]
    ADAPTER -->|"原始或输出 AHB 与脏区"| TX["host_jni.cpp · ASurfaceControl"]
    TX --> SF["SurfaceFlinger"]
    LAYER <-->|"交换链图像与帧处理结果"| CORE
```

### 1.1 Android 宿主呈现

32 位 `dxvk-native`、32 位与 64 位 PE DXVK 以及 Mesa Zink 都通过 `UMESHU_MSG_FRAME_PRESENT` 将帧交给 `present_ahb_frame()`。在宿主处理这些帧也能覆盖使用 EGL `queueBuffer` 的 OpenGL 游戏。游戏进程沿用 [协议 v2](crates/umeshu-protocol/include/umeshu_protocol.h) 和原有驱动，遵循 [AGENTS.md](AGENTS.md) 与 [运行时设计](docs/design.md) 的进程隔离约束。

`HostVulkanPresenter` 是 `VkDisplayCore` 的轻量 Android WSI 适配器。它导入输入 `AHardwareBuffer`，管理输出池、`SYNC_FD` 和 `OutputRelease`，再将 `PresentOutcome` 交给 `host_jni.cpp`。其中 `submit_ahb()` 负责向 `ASurfaceControl` 提交事务。初始化或导入失败时，宿主可以保留原始缓冲区和同步栅栏，继续显示游戏画面。

### 1.2 macOS Apple Silicon 的 Vulkan Present Layer

在自包含的 ARM64 Wine 与 FEX 运行时中，x86 游戏使用 x32 DXVK，x64 游戏使用 ARM64EC DXVK。Vulkan Present Layer `VK_LAYER_UMESHU_display` 位于 DXVK 与随包提供的 MoltenVK 之间。运行时从 `UMESHU_RUNTIME_DIR` 下的 `display/umeshu_display_layer.json` 加载 `libumeshu_display_vk_layer.dylib`。

macOS 的呈现层和 Android 的轻量适配器 `HostVulkanPresenter` 共用 `VkDisplayCore`、Rust 帧规划和 SPIR-V 着色器。呈现层在 `vkQueuePresentKHR` 处调用共享核心比较画面。帧计划为 `Skip` 时，呈现层省去从 MoltenVK 交换链获取图像和提交画面的操作。画面变化时，呈现层获取输出图像，按需执行 2 倍增量超分辨率处理，再通过信号量同步呈现。交换链重建后，首帧需完整刷新。

## 2. 并发、乱序与同步模型

1. **输入就绪。** Android 适配器收到 `acquire_fence_fd` 后，尝试通过 `VK_KHR_external_semaphore_fd` 将 `SYNC_FD` 导入为 Vulkan 信号量。导入失败时通过 `poll` 等待生产者完成。
2. **差分与调度。** 计算核心先执行差分，等待结果可读后将统计信息交给 Rust。需要更新画面时，再提交参考图像更新、超分和复制命令。各阶段通过 Vulkan 屏障约束读写顺序。
3. **参考帧。** 差分使用核心保存的上一次有效输入。即使游戏省略中间帧，下一次比较仍覆盖两幅画面之间的全部变化。呈现失败时使缓存失效，下次按整帧处理。
4. **Android 输出复用。** GPU 完成输出写入的栅栏交给合成器。合成器释放上一张图像的栅栏由 `OutputRelease` 保存，适配器在复用该图像前等待释放。

## 3. 阶段一的分块差分与局部脏区提交

### 3.1 Android 显示事务

在关闭超分和调试叠加时，宿主对有变化的画面提交原始 AHB。系统提供 `ASurfaceTransaction_setDamageRegion` 时，宿主附带变化区域。启用静止帧跳过后，参考图像有效且没有待处理变化的帧省去整次显示事务。

### 3.2 输入 AHB 与参考帧生命周期

Android 适配器按 `slot_index`、`generation` 和 AHB 标识缓存导入的图像，槽位上限由 `UMESHU_MAX_SWAPCHAIN_SLOTS` 定义。游戏会循环使用输入槽位，因此计算核心单独保存一张与输入等大的私有参考图像。每次差分后，核心按 `input_damage` 从当前图像复制变化区域。滤镜读取更新后的参考图像，静止画面切换滤镜时也能使用这份副本。

### 3.3 Tile Diff Compute Shader 设计

`tile_diff.comp` 为每个 8×8 分块分配一个工作组。1280×720 的输入共有 160×90 个分块。描述符集 0 的绑定 0 和 1 分别为 `uCurrent` 和 `uPrevious`，绑定 2 为 `DiffState` 存储缓冲区。

| `DiffState` 字段 | 用途 |
| --- | --- |
| `dirty_tile_count` | 发生变化的分块数 |
| `bbox_min_tx`、`bbox_min_ty`、`bbox_max_tx`、`bbox_max_ty` | 包含首尾分块的包围盒，最小值初始化为 `UINT32_MAX` |
| `active_tile_count`、`reserved0`、`reserved1` | 扩展后的分块数和两个保留字段 |
| `dirty_bitmap` | 位于 32 字节头部之后，每个分块占一位 |

每个线程用 `texelFetch` 读取对应像素，将颜色还原为四个 8 位通道后比较。边缘分块中超出图像范围的线程仍参加工作组同步。工作组通过共享变量 `s_changed` 汇总结果，首个线程使用原子操作更新计数、包围盒和位图。

### 3.4 帧处理流程与边界失效条件

首帧、输入尺寸变化、表面重建或视口变化时，宿主要求完整刷新。一般帧由 `OutputPoolDamageTracker::plan_frame` 根据差分结果制定计划。

| `DispatchAction` | 计算与呈现 |
| --- | --- |
| `Skip` | 保留当前画面和下一输出槽位，省去超分与提交 |
| `Incremental` | 更新局部参考图像，按需处理受影响的输出分块 |
| `FullFrame` | 计算整帧，按槽位需要确定复制范围 |

### 3.5 Android 游戏侧同步的可选优化

`platforms/android/umeshu/src/main/cpp/vk_loader/umeshu_vk_loader.cpp` 中的 `shim_vkQueuePresentKHR` 在 `queueBuffer` 前调用 `wait_sync_fd(release_fence, 1000)`。第一阶段保留此行为。后续可单独对照由宿主等待生产者栅栏的方式，测量游戏线程等待时间和画面延迟。

## 4. 阶段二的分块增量超分

### 4.1 端到端渲染图

```mermaid
flowchart TB
    CUR["当前输入"] --> DIFF["tile_diff.comp"]
    PREV["私有参考图像"] --> DIFF
    DIFF -->|"脏块数和包围盒"| PLAN["OutputPoolDamageTracker"]
    PLAN -->|"Skip"| SKIP["跳过提交"]
    DIFF -->|"dirty_bitmap"| EXP["tile_expand.comp"]
    PLAN -->|"Incremental"| EXP
    EXP --> FINAL["tile_finalize_indirect.comp"]
    FINAL -->|"vkCmdDispatchIndirect"| UP["FSR 1.0 或 Anime4K Fast"]
    PLAN -->|"FullFrame · 整帧网格"| UP
    UP --> RET["持久化超分画布"]
    RET -->|"output_copy_rect"| OUT["目标槽位"]
    OUT -->|"output_damage_rect"| WSI["平台呈现"]
```

### 4.2 感受野膨胀与间接派发

滤镜的感受野半径为 $R$ 个输入像素，分块扩展半径为 $r = \lceil R / 8 \rceil$。`tile_expand.comp` 检查每个分块周围 $r$ 圈内的脏区位图，将需要重算的坐标加入 `active_tiles.packed_coords`，同时递增 `active_tile_count`。

`tile_finalize_indirect.comp` 将计数 $n$ 转成 `VkDispatchIndirectCommand`，其中 `x = min(n, 65535)`、`y = ceil(n / 65535)`、`z = 1`。后续滤镜按列表处理分块。原始脏块占比超过 65% 或扩展后的输入包围盒覆盖整幅图像时，跟踪器选择整帧计算。此时输出复制范围仍由实际变化决定。

### 4.3 多槽位输出与缓冲池一致性

计算核心在持久化超分画布上更新变化的分块。`OutputPoolDamageTracker` 按提交顺序轮转 2 至 8 个逻辑槽位，Android 适配器管理对应的 AHB。每个槽位累积自上次使用以来的变化。

| 帧计划字段 | 使用位置 | 含义 |
| --- | --- | --- |
| `input_damage` | 更新参考图像 | 当前输入发生变化的范围 |
| `expanded_input_damage` | 计算滤镜覆盖范围 | 按感受野扩展并裁剪后的输入矩形 |
| `output_copy_rect` | 从画布复制到目标槽位 | 包含该槽位需要补充的历史变化 |
| `output_damage_rect` | 向合成器报告脏区 | 本次提交相对上一幅画面的变化 |

例如，槽位首次使用时需要复制整幅画面。此后如果该槽位错过了区域 A 的变化，本帧又只有区域 B 变化，则复制范围覆盖 A 和 B，合成器只需更新 B。切换滤镜或改变内容尺寸时，跟踪器使画布与所有槽位失效。

### 4.4 Rust 帧规划与 C ABI

`crates/umeshu-display/src/damage.rs` 中的 `TileGrid` 将分块坐标转换为像素矩形，`PixelRect::expand` 按滤镜半径扩展边界。`OutputPoolDamageTracker` 负责合并丢帧变化、规划槽位、记录帧统计并返回 `FrameDecision`。这些操作可以在桌面上独立测试。

`crates/umeshu-display/include/umeshu_display.h` 声明 C ABI，Android 上由 `libumeshu_display.so` 导出，macOS 上由 `libumeshu_display.dylib` 导出。调用方通过 `umeshu_display_damage_tracker_new` 创建跟踪器，使用 `umeshu_display_damage_tracker_reconfigure` 配置尺寸和滤镜，再调用 `umeshu_display_damage_tracker_plan_frame` 取得 `umeshu_display_decision`。提交失败后调用 `umeshu_display_damage_tracker_invalidate`，销毁时调用 `umeshu_display_damage_tracker_free`。

### 4.5 共享着色器与滤镜

`crates/umeshu-display/shaders/` 包含 8 个跨平台 GLSL 450 计算着色器。`tools/compile_display_shaders.py` 使用 `glslangValidator` 面向 Vulkan 1.1 离线编译，以 `spirv-val` 验证 SPIR-V。C++ 通过 `shaders/all_display_shaders_spv.h` 引入生成的头文件，Rust 通过 `src/shaders.rs` 中的 `DisplayShader::spirv_words()` 读取 `src/shaders_spv.rs` 中的同一份字节码。

| 用途 | GLSL 源文件 | 处理结果 |
| --- | --- | --- |
| 分块差分 | `tile_diff.comp` | 脏区位图、计数和包围盒 |
| 扩展与派发 | `tile_expand.comp`、`tile_finalize_indirect.comp` | 活跃分块列表和间接派发参数 |
| `fsr1` | `fsr1_easu.comp`、`fsr1_rcas.comp` | 2 倍上采样与锐化，感受野半径 2 像素 |
| `anime4k_fast` | `anime4k_fast_luma.comp`、`anime4k_fast_upscale.comp` | 亮度梯度与 2 倍上采样，感受野半径 6 像素 |
| 调试叠加 | `damage_overlay.comp` | 在输出图像标记本帧重算的分块边界 |

## 5. 配置、热切换与调试指标

`crates/umeshu-profile/src/types.rs` 定义 `UpscalerMode`，`crates/umeshu-launch/src/schema.rs` 将 `upscaler` 的选项设为 `off`、`fsr1` 和 `anime4k_fast`，默认值为 `off`。关闭超分后仍可独立启用静止帧跳过。

Android 通过 `LiveSettingsPatch` 的 `upscaler`、`damageOverlay` 和 `frameDedup` 分别调用 `nativeSetUpscalerMode`、`nativeSetDamageOverlay` 和 `nativeSetFrameDedupEnabled`。画面静止时，宿主可以通过 `reprocess_retained_frame()` 重新处理缓存的输入，让滤镜变化立即生效。

`nativeGetPresenterStats` 返回静止帧跳过次数、增量帧数、整帧数、最近一次差分的脏块数、分块总数和呈现器启用状态。调试叠加只绘制在输出图像上，避免影响下一次差分。

macOS 的 Vulkan 启动计划在检测到显示层后设置 `VK_INSTANCE_LAYERS=VK_LAYER_UMESHU_display` 和 `UMESHU_DISPLAY_DEDUP=1`，并通过 `UMESHU_DISPLAY_UPSCALER` 传递所选滤镜。检测到内置 MoltenVK 时，计划同时设置 `UMESHU_MOLTENVK=1`。

## 6. 模块布局与平台打包

在 Android 上，Cargo 将 Rust 代码构建为 `libumeshu_display.so`，CMake 将共享 C++ 核心与 Android 适配器编入 `libumeshu_android_jni.so`。两者均在宿主进程运行，游戏进程的 `libumeshu_vk_loader.so` 保持独立。

| 模块或文件 | 职责 |
| --- | --- |
| `crates/umeshu-display/src/damage.rs` | 跨平台 Rust 帧规划与 `OutputPoolDamageTracker` 单元测试 |
| `crates/umeshu-display/src/ffi.rs`、`crates/umeshu-display/include/umeshu_display.h` | `libumeshu_display.so` 和 `libumeshu_display.dylib` 的 C ABI 实现和声明 |
| `crates/umeshu-display/tests/c_abi.rs` | 测试 C ABI 的配置、帧规划与统计 |
| `crates/umeshu-display/shaders/`、`crates/umeshu-display/src/shaders.rs` | 八个 GLSL 450 计算着色器、C++ SPIR-V 头文件及 Rust 访问接口 |
| `crates/umeshu-display/cpp/umeshu_vk_display_core.{hpp,cpp}` | `umeshu_display::VkDisplayCore` 实现与平台无关的 Vulkan 1.1 Compute 管线、参考图像和超分画布 |
| `crates/umeshu-display/cpp/umeshu_vk_layer.cpp` | macOS 的 `VK_LAYER_UMESHU_display` 实现，负责交换链图像、同步与呈现 |
| `tools/build_macos.py` | `display-layer` 构建 Rust 动态库和 Vulkan 呈现层，`bundle` 将两者与层清单一同放入 `runtime/display/` |
| `tools/compile_display_shaders.py` | 生成并核对 C++ 头文件和 `crates/umeshu-display/src/shaders_spv.rs` |
| `tests/test_display_shaders.py` | 核对 Rust 与 C++ 的 SPIR-V，验证描述符绑定和推送常量布局 |
| `platforms/android/umeshu/src/main/cpp/host/host_vulkan_presenter.{hpp,cpp}` | `HostVulkanPresenter` 适配 Android WSI，负责 AHB 导入与输出池、`SYNC_FD`、`OutputRelease` 及 `ASurfaceControl` 所需的呈现结果 |
| `platforms/android/umeshu/src/main/cpp/host/host_jni.cpp` | `present_ahb_frame()` 处理帧结果，`submit_ahb()` 提交显示事务并注册释放回调 |
| `platforms/android/umeshu/src/main/cpp/CMakeLists.txt` | 将 C++ 计算核心与 Android 适配器编入宿主 JNI 库 |
| `tools/build_android.py`、`.github/workflows/release.yml` | 构建并暂存 `libumeshu_display.so`，检查 ARM64 架构，保存和恢复构建缓存 |

`rust-android` 将 `libumeshu_display.so` 与 `libumeshu_host.so` 一同放入 `platforms/android/umeshu/src/main/jniLibs/arm64-v8a/`。发布检查要求示例应用和插件的调试版 APK 包含 `lib/arm64-v8a/libumeshu_display.so`，调试版与发布版 AAR 包含 `jni/arm64-v8a/libumeshu_display.so`。

macOS 运行时将 Rust 库 `libumeshu_display.dylib`、Vulkan 呈现层 `libumeshu_display_vk_layer.dylib` 和层清单放在 `display/`，将 MoltenVK 库与 ICD 清单放在 `moltenvk/`。完整目录见[插件接入指南](docs/plugin-integration.md)。

## 7. 验收方法

### 7.1 共享组件与 Android 呈现

在仓库根目录运行以下检查。Rust 测试覆盖帧规划和 C ABI，着色器检查覆盖生成结果及接口，宿主检查覆盖仓库集成。

```sh
cargo test -p umeshu-display
python3 tools/compile_display_shaders.py --check
python3 -m unittest discover -s tests -p 'test_display_shaders.py'
python3 tools/verify.py host
```

在 `dxvk_probe_d3d11` 和 OpenGL Zink 探针中使用相同输入。先静止 3 秒，再让左下角 128×64 区域每帧变色，最后全屏切色。静止时 `stat_dedup_frames` 应持续增加，`presented_frames` 应保持原值。变化区域从分块边界开始时，局部变化应恰好覆盖 128 个分块。旋转屏幕、恢复前台或切换缩放模式后，首帧应完整刷新。

### 7.2 阶段一真机功耗对照

在骁龙 8 Gen 2 和 8 Gen 3 上分别选用同一款 DXVK 视觉小说和同一款 OpenGL 视觉小说。固定存档、亮度、音量和起始温度，按 [阶段计划](docs/stage.md) 对照 `frameDedup` 关闭和开启时的表现。

| 场景 | 必须记录的指标 | 通过门槛 |
| --- | --- | --- |
| 静止阅读 3 分钟 | 平均功率、Perfetto 中的 SurfaceFlinger 提交次数、跳帧率、面板刷新率 | 跳帧率超过 95%，合成次数显著下降，整机功耗降幅超过测量波动 |
| 自动播放 3 分钟，包含语音与逐字对话 | 帧间隔 P50 和 P95、触控到首帧变化延迟、语音连续性 | 画面和语音连续，触控响应延迟增幅小于 2 ms |
| 快进与转场动画 1 分钟 | GPU 差分耗时、画面残影或闪黑 | 全屏变化时额外 GPU 开销小于 0.4 ms，画面无残影或闪黑 |

### 7.3 阶段二增量超分

在同一款 720p 视觉小说上分别测试关闭超分、整帧超分和增量超分。先验证 `fsr1`，再用相同场景验证 `anime4k_fast`。对逐字对话、角色眨眼和转场逐像素比较整帧与增量输出，要求最大绝对差为零。比较 GPU 活跃时间、整机功耗和热降频时间，确认局部更新降低计算开销。

静止时切换滤镜并启用 `damageOverlay`，核对整帧刷新和后续局部更新。复用输出槽位时应清除上次调试叠加的边框。记录设备、驱动、样本、测量数据与证据文件。

### 7.4 macOS 呈现与交换链重建

在 Apple Silicon ARM64 上分别运行 x32 和 ARM64EC DXVK 样本，核对实际加载的层和 MoltenVK 均来自运行时目录。沿用第 7.1 节的静止、局部变化和全屏切色输入，检查重复帧处理与局部更新。启用两种滤镜分别与整帧结果对照。调整窗口尺寸触发交换链重建，检查首帧完整性与后续呈现，记录异常闪烁、残影或停顿。

## 8. 异常处理与验证

| 情况 | 应对措施 |
| --- | --- |
| 系统驱动与 Turnip 的 AHB 格式或布局存在差异 | 通过 `vkGetAndroidHardwareBufferPropertiesANDROID` 查询内存属性并检查格式，导入失败时提交原始 AHB |
| 滤镜感受野偏小，分块边缘出现接缝 | 用整帧结果校验增量输出，调整感受野后重新比较每个像素 |
| `SYNC_FD` 导入失败 | 通过 `poll` 等待栅栏，再提交计算任务 |
| 静止时切换滤镜 | 参考输入有效时重新计算整帧，否则等待下一张有效输入 |
