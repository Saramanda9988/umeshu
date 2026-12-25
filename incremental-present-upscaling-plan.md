# Umeshu GPU 损伤检测、静止帧跳过与增量超分实施方案

本文档针对 Umeshu 当前的 **DXVK（32 位 `dxvk-native` / 64 位与 32 位 PE DXVK）** 与 **OpenGL（`umeshu-gl` + Mesa Zink）** 图形呈现链路，制定分两步落地的实现方案：

- **阶段一**：宿主侧 **GPU Tile Diff + 静止帧跳过 + 局部脏区提交**（低风险 MVP，优先验证功耗与 SurfaceFlinger 降载收益）。
- **阶段二**：基于同一套脏区图与缓冲池状态机的 **Tile 级增量 GPU 超分**（复用现有 `UpscalerMode` 配置并支持运行期热切换）。

方案严格遵守 [AGENTS.md](AGENTS.md) 与 [docs/design.md](docs/design.md) 中的核心约束：不修改 DXVK/Mesa 上游渲染核心、游戏进程内代码不引入信号处理器与重型运行时、跨进程协议保持 `UMESHU_PROTOCOL_VERSION = 2` 兼容、核心规划状态机可在桌面端通过 `python3 tools/verify.py host` 独立验证。

---

## 1. 核心架构决策：为什么收口在宿主呈现侧？

Umeshu 在 Android 上存在三条 3D/OpenGL 渲染链路，但最终都会通过 `AHardwareBuffer`（AHB）与跨进程协议 `UMESHU_MSG_FRAME_PRESENT`（`UMESHU_BACKEND_VULKAN_SWAPCHAIN`）汇聚到宿主进程 `platforms/android/umeshu/src/main/cpp/host/host_jni.cpp` 的 `present_ahb_frame()`：

```mermaid
flowchart LR
    D1["32位 D3D8-11 (dxvk-native)"] --> AHB["线性/标准 AHardwareBuffer + Fence"]
    D2["32/64位 D3D9-11 (PE DXVK + winevulkan)"] --> AHB
    GL["OpenGL (umeshu-gl + Mesa Zink / EGL)"] --> AHB
    AHB -->|"UMESHU_HOST_SOCKET (v2)"| HJ["宿主 host_jni.cpp"]
    HJ --> VP["宿主 Vulkan Presenter (系统 libvulkan.so)"]
    VP -->|"阶段一: 0 脏块跳过"| SKIP["跳过提交 (省 SurfaceFlinger/面板刷新)"]
    VP -->|"阶段一: 有脏块直通 / 阶段二: 增量超分"| SC["ASurfaceControl + setDamageRegion"]
    SC --> SF["SurfaceFlinger / HWC"]
```

对比“做在游戏进程 `libumeshu_vk_loader.so`”与“做在宿主进程 `host_jni.cpp`（独立 `HostVulkanPresenter` 模块）”两个位置：

| 对比维度 | 游戏进程 `umeshu_vk_loader.cpp` | 宿主进程 `HostVulkanPresenter`（本方案选择） |
| --- | --- | --- |
| **覆盖链路** | 仅覆盖经由 Turnip + `vkQueuePresentKHR` 的路径；系统 Vulkan 模式与 Mesa Zink（走 Android EGL DRI2 `ANativeWindow::queueBuffer`，不走 `vkQueuePresentKHR`）无法统一覆盖 | **一次性覆盖全部路径**：`dxvk-native`、PE DXVK、Mesa Zink，且兼容 Turnip 与系统 Vulkan |
| **隔离与约束** | 处于游戏进程内，需严守极简与无运行时约束，Shader/管线异常可能拖垮游戏进程 | 位于宿主进程，崩溃与能力降级可无缝回退到原始 `present_ahb_frame()` 直通显示 |
| **带宽与驱动能力** | Turnip 路径默认开启 `TU_DEBUG=sysmem,noubwc`，多 pass 超分中间纹理带宽开销大 | 宿主使用系统 `libvulkan.so`（Adreno 原生驱动），输入通过 `VK_ANDROID_external_memory_android_hardware_buffer` 零拷贝导入，中间张量与高分画布使用设备私有 `OPTIMAL` 内存与硬件压缩 |
| **运行期热切换** | 需新增进程间控制消息，且游戏静止时无法立即刷新画面 | 直接响应 Kotlin `LiveSettingsPatch`（`upscaler` 已声明 `requires_restart: false`），静止画面下可基于缓存帧立即重算并刷新 |

