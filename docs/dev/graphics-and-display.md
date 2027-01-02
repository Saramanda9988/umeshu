# 图形、显示与增量超分规范

> 最后更新：2027-01-02 12:21 +08:00
> 覆盖范围：`upstream/wine/dlls/winemac.drv`、`upstream/winemetalgl`、`crates/umeshu-display`、`crates/umeshu-gl`、`crates/umeshu-dxvk/`、`crates/umeshu-dxmt/`、`platforms/android/umeshu/src/main/cpp/vk_loader/`。
> 本文件只约束架构边界、同步不变量与校验规则，文件落点见 [anchors.md](anchors.md)。

## 职责边界与共享核心

- MUST 与平台无关的 8×8 分块变化跟踪、多槽位输出池调度（`OutputPoolDamageTracker`）、GLSL 计算着色器与 Vulkan 1.1 Compute 核心（`VkDisplayCore`）统一收敛在 `crates/umeshu-display/`。
- MUST 平台 WSI 层保持轻量适配定位：Android 侧 `HostVulkanPresenter` 仅处理 `AHardwareBuffer` 导入、`SYNC_FD` 同步与 `ASurfaceControl` 提交；macOS 侧 `VK_LAYER_UMESHU_display` 在传统模式下拦截交换链呈现、读取 `UMESHU_DISPLAY_CONFIG_FILE` 与衔接 MoltenVK，在宿主模式（`UMESHU_MACOS_PRESENT=host` 且 `UMESHU_HOST_SOCKET` 非空）下通过虚拟离屏交换链向 `UmeshuMacHost` 提交 1× 原生 RGBA8888 画面。不得在任一平台复制差分/超分规划逻辑。
- MUST 呈现层或超分初始化/导入失败时具备安全回退语义（保留原始画面提交或完整刷新），不得阻断游戏正常渲染。

## `crates/umeshu-display`（增量呈现与计算着色器）

- MUST `crates/umeshu-display/shaders/*_spv.h` 与 `crates/umeshu-display/src/shaders_spv.rs` 为生成产物，严禁手改；修改任意 `*.comp` 后必须通过 `python3 tools/compile_display_shaders.py` 重新编译并校验 SPIR-V（目标环境 `vulkan1.1`），再运行 `python3 tools/verify.py host`。
- MUST 首帧、输入尺寸变化、表面/交换链重建、视口变化或呈现失败导致缓存失效时，强制执行整帧刷新（`FullFrame`），不得复用过期参考帧或脏区。
- MUST 增量超分与后处理遵循滤镜感受野膨胀、分块对齐、自适应 tile-diff 直通与多槽位多区域脏区债务（每槽最多 `UMESHU_DISPLAY_MAX_DAMAGE_RECTS = 8` 个不相交矩形，`damage_regions.hpp`）不变量：局部更新结果与整帧计算在受影响区域内必须一致，叠加调试层不得破坏用于后续槽位拷贝的干净输出缓存；多槽位输出池在复用槽位前必须等待前次合成器释放栅栏。
- MUST 去抖动（`dedither.comp`）与复古显示风格（`display_style.comp`：`crt` / `lcd` / `warm_paper`）在 Vulkan 显示核心与 macOS Metal/CPU 合成器上保持语义与开关一致，切换任一效果时失效全部输出槽位。
- MUST macOS `VK_LAYER_UMESHU_display` 在传统模式（未设 `UMESHU_MACOS_PRESENT=host` 或 `UMESHU_HOST_SOCKET` 为空，或显式 `UMESHU_MACOS_PRESENT=wine`）下保持原 Cocoa `CAMetalLayer` + 可选 `VkDisplayCore` 行为不变，通过 `UMESHU_DISPLAY_CONFIG_FILE` 读取 `upscaler`、`dedup`、`damage_overlay`、`dedither`、`style`（重读上限每秒一次，不阻塞热路径）并在切换超分时返回 `VK_ERROR_OUT_OF_DATE_KHR`。
- MUST **macOS 宿主呈现共享发送器（`cpp/macos_frame_sender.hpp`）与 Vulkan 离屏交换链（`cpp/macos_host_present.hpp`）**：
  - `macos_frame_sender.hpp` 保持纯 C++17 头文件实现（无 Objective-C 依赖、不装信号处理器、无后台线程），供 `VK_LAYER_UMESHU_display`、`crates/umeshu-dxmt` 与 `upstream/dxmt` `winemetal` 复用；仅在 `UMESHU_MACOS_PRESENT=host` 且 `UMESHU_HOST_SOCKET` 非空时激活；通过 `UMESHU_ROLE_VULKAN_WSI | UMESHU_ROLE_FLAG_FRAME_RELEASE` 协商 `UMESHU_FEATURE_FRAME_RELEASE`，以 64 像素/256 字节行对齐、页对齐未链接共享内存槽位（`RGBA8888=1`）提交帧，并在 `munmap` 前触发 `buffer_cookie` 释放回调以确保 `MTLBuffer` / Vulkan 外部内存包装先释放；窗口映射经 `resolveMacosHostWindowId`（调用 `umeshu_macdrv_window_id`，含 macOS `_dyld_image_count` + `dlopen(RTLD_NOLOAD)` 查找 `winemac.so` 回退）。
  - `umeshu_vk_layer.cpp` + `macos_host_present.hpp` 在宿主模式下经 `umeshu_macdrv_vulkan_host_active` 与 `umeshu_macdrv_vulkan_surface_hwnd` 绑定 `(VkSurfaceKHR -> hwnd, root_hwnd)`，在层内创建虚拟离屏交换链（设备本地 `VkImage` + 主机可见回读缓冲），不调用下游 MoltenVK `CreateSwapchainKHR` / `AcquireNextImageKHR` / `QueuePresentKHR`（避免未挂载 `CAMetalLayer` 的 `nextDrawable` 超时），向宿主提交 1× 原生分辨率 RGBA8888（由 `UmeshuMacHost` 统一执行去重/超分/滤镜，避免双倍超分）；当 `window_id == 0`（隐藏/最小化）时安全跳过提交且不丢失交换链；最终交换链销毁时发送 `UMESHU_MSG_PRODUCER_SWITCH(GDI)` 释放主画布占用。
