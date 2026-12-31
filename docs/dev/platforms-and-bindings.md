# 平台宿主、应用与绑定层规范

> 最后更新：2026-12-31 16:24 +08:00
> 覆盖范围：`platforms/android/`、`platforms/macos/`、`apps/`、`bindings/`。
> 本文件只约束平台边界、进程隔离、分发契约与绑定同步规则，文件落点见 [anchors.md](anchors.md)。

## 跨平台共同约束

- MUST 平台执行器保持“瘦壳”定位：只负责资产解压、进程拉起、窗口/合成、输入采集与生命周期/钩子编排；规划、识别、注册表与共享几何逻辑必须下沉到 Rust 核心（见 [core-and-host.md](core-and-host.md)）。
- MUST 对于非通用的平台专属逻辑，改动 Android 或 macOS 任一端时必须核查另一端并同步修复，避免双端行为漂移；确因平台差异不适用的须在交付中说明。
- MUST 同时维护两种集成模式并保持语义一致：**嵌入模式**（宿主窗口内嵌视图）与**独立插件模式**（独立进程/应用管理游戏窗口）。
- MUST 所有用户/管理器传入的覆盖项与热更新参数在落地前经过统一模型与校验；不得在平台层绕过 `umeshu-launch` 拼装临时环境变量或直接改写 `gameDir`。
- MUST 窗口附着/重建/退后台使用递增 generation 或 epoch 机制隔离旧帧与旧代输入；Surface 或窗口销毁时必须协调释放，并在切后台或会话结束时自动释放处于按住状态的按键与快进键。
- MUST **跨平台结构化诊断消费与自动化契约对齐**：Android 与 macOS 宿主均须复用 `umeshu-host` 结构化诊断收集/归类并向上游管理器与语言绑定透传 v1 `diagnostics` 负载（保持既有字段与构造签名向后兼容）；双端自动化宿主（macOS `umeshu-player --automation DIR` 与 Android 仅 Debug 构建的 `io.umeshu.mobile/.AutomationActivity`）遵循同一套原子 `request.json` / `response.json`、`frame.png`、`events.ndjson`、`inputs.ndjson`、`result.json` 文件协议（详细命令与场景编排见 `tools/scenarios/README.md` 与平台 `README.md`）。

## Android 平台（`platforms/android/umeshu/`、`apps/`）

- **目标与能力探测（MUST）**：面向 Android 13（API 33+）ARM64 骁龙与 Adreno 设备（支持 4 KiB / 16 KiB 内核页大小）；后端选择必须依据运行时探测到的实际能力（SoC、GPU、API 级别、`/dev/kgsl-3d0`、系统 Vulkan/Turnip），MUST NOT 写死机型白名单。
- **进程与目录边界（MUST）**：
  - 每个游戏会话运行独立原生进程与私有 `wineserver`，与 ART 进程隔离；
  - `platforms/android/umeshu/src/main/cpp/` 严格按进程边界划分为 `host/`、`vk_loader/`、`probe/`，不得混编跨进程依赖；
  - 游戏进程不持有 JavaVM，与宿主通过 `UMESHU_HOST_SOCKET` 与协议 v2 通信。
- **单包分发与执行约束（MUST）**：
  - 受 Android 可写目录执行限制，全部原生可执行与共享库统一打入 `jni/arm64-v8a/`（要求消费方 `extractNativeLibs="true"` 与 `useLegacyPackaging = true`），内置运行时归档 `assets/runtime/umeshu-runtime-bundle.zip.zst` 对 `.zst` 设置 `noCompress`；
  - 运行时归档解压必须校验版本戳与 SHA-256 后原子切换目录，并保留按单组件覆盖安装的能力。