---

## 2. 并发、乱序与同步模型

DXVK（后台 CS 线程录制 + Submit 线程提交）与 Mesa Zink（GL 顺序流 + batch 提交）在 CPU/GPU 侧存在流水线重叠，且 GPU 内部单帧的 Draw Call 与 Workgroup 是高度并行、乱序执行的，但**进入 `VkQueue` 的帧顺序是严格 FIFO 全序的**。

为确保增量检测与增量超分在并行环境下 100% 精确，统一采用以下同步契约：

1. **帧边界收口**：仅在完整一帧渲染完成并进入 `present_ahb_frame` 时接入。游戏侧发出的 `acquire_fence_fd`（来自 `vkQueueSignalReleaseImageANDROID` 或 EGL `queueBuffer`）代表本帧全部乱序绘制已完成并刷出缓存。
2. **零 CPU 停顿的 GPU 串联**：宿主通过 `VK_KHR_external_semaphore_fd`（`VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT`）将 `acquire_fence_fd` 导入为 `VkSemaphore`，让 GPU 在执行 Tile Diff 前自动等待游戏帧完成；若设备驱动不支持导入 `SYNC_FD`，则自动降级为 `poll(acquire_fence_fd)` 后提交。
3. **单队列严格串行编码**：宿主 Presenter 仅使用单个支持 Graphics + Compute 的 `VkQueue`，一帧内的 `Diff → Expand → Upscale → Copy/Blit` 全部编码在同一 `VkCommandBuffer` 中，阶段间通过 `vkCmdPipelineBarrier`（内存与图像布局屏障）同步，帧间通过前序 Fence / Timeline Semaphore 保证上一帧不再读取 `previous` 或写入持久化高分画布后才开始下一帧。
4. **天然抗丢帧（Mailbox 安全）**：Tile Diff 始终拿“当前待展示帧”对比“**上一次真正提交显示的参考帧** `previous`”，而非依赖上游不丢帧上报增量；即使高帧率下合并/丢弃了中间帧，像素差分结果依然是精确的累积变化。

---

## 3. 阶段一：GPU Tile Diff + 静止帧跳过 + 局部脏区提交

### 3.1 目标与范围

- 在不改变游戏画面内容和交互延迟的前提下，检测相邻两帧的 8×8 Tile 像素变化。
- **0 个脏块（静止帧）**：跳过 `ASurfaceTransaction_setBuffer` 与 `ASurfaceTransaction_apply`，避免 SurfaceFlinger 唤醒与 HWC 刷新（在 LTPO 屏幕上可触发面板自动降频）。
- **存在局部脏块**：直通提交游戏原始 AHB，同时将合并后的脏区包围盒通过 `ASurfaceTransaction_setDamageRegion` 传递给 SurfaceFlinger（API 29+ 动态符号解析，不可用时自动省略）。
- **零协议破坏**：不修改 `UMESHU_PROTOCOL_VERSION`（维持 v2）。

### 3.2 输入 AHB 与参考帧 `previous` 生命周期管理

当前游戏侧每个 Peer 最多注册 `UMESHU_MAX_SWAPCHAIN_SLOTS`（8）个 AHB 槽位（见 `crates/umeshu-protocol/include/umeshu_protocol.h`）。