- MUST 修改 `crates/umeshu-display/include/umeshu_display.h` 或 C++ 核心后，确保 `crates/umeshu-display/cpp` 的 `host-test`、`host-test-rust` 与 Rust `c_abi` 测试同步通过。

## `crates/umeshu-gl`（Android OpenGL / Mesa Zink 桥接）

- MUST 遵循游戏进程内组件铁律（见 [protocol-and-inproc.md](protocol-and-inproc.md)）：不安装信号处理器、不引入带运行时的依赖（仅允许 `libc`）。
- MUST `umeshu_gl.h`、WGL 上下文状态机、像素格式转换与帧率控制逻辑保持桌面可测，且与 C ABI 测试同步。
- MUST 通过 `UMESHU_TARGET_FPS_FILE` 支持运行期动态帧率控制（`0` 不限帧或有效帧率区间），采用原生单调时钟节流，不依赖宿主回调阻塞渲染线程。

## macOS 的 WineMetalGL 驱动

**组件选择。** 宿主呈现时优先使用随包的 `winemetalgl/libwinemetalgl.dylib`。传统 Wine 窗口使用 Apple OpenGL。只有启动器可以指定内部变量 `UMESHU_WMGL_LIBRARY` 的绝对位置。MUST 在加载核心前禁用其崩溃处理器，并校验 ABI 和必需的导出符号。驱动初始化失败时报告 `graphics_failed`。

**客体地址。** MUST 保留 Wine 内置的 `opengl32` 和 WoW64 地址转换。通过 `wmgl_set_buffer_memory` 在首个上下文建立前注册由 Wine 管理的页分配函数。32 位客体使用客体窗口，64 位程序经 Wine 分配 FEX 可访问的页面。处理顶点及索引数组时按绑定状态区分客体指针和缓冲区偏移。每次变更后均需覆盖持久映射和解除映射。

