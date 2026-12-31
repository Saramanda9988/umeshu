# 图形、显示与增量超分规范

> 最后更新：2026-12-31 14:15 +08:00
> 覆盖范围：`crates/umeshu-display`、`crates/umeshu-gl`、`crates/umeshu-dxvk/`、`crates/umeshu-dxmt/`、`platforms/android/umeshu/src/main/cpp/vk_loader/`。
> 本文件只约束架构边界、同步不变量与校验规则，文件落点见 [anchors.md](anchors.md)。

## 职责边界与共享核心

- MUST 与平台无关的 8×8 分块变化跟踪、多槽位输出池调度（`OutputPoolDamageTracker`）、GLSL 计算着色器与 Vulkan 1.1 Compute 核心（`VkDisplayCore`）统一收敛在 `crates/umeshu-display/`。
- MUST 平台 WSI 层保持轻量适配定位：Android 侧 `HostVulkanPresenter` 仅处理 `AHardwareBuffer` 导入、`SYNC_FD` 同步与 `ASurfaceControl` 提交；macOS 侧 `VK_LAYER_UMESHU_display` 仅拦截交换链呈现、读取 `UMESHU_DISPLAY_CONFIG_FILE` 与衔接 MoltenVK。不得在任一平台复制差分/超分规划逻辑。
- MUST 呈现层或超分初始化/导入失败时具备安全回退语义（保留原始画面提交或完整刷新），不得阻断游戏正常渲染。

## `crates/umeshu-display`（增量呈现与计算着色器）

- MUST `crates/umeshu-display/shaders/*_spv.h` 与 `crates/umeshu-display/src/shaders_spv.rs` 为生成产物，严禁手改；修改任意 `*.comp` 后必须通过 `python3 tools/compile_display_shaders.py` 重新编译并校验 SPIR-V（目标环境 `vulkan1.1`），再运行 `python3 tools/verify.py host`。
- MUST 首帧、输入尺寸变化、表面/交换链重建、视口变化或呈现失败导致缓存失效时，强制执行整帧刷新（`FullFrame`），不得复用过期参考帧或脏区。
- MUST 增量超分与后处理遵循滤镜感受野膨胀、分块对齐、自适应 tile-diff 直通与多槽位多区域脏区债务（每槽最多 `UMESHU_DISPLAY_MAX_DAMAGE_RECTS = 8` 个不相交矩形，`damage_regions.hpp`）不变量：局部更新结果与整帧计算在受影响区域内必须一致，叠加调试层不得破坏用于后续槽位拷贝的干净输出缓存；多槽位输出池在复用槽位前必须等待前次合成器释放栅栏。
- MUST 去抖动（`dedither.comp`）与复古显示风格（`display_style.comp`：`crt` / `lcd` / `warm_paper`）在 Vulkan 显示核心与 macOS Metal/CPU 合成器上保持语义与开关一致，切换任一效果时失效全部输出槽位。
- MUST macOS `VK_LAYER_UMESHU_display` 通过 `UMESHU_DISPLAY_CONFIG_FILE` 读取 `upscaler`、`dedup`、`damage_overlay`、`dedither`、`style`（重读频率上限每秒一次，不在热路径做阻塞 IO），在运行时切换超分开关时通过 `VK_ERROR_OUT_OF_DATE_KHR` 通知调用方重建交换链。
- MUST 修改 `crates/umeshu-display/include/umeshu_display.h` 或 C++ 核心后，确保 `crates/umeshu-display/cpp` 的 `host-test` 与 Rust `c_abi` 测试同步通过。

## `crates/umeshu-gl`（Android OpenGL / Mesa Zink 桥接）

- MUST 遵循游戏进程内组件铁律（见 [protocol-and-inproc.md](protocol-and-inproc.md)）：不安装信号处理器、不引入带运行时的依赖（仅允许 `libc`）。
- MUST `umeshu_gl.h`、WGL 上下文状态机、像素格式转换与帧率控制逻辑保持桌面可测，且与 C ABI 测试同步。
- MUST 通过 `UMESHU_TARGET_FPS_FILE` 支持运行期动态帧率控制（`0` 不限帧或有效帧率区间），采用原生单调时钟节流，不依赖宿主回调阻塞渲染线程。

## `crates/umeshu-dxvk` 的 32 位 COM 代理与 ARM64 原生 DXVK

Rust 库仅提供 ABI 常量和校验测试。Makefile 负责构建覆盖 D3D8 / D3D9 / D3D10 / D3D10.1 / D3D11 / DXGI 与 Direct2D 互操作的 PE 代理与 Unix 后端。