- **AHB 导入缓存**：在 `HostVulkanPresenter` 中按 `(slot_index, generation, ahb_ptr)` 缓存已导入的 `VkImage`、`VkDeviceMemory` 与 `VkImageView`（使用 `VK_ANDROID_external_memory_android_hardware_buffer`）；槽位重置或 `generation` 变化时先等宿主队列空闲再销毁旧缓存。
- **避免 `previous` 读写竞争（关键安全点）**：
  - 正常 4 槽位以上轮转时，本帧 `slot_index` 不同于上一帧 `last_presented_slot`，且 `HostVulkanPresenter` 通过 `AHardwareBuffer_acquire` 持有上一帧 AHB 直到本帧 Diff 完成。
  - **防御性回退**：由于游戏进程的 `UmeshuSocketNativeWindow` 目前不会等待宿主释放信号才复用槽位（仅依靠 `kMinSlotReuseNs` 保护），若直接把前一个游戏 AHB 作为长期 `previous`，当游戏连续跑满 4 槽位轮转回到该槽位时可能发生写覆盖。
  - **解决方案**：宿主维护一张私有 `OPTIMAL` 纹理 `prev_input_image`（尺寸 `W × H`，格式 `R8G8B8A8_UNORM`）。每帧 Diff 完成后，**仅对脏块（或当 `dirty_tile_count > 0` 时对脏区包围盒 / 整帧）**将 `current` 同步复制到 `prev_input_image`（仅在有变化帧发生，静止帧 0 拷贝）。这样彻底切断了与游戏 Swapchain 槽位复用的所有竞争风险！

### 3.3 Tile Diff Compute Shader 设计

- **分块规格**：Tile 大小 `8 × 8` 像素；工作组 `layout(local_size_x = 8, local_size_y = 8, local_size_z = 1)`。
  - 以 1280×720 为例：`160 × 90 = 14,400` 个 Tile。
- **输入绑定**：
  - `binding 0`：`sampler2D` / `texture2D`（`current` AHB 导入视图）
  - `binding 1`：`texture2D`（`prev_input_image` 私有视图）
  - `binding 2`：`storage buffer` `DiffState`（Host-Visible + Coherent）：
    ```c
    struct DiffHeader {
        uint32_t dirty_tile_count;
        uint32_t bbox_min_tx; // 初始值 0xFFFFFFFF
        uint32_t bbox_min_ty; // 初始值 0xFFFFFFFF
        uint32_t bbox_max_tx; // 初始值 0
        uint32_t bbox_max_ty; // 初始值 0
        uint32_t reserved[3];
    };
    // 紧随其后为每 tile 1 bit 的 dirty_bitmap[ceil(tile_count / 32)]
    ```
- **执行流程**：
  1. 64 个线程各自 `texelFetch` 对应像素（越界像素视为相同），比较 `uvec4` 原始 8-bit 通道值（精确无损；后续可选 PushConstant 容差阈值用于去噪）。
  2. 通过 `shared uint s_changed`（或 subgroup `subgroupAny` 优化）归约该 8×8 Tile 是否有任意像素变化。
  3. 仅由 `gl_LocalInvocationIndex == 0` 的线程在 `s_changed != 0` 时：
     - `atomicAdd(header.dirty_tile_count, 1)`
     - `atomicMin / atomicMax` 更新 `bbox_min_tx/ty`、`bbox_max_tx/ty`
     - `atomicOr` 置位 `dirty_bitmap[tile_idx >> 5]` 的对应 bit。
- **预编译方式**：离线通过 `glslangValidator -V` 编译为静态 SPIR-V `uint32_t` 数组头文件（放入 `platforms/android/umeshu/src/main/cpp/host/shaders/`），不向 APK 引入任何运行时 Shader 编译器依赖。

### 3.4 帧处理流程与边界失效条件

以下任一条件触发时，跳过 Diff 并强制标记**全帧脏**（同时重置 `prev_input_image` 有效标志）：

