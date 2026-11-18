# Umeshu 分阶段实现规划与模块拆解

本文档承接 [docs/design.md](design.md) 第 11 节，结合已拉取固定的上游源码基线（`wine-11.0`、`FEX-2611.1`、`dxvk v3.1.1`、`cnc-ddraw v7.1.0.0`、`mesa-26.3.0`），明确各子系统的工程落点、接口边界与分步推进顺序。

---

## 1. 上游基线与关键技术确认

### 1.1 Mesa Turnip（`mesa-26.3.0`）Android 构建与 AHB 互操作

- **独立驱动构建方案**（参考 `nihui/mesa-turnip-android-driver`）：
  - Meson 配置：`gallium-drivers=[]`、`vulkan-drivers=['freedreno']`、`freedreno-kmds=['kgsl']`、`platforms=['android']`、`android-stub=true`、`cpp_rtti=false`。
  - **Bionic 命名空间绕过**：Android NDK 应用进程无法直接 `dlopen` 系统私有库 `libhardware.so` 与 `libsync.so`。通过补丁在 `src/android_stub/` 中引入基于 `/proc/self/maps` + ELF `.dynsym` 解析的 `dlfcn_nougat`，将 `hardware_stub` 与 `sync_stub` 改为静态链接并转发至进程已加载的系统库符号。
  - **扩展全开**：补丁修改 `vk_android_allowed_extensions`，放开 DXVK 所需的桌面级 Vulkan 扩展（BCn 纹理、几何着色器、Transform Feedback 等在 Adreno 740/750 上原生支持）。
- **AHardwareBuffer / UBWC 布局风险点**（Phase 0 首要真机验证项）：
  - `src/vulkan/runtime/vk_android.c` 的 `vk_android_get_ahb_layout` 经 `u_gralloc` 查询缓冲平面布局与 DRM format modifier。
  - 在非 root 应用进程内，`U_GRALLOC_TYPE_CROS` / `GRALLOC4 (IMapper4)` 可能受限于 Binder / HAL 访问，自动回退顺序在 `src/util/u_gralloc/u_gralloc.c` 中依次为 `cros` → `gralloc4` → `libdrm` → `qcom` (`u_gralloc_qcom.c`) → `fallback`。
  - 真机需实测 `u_gralloc_qcom` 对高通 `private_handle_t`（含 UBWC modifier）的识别是否与 HyperOS SurfaceFlinger 一致；若 UBWC modifier 不匹配，先禁用压缩标志路径或回退高通系统驱动 + BCn 软解。

### 1.2 Wine 11 同步、计时与窗口表面接入点

- **用户态 ntsync（`umeshu-sync`）**：
  - `wine-11.0` 已在 `server/inproc_sync.c` 与 `dlls/ntdll/unix/sync.c` 内置完整的 `/dev/ntsync` 对接（`get_inproc_device_fd`、`get_inproc_sync_fd`、`linux_wait_objs`）。
  - 无需改动句柄缓存与协议逻辑：只需让 `wineserver` 创建一块共享 `memfd` 作为“设备 fd”下发给各客户端进程，将 `ioctl(dev_fd, NTSYNC_IOC_*, ...)` 替换为调用 `libumeshu_sync.a` 的 C ABI（`umeshu_ntsync_*`）。
- **忙等调控（Spin / Busy-Wait Throttling）**：
  - Wine 侧统计点：`dlls/ntdll/unix/sync.c` 中的 `NtQueryPerformanceCounter`、`NtDelayExecution(timeout == 0)`、`NtYieldExecution`；`dlls/ntdll/time.c` / `dlls/kernelbase/sync.c` 中的 `NtGetTickCount` / `GetTickCount[64]`；`dlls/win32u/message.c` 中的 `NtUserPeekMessage` 空队列分支。
  - 阻塞重置点：`server_wait`、`umeshu_ntsync_wait_*`、`NtDelayExecution(timeout > 0)`、帧提交（`umeshu-wsi` / `wineandroid.drv`）以及收到触摸/按键按下状态时清零计数。
  - FEX 侧统计点：在 `FEX-2611.1` 的 `RDTSC` / `RDTSCP` 后端加入同构 TLS 计数器，连续高频读取且无系统调用时微睡至下一毫秒边界。
- **GDI / DirectDraw 脏区直通**：
  - `wineandroid.drv` 实现 `window_surface`，直接消费 Wine `win32u` 维护的 dirty bounds，仅将变化矩形写入 `AHardwareBuffer` 并连同脏区列表（最多 `MAX_DIRTY_RECTS` 个，超出则合并包围盒）发给 `umeshu-host`。
  - `cnc-ddraw`（`v7.1.0.0`）选 GDI 渲染后端，在 `dds_Lock` / `dds_Unlock` / `dds_Blt` / `dds_BltFast` 记录脏矩形，替代全屏 `InvalidateRect`。

---

## 2. 仓库模块与代码骨架映射