- MUST `include/umeshu_dxvk_abi.h` 与 `include/umeshu_dxvk_d3d*_defs.h` 保持跨 32/64 位零隐式填充的固定宽度布局，并以 `_Static_assert` 与 `tests/test_abi_layout.c` 强制校验。
- MUST 严禁向 32 位 x86 侧暴露 64 位 C++ 原始指针；所有对象引用必须经过线程安全、带 generation 标记的句柄表（`unix/handle_table.hpp`）。
- MUST 超过 4 GiB 地址空间的映射数据通过 x86 bounce-buffer 桥接，不得截断高 32 位指针；高频视频/纹理镜像上传应采用非阻塞镜像路径避免 1080p 视频 bounce-cache 抖动，D3D9 平面 4:2:0 锁定布局、`AddDirtyRect` 转发与 OM/RS 状态跟踪（`ReadPixels` 回读）保持与 Windows 语义一致。
- MUST Wine builtin PE 桥接 DLL（`dxvk_native.dll` 等）必须带有 Wine builtin DOS stub 签名（`pe/stamp_wine_builtin.py`），不得跳过校验。
- MUST 新增或修改 COM 接口/操作码时，同步维护 `backend_mock.cpp` 与 `tests/` 下的端到端宿主测试，确保 `make -C crates/umeshu-dxvk host-test`（`verify.py host` 自动执行）全通过。

## `crates/umeshu-dxmt` 的 macOS 原生 DXMT/Metal 绑定

与 `crates/umeshu-dxvk` 保持同等级 ABI v2 与 COM API 覆盖面（DXGI / D3D11 / D3D10 / D3D10.1 / D3D9 / D3D8 / Direct2D `GetDC` 互操作），为 macOS Apple Silicon 提供 32 位 x86 COM 代理 + Wine builtin PE 桥接（`dxmt_native.dll`）与 ARM64 原生 Mach-O 后端（`libwine_dxmt_native.dylib` / `dxmt_native.so`）。

- MUST `include/umeshu_dxmt_abi.h` 与 `include/umeshu_dxmt_d3d*_defs.h` 保持跨 32/64 位零隐式填充布局，严格对齐 `umeshu-dxvk` 操作码并在 D3D9/DXGI 完整支持 `GetDC`/`ReleaseDC`。
- MUST 严格遵守游戏进程内铁律：不安装信号处理器、不引入带运行时的依赖；严禁向 32 位客体暴露 64 位原生指针（所有对象引用经带 generation 句柄表隔离，超 4 GiB 映射经 bounce-buffer 桥接）。
- MUST `unix/unix_dispatch.cpp` 通过统一的 `NativeBackend::dispatch` 分派三后端（`DXMT_NATIVE` 对接 `upstream/dxmt` 原生 ARM64 动态库与 `dxmt_umeshu_wsi_set_callbacks`、`METAL_DIRECT` 提供 Apple Silicon 真实 Metal 硬件执行与校验、`MOCK` 提供跨平台像素一致的确定性软光栅基线）。
- MUST 与 Wine 12 `winemac.drv` 对接时仅经版本化窄接口 `umeshu_macdrv_metal_v1`（`get_client_size` / `resize_surface` 均约定成功返回 `0`、失败返回非 `0`），严禁直接按私有偏移解引用 `macdrv_win_data`。
- MUST 修改接口或后端后同步确保 `make -C crates/umeshu-dxmt host-test`、`make -C crates/umeshu-dxmt unix-dylib`（macOS）与 `python3 tools/eval_dxmt_parity.py`（`verify.py host` 自动执行）全部通过。

## `vk_loader`（Android 进程内 Vulkan 加载器）

- MUST `platforms/android/umeshu/src/main/cpp/vk_loader/umeshu_vk_loader.cpp` 严格遵守进程内铁律：不安装信号处理器、不依赖 ART/JavaVM、不引入重型运行时。
- MUST 负责按能力加载 Mesa Turnip（`libvulkan_freedreno.so`）或系统 Vulkan 驱动，正确路由 Vulkan WSI、为可变格式交换链图像附加 `VK_IMAGE_CREATE_EXTENDED_USAGE_BIT`，维护线性 `AHardwareBuffer` 交换链与 `UMESHU_TARGET_FPS_FILE` 原生 `clock_nanosleep` 帧率控制，不得破坏或泄漏同步栅栏（`SYNC_FD`）传递与节流语义。