1. 会话首帧或 `prev_input_valid == false`；
2. `surface_generation` 变更、Surface 重建或前后台恢复；
3. 内容分辨率 `(width, height)` 变更；
4. 视口几何 / `scaling_mode` 变更或 `needs_full_clear == true`；
5. 距离上次实际提交超过保活阈值（可选，例如防极端情况下外部录屏或系统缓存超时，默认关闭，实测决定）。

对于普通帧：
1. 重置 `DiffHeader` 与 `dirty_bitmap`（`vkCmdFillBuffer`）。
2. 提交 `Tile Diff` Compute Shader 并等待轻量 Fence。
3. 读取 `header.dirty_tile_count`：
   - **等于 0**：递增 `Session::stat_dedup_frames`，直接返回，不触发 `ASurfaceTransaction_apply`。
   - **大于 0**：
     - 将 `bbox` 换算为像素矩形 `damage_rect`（钳位至 `[0, W] × [0, H]`）；
     - 异步或同提交把 `current` 的 `damage_rect` 区域 `vkCmdCopyImage` 到 `prev_input_image`；
     - 调用 `ASurfaceTransaction_setBuffer` + `ASurfaceTransaction_setDamageRegion(tx, vk_surface, &damage_rect, 1)` + `ASurfaceTransaction_apply`。

### 3.5 `umeshu_vk_loader.cpp` 的可选协同优化

当前 `umeshu_vk_loader.cpp` 的 `shim_vkQueuePresentKHR` 在提交给 `queueBuffer` 前执行了 `wait_sync_fd(release_fence, 1000)` 阻塞游戏线程。

- **阶段一初期**：保持 `umeshu_vk_loader.cpp` 现有同步行为不变，优先确保零回归并测量宿主 Diff + 静止帧跳过的独立收益。
- **阶段一后期（可选对照开关 `UMESHU_VK_ASYNC_FENCE=1`）**：当宿主确认支持 `SYNC_FD` 导入时，允许 `umeshu_vk_loader.cpp` 直接把 `release_fence` 随 `UMESHU_MSG_FRAME_PRESENT` 透传给宿主（`sock_win_queue` 与 `host_jni.cpp` 已具备 fd 附带收发能力），由宿主 GPU 侧等待该 Fence，进一步降低游戏线程等待延迟。

---

## 4. 阶段二：Tile 级增量 GPU 超分（Damage-Limited Upscaling）

在阶段一验证通过且功耗/时序达标后，直接在 `HostVulkanPresenter` 内扩展同一条 Vulkan Compute 管线。

### 4.1 端到端渲染图

```mermaid
flowchart LR
    CUR["current AHB (W×H)"] --> DIFF["Pass 1: Tile Diff (8×8)"]
    PREV["prev_input_image (W×H, OPTIMAL)"] --> DIFF
    DIFF -->|"dirty_tile_count == 0"| SKIP["短路: 零超分 / 零提交"]
    DIFF -->|"dirty_bitmap"| EXP["Pass 2: 感受野膨胀 + 生成 Indirect Dispatch"]
    EXP -->|"dirty_tile_list + IndirectArgs"| UP["Pass 3..K: 增量超分 Compute (vkCmdDispatchIndirect)"]
    CUR --> UP
    UP -->|"仅覆写脏 Tile"| RET["持久化高分画布 retained_upscaled (2W×2H, OPTIMAL)"]
    RET -->|"按目标槽位 Damage Debt 局部拷贝"| OUT["输出 AHB 池 (3~4 槽位, 2W×2H)"]
    OUT -->|"release_fence + setDamageRegion"| SC["ASurfaceControl"]
```

### 4.2 感受野膨胀与间接派发（Expand + Indirect Dispatch）