**宿主呈现。** MUST 保留默认帧缓冲的客户区像素尺寸，由合成器执行缩放。WineMetalGL 在 `wmgl_surface_present_bytes` 中等待 Metal 完成 BGRA 输出，`umeshu_macdrv_publish_gl` 再将像素转换为 RGBA 并复制到带释放确认的共享内存槽。禁止向游戏暴露跨进程缓冲地址。分别验证前缓冲刷新、后缓冲交换和窗口尺寸变化。离屏 pbuffer 应仅供渲染使用。

**验收。** 在两种架构下执行[开发包测试](../../platforms/macos/README.md#opengl)，同时核实渲染器、像素、输入和进程退出。合成器启用 Metal 与游戏使用 WineMetalGL 是两项独立证据。

## `crates/umeshu-dxvk` 的 32 位 COM 代理与 ARM64 原生 DXVK

两端共用的 32 位 COM 代理约束适用于 DXVK 和 DXMT。新增窗口模式操作码前，须验证每个客体指针及其嵌套数据的完整范围。跨调用的资源映射须保存创建时的实例和代次，释放时只向对应实例传递修改。窗口句柄和 COM 对象编号保留原值。仅当两端都通过对应的映射和释放测试后，才可以声明支持该操作。

Rust 库仅提供 ABI 常量和校验测试。Makefile 负责构建覆盖 D3D8 / D3D9 / D3D10 / D3D10.1 / D3D11 / DXGI 与 Direct2D 互操作的 PE 代理与 Unix 后端。

- MUST `include/umeshu_dxvk_abi.h` 与 `include/umeshu_dxvk_d3d*_defs.h` 保持跨 32/64 位零隐式填充的固定宽度布局，并以 `_Static_assert` 与 `tests/test_abi_layout.c` 强制校验。
- MUST 严禁向 32 位 x86 侧暴露 64 位 C++ 原始指针；所有对象引用必须经过线程安全、带 generation 标记的句柄表（`unix/handle_table.hpp`）。
- MUST 超过 4 GiB 地址空间的映射数据通过 x86 bounce-buffer 桥接，不得截断高 32 位指针；高频视频/纹理镜像上传应采用非阻塞镜像路径避免 1080p 视频 bounce-cache 抖动，D3D9 平面 4:2:0 锁定布局、`AddDirtyRect` 转发与 OM/RS 状态跟踪（`ReadPixels` 回读）保持与 Windows 语义一致。
- MUST Wine builtin PE 桥接 DLL（`dxvk_native.dll` 等）必须带有 Wine builtin DOS stub 签名（`pe/stamp_wine_builtin.py`），不得跳过校验。
- MUST 新增或修改 COM 接口/操作码时，同步维护 `backend_mock.cpp` 与 `tests/` 下的端到端宿主测试，确保 `make -C crates/umeshu-dxvk host-test`（`verify.py host` 自动执行）全通过；`unix/unix_dispatch.cpp` 初始化或呈现失败时经 `umeshu_diagnostic_d3d.hpp` 上报结构化诊断。

## `crates/umeshu-dxmt` 的 macOS 原生 DXMT/Metal 绑定

与 `crates/umeshu-dxvk` 保持同等级 ABI v2 与 COM API 覆盖面（DXGI / D3D11 / D3D10 / D3D10.1 / D3D9 / D3D8 / Direct2D `GetDC` 互操作），为 macOS Apple Silicon 提供 32 位 x86 COM 代理 + Wine builtin PE 桥接（`dxmt_native.dll`）与 ARM64 原生 Mach-O 后端（`libwine_dxmt_native.dylib` / `dxmt_native.so`）。

- MUST `include/umeshu_dxmt_abi.h` 与 `include/umeshu_dxmt_d3d*_defs.h` 保持跨 32/64 位零隐式填充布局，严格对齐 `umeshu-dxvk` 操作码并在 D3D9/DXGI 完整支持 `GetDC`/`ReleaseDC`。
- MUST 严格遵守游戏进程内铁律：不安装信号处理器、不引入带运行时的依赖；严禁向 32 位客体暴露 64 位原生指针（所有对象引用经带 generation 句柄表隔离，超 4 GiB 映射经 bounce-buffer 桥接）。
**着色器编译。** 声明 `dxmt-airconv` 的运行包必须提供同一份 `libdxmt_airconv.dylib`。`winemetal.dylib` 与 `winemetal.so` 仅共享着色器编译器，均须保留 DXSO 和 SM50 接口。两个入口须分别管理显示、缓存、COM 对象和资源释放，私有 Objective-C 类名须在进程内保持唯一。验收须覆盖归档迁移、原有前缀升级和共享库缺失。旧运行包可继续使用内嵌编译器。

- MUST 正式桥接库仅使用原生 DXMT，初始化时检查 `winemetal`、`dxgi`、`d3d11`、`d3d10core`、`d3d9` 与 `d3d8` 六个动态库、关键函数和 `dxmt_umeshu_wsi_set_callbacks`。加载失败须上报结构化诊断。确定性 CPU 光栅器仅链接到宿主测试程序。
- MUST 在 Android Vulkan 和 macOS DXMT 宿主呈现中复用 `frame_pacer.hpp`。仅在生产端支持热更新时声明 `supports_live_fps`。共享帧槽的等待应遵守超时，并在断开连接时唤醒。Metal 命令完成回调仅负责提交和释放资源。
- MUST 让返回给游戏的 D3D11 映射地址遵守 Windows 页权限。ARM64EC 图形模块的回归检查须包含 `RtlIsEcCode` 与客体实际访问映射资源的证据。
- MUST 检查主程序对应的 DXMT 架构和完整组件集合。x86 优先使用原生桥接组件，x64 优先使用 ARM64EC PE。Wine ARM64 在 `aarch64-windows` 中搜索 ARM64EC 与 x64 的 builtin 模块。
- MUST **macOS 宿主呈现与传统回退**：当 `UMESHU_MACOS_PRESENT=host` 且 `UMESHU_HOST_SOCKET` 非空时，`backend_dxmt.cpp` 与 `upstream/dxmt/src/winemetal/unix/umeshu_host_present.{h,cpp}` 必须使用离屏宿主 Metal 层并通过 GPU 拷贝/通道重排写入共享 no-copy `MTLBuffer` 再经 `MacosFrameSender` 提交至 `UmeshuMacHost`（严禁创建真实 Cocoa `NSWindow`/`NSView`/`CAMetalLayer` 或在 `dispatch_get_main_queue` 上阻塞）；未启用宿主模式（或 `UMESHU_MACOS_PRESENT=wine`）时保持传统 `winemac.drv` 呈现。
- MUST 与 Wine 12 `winemac.drv` 对接时仅经版本化窄接口 `umeshu_macdrv_metal_v1`（`get_client_size` / `resize_surface` 均约定成功返回 `0`、失败返回非 `0`，支持 macOS `_dyld_image_count` 查找 `winemac.so` 回退）与 `umeshu_macdrv_window_id`，严禁直接按私有偏移解引用 `macdrv_win_data`。
- MUST 修改接口或后端后同步确保 `make -C crates/umeshu-dxmt host-test`（含 `test_host_present_e2e`）、`make -C crates/umeshu-dxmt unix-dylib`（macOS）与 `python3 tools/eval_dxmt_parity.py`（`verify.py host` 自动执行）全部通过。正式构建另需 `make -C crates/umeshu-dxmt native-test` 验证实际 Unix 模块。具备 Metal 设备时使用 `make -C crates/umeshu-dxmt gpu-test` 核验 D3D8 固定功能绘制、D3D9 像素着色器、D3D10 与 D3D11 共用的 DXBC 着色器及 D3D11 窗口变化时的画面。

## `vk_loader`（Android 进程内 Vulkan 加载器）

- MUST `platforms/android/umeshu/src/main/cpp/vk_loader/umeshu_vk_loader.cpp` 严格遵守进程内铁律：不安装信号处理器、不依赖 ART/JavaVM、不引入重型运行时。
- MUST 负责按能力加载 Mesa Turnip（`libvulkan_freedreno.so`）或系统 Vulkan 驱动，正确路由 Vulkan WSI、为可变格式交换链图像附加 `VK_IMAGE_CREATE_EXTENDED_USAGE_BIT`，维护线性 `AHardwareBuffer` 交换链与 `UMESHU_TARGET_FPS_FILE` 原生 `clock_nanosleep` 帧率控制，不得破坏或泄漏同步栅栏（`SYNC_FD`）传递与节流语义。