- **单 View、呈现与输入约束（MUST）**：Android 侧约束单 `UmeshuSurfaceView` 承载游戏画面，通过统一 `ASurfaceControl` 缩放层级（含 `Fill` 模式裁剪）提交帧；`UmeshuSurfaceView` 须跟踪按住状态的硬件键并在失焦/退后台时自动释放；`UmeshuHooks` 仅运行在宿主/管理器进程中，不得进入游戏进程。`wineandroid.drv/umeshu_bridge.c` 保留不相交 GDI 脏区矩形、将可见顶层客户区约束在虚拟桌面内并避免失焦输入死锁与弹窗误判。
- **结构化诊断消费（MUST）**：`GameSession` 通过 `DiagnosticCollector.kt` 经 `UmeshuHostBridge.nativeDiagnosticsOpen` / `nativeDiagnosticsRead` 绑定会话私有 `UMESHU_DIAGNOSTIC_SOCKET` 并注入 Wine 与 `wineserver`；向嵌入方提供主线程回调 `UmeshuDiagnosticListener`、运行期快照接口 `DiagnosticSource.diagnosticSnapshot()`、`UmeshuSessions.activeDiagnostics(sessionId)` 以及向后兼容扩展的 `SessionDiagnostics`（`events` / `primaryId` / `primary`，保留 `missingRuntimeDlls` / `presenterDiagnostic`）；向独立插件消费方在 `UmeshuPluginContract` 错误信封（`error.diagnostics`）、`PluginSessionRegistry.activeSessionJson()` 与会话报告中附带结构化 `diagnostics`。
- **AIDL 契约（MUST）**：修改 `ISurfaceDelivery.aidl`、`IUmeshuBackendService.aidl` 或 `IUmeshuBackendCallback.aidl` 时，须同步评估 `apps/plugin-android/` 与外部管理器的向后兼容性；涉及破坏性变更时先与用户确认。
- **示例与插件应用边界（MUST）**：`apps/mobile/` 服务真机探针与验收、`apps/plugin-android/` 服务独立 AIDL 插件分发；通用运行时逻辑不得滞留在 `apps/` 中，应上提至 `platforms/android/umeshu/`。`apps/mobile/` 的自动化宿主 `AutomationActivity` 与 `automation/` 仅允许位于 `src/debug/` 且在 `onCreate` 校验 `FLAG_DEBUGGABLE`，Release APK 严禁编译、注册或包含任何自动化类；隔离目录位于 `run-as io.umeshu.mobile` 下的 `files/automation/<run_id>`（拒绝符号链接、`..`、绝对路径与敏感环境变量覆盖）。

## macOS 平台（`platforms/macos/umeshu/`）

- **自包含运行时与签名授权限制（MUST）**：面向 Apple Silicon ARM64（macOS 14+），只使用 Umeshu 自打包的原生 ARM64 Wine + FEX + DXMT / MoltenVK + `umeshu-display`；MUST NOT 依赖本机预装 Wine 或回退到 Rosetta。
  - **无真实 Wine 授权限制**：Apple Silicon 上 Wine 12 ARM64 映射 Windows `KUSER_SHARED_DATA`（`0x7FFE0000`）需要 Apple 受限授权 `com.apple.developer.cross-architecture-support`（`upstream/wine/loader/wine_arm64_entitlements.plist`，仅在 `tools/build_macos.py` 使用正式 `CODESIGN_IDENTITY` + `PROVISIONING_PROFILE` 时与 JIT 授权合并签名）。无该正式授权的本地 ad-hoc（`CODESIGN_IDENTITY="-"`）构建无法启动真实 Wine 客体，进程会在初始化阶段发出 `UMESHU_DIAG_GUEST_ADDRESS_SPACE_UNAVAILABLE`（`guest_address_space_unavailable`，NTSTATUS `0xC0000017`）；同时 ad-hoc 构建严禁开启 Hardened Runtime（`--options runtime`），避免 dyld 因 Team ID 不一致拒绝加载 `ntdll.so`（由 `verify_wine_codesign` 检查）。无正式授权环境下不得宣称真实 Wine 端到端通过，可独立验证原生跨进程传输（`tests/macos-host/run.py`）、合成器、Vulkan 层、DXMT 宿主呈现与模拟器场景。