1. **感受野半径计算**：
   - 每个超分滤镜模型静态声明其总感受野半径 $R$（单位：输入像素，如 CAS/FSR1 为 $R = 2$，轻量 Anime4K 为 $R = 6$）与单次输出倍率 $S$（如 $S = 2$）。
   - 对应的 Tile 膨胀半径 $r = \lceil R / 8 \rceil$（例如 $R = 2 \Rightarrow r = 1$，即每个脏 Tile 向上下左右各扩 1 圈 8×8 Tile）。
2. **Expand Compute Shader**：
   - 每个线程处理一个输出 Tile `(tx, ty)`，查询 `dirty_bitmap` 在 `[tx-r .. tx+r, ty-r .. ty+r]` 邻域内是否存在置位。
   - 若存在，原子追加 `(tx | (ty << 16))` 到 `dirty_tile_list[]`，并递增 `active_tile_count`。
   - 收尾由单工作组将 `active_tile_count` 写入 `VkDispatchIndirectCommand`（处理 65535 维度上限：`x = min(n, 65535)`, `y = ceil(n / 65535)`, `z = 1`）。
3. **高占比自动切换全屏模式**：
   - 当 `active_tile_count / total_tiles > 0.65`（如全屏淡入淡出、场景切换、片头影片播放）时，直接以紧凑全屏网格派发，避免间接索引读表带来的额外开销。
   - **视觉小说阅读场景**（仅对话框文字逐字出现或角色眨眼/口型）：通常活跃 Tile 仅占 **2%–12%**，GPU 超分算力与显存写入可减少 **85%–95%**。

### 4.3 多槽位输出与 Damage Debt（缓冲池一致性）

`ASurfaceControl` 提交需要多张输出 `AHardwareBuffer` 轮转（默认 3~4 槽位，避免覆盖 SurfaceFlinger 正在扫描显示的缓冲）：

- **持久化高分画布（`retained_upscaled_image`）**：
  - 单张 GPU 私有 `OPTIMAL` 纹理（尺寸 `S·W × S·H`），专门保存最新完整超分画面。
  - 超分 Pass 始终直接向 `retained_upscaled_image` 写入增量脏块，未变区域天然保持最新，无需跨槽位拼凑中间张量。
- **输出 AHB 槽位 Damage Debt 追踪**：
  - 宿主侧维护输出 AHB 槽位池（`OutputSlot[4]`），每个槽位记录一个 `debt_rect`（自该槽位上次提交以来，所有新帧的膨胀脏区并集，以及一个 `full_dirty` 标志）。
  - 第 $N$ 帧有新脏区 `frame_rect` 时：
    1. 对**所有**槽位执行 `slot[i].debt_rect = union(slot[i].debt_rect, frame_rect)`；
    2. 选择最久未用且已完成释放的输出槽位 `k`；
    3. 仅将 `retained_upscaled_image` 中 `slot[k].debt_rect` 区域 `vkCmdCopyImage` 到 `slot[k].ahb_image`；
    4. 清空 `slot[k].debt_rect`，导出 `release_fence_fd`，将 `slot[k].ahb` 连同 `damage_region = slot[k].debt_rect` 提交给 `ASurfaceControl`。
  - **缩放/旋转/切换超分模型时**：标记 `retained_upscaled_image` 全脏并置所有输出槽位 `full_dirty = true`，立刻基于 `prev_input_image` 触发一次完整重算与呈现，无需等待游戏输出下一帧。

### 4.4 纯 Rust 规划层下沉（保证桌面可单测）

为遵循 [AGENTS.md](AGENTS.md)“与 Android 无关的逻辑保持可在桌面上测试”的原则，在 `crates/umeshu-host` 中新增纯 Rust 模块 `crates/umeshu-host/src/damage.rs`（并通过 `umeshu_host.h` 暴露 C ABI），负责所有可确定性测试的状态机逻辑：