| 模块路径 | 产出形态 | 核心职责 |
| :--- | :--- | :--- |
| `crates/umeshu-protocol` | Rust `rlib` + C ABI 布局 | 协议握手、`FramePresent`（缓冲槽位、尺寸、全帧摘要、脏矩形数组）、`WindowGeometry`、`InputEvent`、`LifecycleCmd`、`PerfHint` |
| `crates/umeshu-sync` | Rust `rlib` + `staticlib` | 零堆分配共享内存（`memfd`）槽位池、Event / Mutex / Semaphore 状态机、futex 等待原语抽象、`umeshu_ntsync_*` C ABI |
| `crates/umeshu-wsi` | Rust `cdylib` (`libVkLayer_umeshu_wsi.so`) | Vulkan Layer 协商入口、AHB 交换链映射、帧摘要去重（`FrameDeduplicator`）、空闲/重复帧限速（`PresentPacer`） |
| `crates/umeshu-host` | Rust `cdylib` (`libumeshu_host.so`) | 会话监管（`SessionSupervisor`：进程组 `SIGSTOP`/`SIGCONT`）、合成器（`Compositor`：零拷贝直通、按需超分、动态刷新率状态机）、触摸手势状态机（`TouchTranslator`） |
| `crates/umeshu-profile` | Rust `rlib` | 引擎指纹识别（Kirikiri2/Z、SiglusEngine、BGI、Artemis、Unity Mono/IL2CPP 等）与零配置启动参数生成 |
| `wine/wineandroid.drv/` | C（嵌入 Wine 构建树） | Android 无桌面显示驱动：`window_surface` 脏区提取、`AHardwareBuffer` 映射更新、Unix socket 提交、Vulkan surface 对接 |
| `wine/wineaaudio.drv/` | C（嵌入 Wine 构建树） | `mmdevapi` AAudio 省电模式后端骨架 |
| `upstream/<name>/patches/` | Git diff / 补丁说明 | Mesa Turnip Android 构建补丁、Wine ntsync 替换与忙等调控补丁、FEX RDTSC 调控补丁、cnc-ddraw 脏区补丁 |
| `tools/` | Shell 脚本 | 上游源码拉取校验与交叉编译入口脚本 |

---

## 3. 分阶段实施步骤与里程碑

### Phase 1：最小可玩链路（32 位 Galgame + 64 位轻量 Unity）

1. **协议传输与宿主合成**：在 `umeshu-host` 接入 Unix socket `SCM_RIGHTS` 收发与 Android NDK `ASurfaceControl` / `ASurfaceTransaction`，打通零拷贝上屏与触控单指/双指/滚轮手势。
2. **显示与呈现双通路**：
   - GDI / DDraw：完成 `wineandroid.drv` 的 `window_surface` 脏区拷贝与 `cnc-ddraw` 脏区补丁，跑通首款 32 位 GDI/DDraw 视觉小说（含汉化 Hook DLL）。
   - D3D9 / D3D11：完成 `umeshu-wsi` 对 `vkCreateSwapchainKHR` / `vkQueuePresentKHR` 的拦截与 `sync_fd` 传递，配合 `dxvk v3.1.1` 跑通首款 64 位 Unity 2D 游戏。
3. **音频与零配置启动**：完成 `wineaaudio.drv` 基础播放流；接入 `umeshu-profile` 自动选择 `wine` 加载器、Locale（Shift-JIS / GBK）与 DLL Overrides。

### Phase 2：功耗与同步深度优化

1. **启用 `umeshu-sync`**：接入 Wine `inproc_sync`，跑通 Wine `ntdll` 同步测试集（重点验证多对象 `wait-all` 原子性与客户端强杀后的槽位清理），消除跨进程 `wineserver` 等待往返。
2. **呈现去重、限速与动态刷新率**：启用 `umeshu-wsi` 帧摘要去重与静止限速；联动 `umeshu-host` 的 `ASurfaceTransaction_setFrameRate` 与 ADPF `APerformanceHintSession`。
3. **忙等调控调优**：开启 Wine 时钟/消息忙等调控与 FEX `RDTSC` 调控，在代表性老引擎上实测单核空转消除效果并校准阈值。
4. **按需超分与生命周期**：加入静止帧零开销的 FSR1 / Anime4K Vulkan Compute pass；完善切后台 `SIGSTOP` + 释放音频焦点、回前台 `SIGCONT` 恢复机制。

### Phase 3：兼容面补齐与稳定性收敛

1. **字体、IME 与视频**：内置 CJK 字体集自动映射日文/中文假名度量；打通 Android InputConnection → Wine IMM32 名字输入；接入 Android 构建的 GStreamer 支撑 `winegstreamer` OP/ED 硬解或软解。
2. **Profile 规则库扩充与崩溃遥测**：按实测游戏扩充 `umeshu-profile` 指纹规则，生成结构化启动与崩溃报告供宿主应用展示。