- **宿主呈现模式与传统回退（MUST）**：
  - `UMESHU_MACOS_PRESENT=host` 且 `UMESHU_HOST_SOCKET` 非空时启用 macOS 宿主呈现：`upstream/wine/dlls/winemac.drv/umeshu_host.c` 复用与 `wineandroid.drv` 共享的 `umeshu_bridge.h` 处理 GDI/输入/窗口路由并导出 `umeshu_macdrv_window_id` 与 Vulkan 表面查询符号，DXMT/Metal 与 `VK_LAYER_UMESHU_display` 经离屏通路与 `UMESHU_FEATURE_FRAME_RELEASE` 逐帧释放确认向 `UmeshuMacHost` 提交画面；
  - 传入 `--presentation wine`（或设 `UMESHU_MACOS_PRESENT=wine` / 未设 `UMESHU_HOST_SOCKET`）时完整回退至传统 Wine 自管 macOS 窗口，不得遗留半开启的宿主钩子。
- **C ABI 与内存/线程约束（MUST）**：
  - `include/umeshu_macos.h` 为嵌入模式稳定 C ABI 契约；增量提供 `umeshu_macos_host_get_generation`、按需零常驻开销的合成帧捕获（`umeshu_macos_host_capture_rgba`、`umeshu_macos_host_capture_png`，含可见弹窗，无帧返回 `-ENOENT`）与可选人工输入观测回调（`umeshu_macos_host_set_input_callback`）；
  - 宿主对象在生产者停止前保持存活，`umeshu_macos_host_free` 必须在主线程调用；
  - `UmeshuRuntime.framework`、`libumeshu_host.dylib`、`libumeshu_display.dylib` 作为一组分发，保留框架符号链接与 `@executable_path/../Frameworks` runpath 约定。
- **合成器与输入契约（MUST）**：复用 `umeshu-host` 视口计算与 `umeshu-display` 差分规划，在 Metal 与 CPU 两条路径保持自适应 tile-diff、去抖动（`dedither`）与复古显示风格（`crt`/`lcd`/`warm_paper`）一致，正确呈现弹出窗口、向启用 `UMESHU_ROLE_FLAG_FRAME_RELEASE` 的生产者回发 `SurfaceAck(FRAME_PRESENTED)` 并提供跨线程同步的 `umeshu_macos_host_release_held_inputs`；在无 `IOSurface` 服务的受限环境下保持 CPU 回退路径可用，确保 `make -C platforms/macos/umeshu host-test` 可在 CI 无头环境稳定通过。
- **播放器、自动化与退出收敛（MUST）**：`UmeshuPlayer.app` 默认以 `--presentation host` 启动，支持 `--presentation wine` 回退、`--automation DIR`（可选读取 `DIR/settings.json`，限于 1 MiB 常规文件，命令行对显式参数优先，非法配置在启动前向 `result.json` 上报 `host.settings.invalid`）、`--headless`（无 Aqua GUI 会话自动回退无头）、`--record-inputs PATH` 与 `--arg` / `--extra-arg`；通过 `umeshu-backend launch ... --diagnostic-events` 消费实时 NDJSON 与早退 stderr `error.diagnostics`；退出时请求后端停止并等待 Wine 清理完成，运行时显示设置仅通过会话级 `UMESHU_DISPLAY_CONFIG_FILE`（`umeshu_macos_write_display_config_ex`）传递。

## 外部框架绑定（`bindings/`）

- MUST `bindings/flutter/umeshu/`、`bindings/mygo/umeshu/`、`bindings/react-native/umeshu/` 仅做薄绑定层，映射平台宿主提供的公开契约（AAR / Framework / `umeshu-backend`），不得在绑定层复制业务规划或 Wine 逻辑。
- MUST 上游 `GameSettings`、`LaunchOverrides`、`LiveSettingsPatch`、生命周期事件或结构化 `diagnostics`（Flutter `UmeshuSessionResult`/`UmeshuLifecycleEvent`、MyGo `Error`/`SessionResult`/`SessionEvent` 及 `@umeshu/mygo`、React Native `UmeshuSessionResult`/`UmeshuLifecycleEvent`）变更时，同步核对所有受影响的绑定层类型定义、单元测试与代码生成产物（如 Flutter Pigeon）。
- MUST 不支持的平台（如 Flutter / React Native 绑定的 iOS 端）显式返回 `unsupported`，不得静默吞错或崩溃。