- `TileGrid`：分辨率与 8×8 Tile 网格换算、边界钳位；
- `expand_damage_rect(rect, radius_px, width, height)`：感受野膨胀计算；
- `OutputPoolDamageTracker`：多槽位 `damage_debt` 累积、槽位选择、分辨率/模式变更失效重置、Mailbox 丢帧合并；
- `UpscalerDispatchPolicy`：根据 `dirty_tile_ratio` 在 `Skip` / `Incremental` / `FullFrame` 三种执行策略间决策。

上述模块全部纳入 `cargo test -p umeshu-host` 与 `python3 tools/verify.py host`。

### 4.5 超分滤镜选型与分批接入

结合视觉小说（线条锐利、平涂色块、清晰 CJK 文字）与轻量 3D 游戏特性，按计算复杂度分两批扩展 `UpscalerMode`（[crates/umeshu-profile/src/types.rs](crates/umeshu-profile/src/types.rs)）：

| 枚举值 | 名称 | 定位与特点 | 感受野半径 $R$ | 接入阶段 |
| --- | --- | --- | --- | --- |
| `off` | Off | 关闭超分（仍可开启阶段一静止帧跳过） | — | 已有 |
| `fsr1` | FSR 1.0 (EASU + RCAS) | 2-pass 空间自适应边缘上采样 + 对比度锐化，FP16 友好、极低功耗、文字几乎无振铃，最适合作为阶段二首版基线 | 2 像素（1 Tile） | 阶段二首版 |
| `anime4k_fast` | Anime4K (Fast / Restore-S) | 面向二次元画风的轻量 CNN 线条恢复 + 2× 上采样，中间特征使用 `R16G16B16A16_SFLOAT` 存储纹理与 `VK_KHR_shader_float16_int8` | 4–6 像素（1 Tile） | 阶段二进阶 |

> 注：更重型的神经网络模型（如 ArtCNN / CuNNy）以及跨帧平移运动补偿（类似 Hitode `upscale_delta.wgsl` 的偏移假设投票）列为阶段二完成后的可选优化项，视骁龙 8 Gen 2 / 8 Gen 3 实测功耗决定是否引入。

---

## 5. 配置、热切换与调试可观测性

### 5.1 配置项与 Schema 变更

1. **`crates/umeshu-profile/src/types.rs`**：
   - 扩展 `UpscalerMode`：`Off`、`Fsr1`、`Anime4kFast`（保持 `#[serde(rename_all = "snake_case")]`，未知值反序列化兼容或明确校验）。
2. **`crates/umeshu-launch/src/schema.rs`**：
   - 更新 `upscaler` 字段 `options`，保持 `requires_restart: false`。
   - 阶段一静止帧跳过先通过环境变量 `UMESHU_VK_DEDUP`（`auto` / `on` / `off`）控制，待阶段 2 真机功耗验收达标后设为默认开启。
3. **Android Kotlin / JNI 热切换**：
   - `UmeshuModels.kt` / `LiveSettingsPatch` 已透传 `upscaler` 字符串；在 `host_jni.cpp` 增加 `nativeSetUpscalerMode(sessionHandle, mode)` 与 `nativeSetDamageOverlay(sessionHandle, enabled)`。

### 5.2 调试脏区高亮与运行期指标

- **脏区调试叠加（`UMESHU_DAMAGE_OVERLAY=1`）**：在 `HostVulkanPresenter` 中提供一个极简调试开关，将本帧实际重算的 Tile 边框以半透明高亮色叠加在输出画面上，方便真机肉眼直观核验：
  - 阅读静止时：屏幕无高亮闪烁，帧计数不再增长；
  - 对话框逐字打印时：仅对话框区域局部高亮，背景立绘完全静默；
  - 切场景时：全屏高亮一帧后迅速收敛。
- **遥测与验证计数**：
  - 在 `host_jni.cpp` 的 `Session` 中新增无锁原子计数器：`stat_dedup_frames`、`stat_incremental_frames`、`stat_full_frames`、`stat_last_dirty_tiles`、`stat_last_total_tiles`，导出到会话状态与 `collect-device` 诊断报告中。

---

## 6. 仓库模块与文件变更清单

| 模块 / 文件路径 | 阶段 | 改动说明 |
| --- | --- | --- |
| `crates/umeshu-host/src/damage.rs`（新增） | 一 / 二 | 纯 Rust `TileGrid`、感受野膨胀、`OutputPoolDamageTracker` 与调度策略，含完整单元测试 |
| `crates/umeshu-host/src/ffi.rs` & `include/umeshu_host.h` | 一 / 二 | 暴露 Damage Debt 状态机与策略决策 C ABI 给 `host_jni.cpp` |
| `platforms/android/umeshu/src/main/cpp/host/host_vulkan_presenter.hpp` & `.cpp`（新增） | 一 / 二 | 宿主 Vulkan 实例/设备初始化（复用 `libvulkan.so`）、AHB 导入缓存、Tile Diff、Expand、超分 Compute 管线与输出 AHB 池管理 |
| `platforms/android/umeshu/src/main/cpp/host/shaders/*.comp` & `*_spv.h`（新增） | 一 / 二 | `tile_diff.comp`（阶段一）、`tile_expand.comp`、`fsr1_easu.comp`、`fsr1_rcas.comp`、`anime4k_fast_*.comp`（阶段二）及离线编译产物 |
| `tools/compile_host_shaders.py`（新增） | 一 / 二 | 离线调用 `glslangValidator` 将 `.comp` 生成确定性 `*_spv.h` 头文件，并由 `verify.py host` 检查一致性 |
| `platforms/android/umeshu/src/main/cpp/host/host_jni.cpp` | 一 / 二 | 在 `present_ahb_frame()` 接入 `HostVulkanPresenter`；增加热切换 JNI、降级直通回退与无锁统计指标 |
| `platforms/android/umeshu/src/main/cpp/CMakeLists.txt` | 一 / 二 | 将 `host_vulkan_presenter.cpp` 编入 `umeshu_android_jni`（仅宿主库，不进入 `umeshu_vk_loader`） |
| `crates/umeshu-profile/src/types.rs` | 二 | 扩展 `UpscalerMode` 枚举（`Fsr1`、`Anime4kFast`） |
| `crates/umeshu-launch/src/schema.rs` & `lib.rs` | 二 | 更新 `SettingsSchema` 的 `upscaler` 选项与规划透传单测 |
| `platforms/android/umeshu/src/main/kotlin/...` | 二 | 将 `LiveSettingsPatch.upscaler` 绑定到 `nativeSetUpscalerMode`，并在 `:mobile` 示例页提供调试切换开关 |

---

## 7. 实施步骤与验证验收标准

严格对接 [docs/stage.md](docs/stage.md) 的验证与阶段 2 能耗测量方法，按以下里程碑推进：

### Milestone 1：宿主侧基础状态机与阶段一原型（Tile Diff + 静止帧跳过）

1. 完成 `crates/umeshu-host/src/damage.rs` 与 C ABI，运行 `python3 tools/verify.py host` 通过。
2. 实现 `HostVulkanPresenter` 的 AHB 导入、`prev_input_image`、`tile_diff.comp` 与 `ASurfaceTransaction_setDamageRegion`，挂接到 `host_jni.cpp` 的 `present_ahb_frame()`（受 `UMESHU_VK_DEDUP` 控制，初始化失败自动回退直通）。
3. **验证用例**：
   - **静态/局部变化探针**：在 `dxvk_probe_d3d11` 与 OpenGL Zink 探针上构造“3 秒完全静止 → 仅左下角 128×64 区域每帧变色 → 全屏切色”的最小输入，核对：
     - 静止期 `stat_dedup_frames` 持续增长、`presented_frames` 停止增长；
     - 局部变化期 `dirty_tile_count` 精确匹配变化区域，画面无撕裂、无残影、无黑帧；
     - 旋转屏幕、退后台恢复、切缩放模式后首帧强制全量提交且显示正常。

### Milestone 2：阶段一真机功耗对照（决定是否默认开启）

在骁龙 8 Gen 2 / 8 Gen 3 真机上固定同一款 DXVK 视觉小说与同一款 OpenGL 视觉小说样本（同一存档、亮度、音量、起始温度），对照 `UMESHU_VK_DEDUP=off` 与 `on`：

| 场景 | 必须记录的指标 | 通过门槛 |
| --- | --- | --- |
| 静止阅读（3 分钟） | 平均功率/电量消耗、Perfetto SurfaceFlinger 提交次数、`stat_dedup_frames` 占比、面板实际刷新率 | 静止期跳帧率 > 95%，SurfaceFlinger 合成次数显著下降，整机功耗降幅超过测量波动 |
| 自动播放（含语音与逐字对话，3 分钟） | 帧间隔 P50/P95、触控到首帧变化延迟、语音连续性 | 无可感知掉帧/卡顿，触控响应延迟回归 < 2 ms |
| 快进 / 转场动画（1 分钟） | `diff_gpu_us` 耗时、是否出现画面残影或闪黑 | 零残影、零闪黑，全屏变动帧额外 GPU 开销 < 0.4 ms |

### Milestone 3：阶段二增量超分（`fsr1` 基线 + `anime4k_fast`）

1. 实现 `tile_expand.comp`、`VkDispatchIndirectCommand`、`retained_upscaled_image`、输出 AHB 槽位池与 `OutputPoolDamageTracker` 集成。
2. 接入 `fsr1`（2-pass）并跑通运行期热切换 `off ↔ fsr1` 与 `UMESHU_DAMAGE_OVERLAY=1` 视觉核验。
3. 对比同一款 720p 视觉小说在 **关闭超分 / 全屏超分 / 增量超分** 三种模式下的 GPU 活跃时间与整机功耗：
   - 确认增量超分在“逐字对话/眨眼”场景下输出像素与全屏超分 **逐像素完全一致**（无 Tile 接缝、无感受野不足导致的边缘伪影）；
   - 确认局部更新场景 GPU 超分耗时显著低于全屏超分，且热降频延缓。
4. 基线达标后再引入 `anime4k_fast` 并更新 `docs/design.md` 与 `docs/stage.md`。

---

## 8. 风险与应对

| 风险点 | 表现 | 应对措施 |
| --- | --- | --- |
| **系统驱动与 Turnip AHB 布局/格式差异** | 不同 OEM 设备上 `VK_ANDROID_external_memory_android_hardware_buffer` 导入线性 AHB 时可能存在 `externalFormat` 或 stride 差异 | 严格通过 `vkGetAndroidHardwareBufferPropertiesANDROID` 查询 `memoryTypeBits`；对标准 `R8G8B8A8_UNORM` 显式校验支持情况，不支持即降级直通 |
| **感受野半径估计偏小** | 局部增量超分区域边缘出现 1–2 像素接缝或亮暗跳变 | 编写离线/真机像素一致性校验（全屏超分结果 vs 增量超分结果逐像素 `max_abs_diff == 0`），作为每个新滤镜合入的强制门禁 |
| **极低端/旧驱动同步 Fence 导入失败** | `vkImportSemaphoreFdKHR(SYNC_FD)` 返回错误 | 启动探测能力，失败时无缝退化为 CPU `poll(acquire_fence_fd)` 等待完成后再提交宿主管线 |
| **静止画面热切换 `upscaler` 不生效** | 游戏停止提交新帧导致界面无变化 | 宿主始终持有最新有效 `prev_input_image`，`nativeSetUpscalerMode` 触发时主动唤醒宿主渲染线程重跑一次全量超分与提交 |
