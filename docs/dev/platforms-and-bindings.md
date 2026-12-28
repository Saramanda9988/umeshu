# 平台宿主、应用与绑定层规范

> 最后更新：2026-12-29 01:56 +08:00
> 覆盖范围：`platforms/android/`、`platforms/macos/`、`apps/`、`bindings/`。
> 本文件只约束平台边界、进程隔离、分发契约与绑定同步规则，文件落点见 [anchors.md](anchors.md)。

## 跨平台共同约束

- MUST 平台执行器保持“瘦壳”定位：只负责资产解压、进程拉起、窗口/合成、输入采集与生命周期/钩子编排；规划、识别、注册表与共享几何逻辑必须下沉到 Rust 核心（见 [core-and-host.md](core-and-host.md)）。
- MUST 对于非通用的平台专属逻辑，改动 Android 或 macOS 任一端时必须核查另一端并同步修复，避免双端行为漂移；确因平台差异不适用的须在交付中说明。
- MUST 同时维护两种集成模式并保持语义一致：**嵌入模式**（宿主窗口内嵌视图）与**独立插件模式**（独立进程/应用管理游戏窗口）。
- MUST 所有用户/管理器传入的覆盖项与热更新参数在落地前经过统一模型与校验；不得在平台层绕过 `umeshu-launch` 拼装临时环境变量或直接改写 `gameDir`。
- MUST 窗口附着/重建/退后台使用递增 generation 或 epoch 机制隔离旧帧与旧代输入；Surface 或窗口销毁时必须协调释放，并在切后台或会话结束时自动释放处于按住状态的按键与快进键。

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
- **AIDL 契约（MUST）**：修改 `ISurfaceDelivery.aidl`、`IUmeshuBackendService.aidl` 或 `IUmeshuBackendCallback.aidl` 时，须同步评估 `apps/plugin-android/` 与外部管理器的向后兼容性；涉及破坏性变更时先与用户确认。
- **示例与插件应用边界**：`apps/mobile/` 服务真机探针与验收、`apps/plugin-android/` 服务独立 AIDL 插件分发；通用运行时逻辑不得滞留在 `apps/` 中，应上提至 `platforms/android/umeshu/`。

## macOS 平台（`platforms/macos/umeshu/`）

- **自包含运行时（MUST）**：面向 Apple Silicon ARM64（macOS 14+），只使用 Umeshu 自打包的原生 ARM64 Wine + FEX + MoltenVK + `umeshu-display`；MUST NOT 依赖本机预装 Wine 或回退到 Rosetta。
- **C ABI 与内存/线程约束（MUST）**：
  - `include/umeshu_macos.h` 为嵌入模式稳定 C ABI 契约；
  - 宿主对象在生产者停止前保持存活，`umeshu_macos_host_free` 必须在主线程调用；
  - `UmeshuRuntime.framework`、`libumeshu_host.dylib`、`libumeshu_display.dylib` 作为一组分发，保留框架符号链接与 `@executable_path/../Frameworks` runpath 约定。
- **合成器与输入契约（MUST）**：复用 `umeshu-host` 视口计算与 `umeshu-display` 差分规划，在 Metal 与 CPU 两条路径保持自适应 tile-diff、去抖动（`dedither`）与复古显示风格（`crt`/`lcd`/`warm_paper`）一致，正确呈现弹出窗口并提供跨线程同步的 `umeshu_macos_host_release_held_inputs`；在无 `IOSurface` 服务的受限环境下保持 CPU 回退路径可用，确保 `make -C platforms/macos/umeshu host-test` 可在 CI 无头环境稳定通过。
- **播放器与退出收敛（MUST）**：`UmeshuPlayer.app` 支持独立启动与管理器拉起，提供菜单栏与悬浮显示/效果控制；退出时必须请求后端停止并等待 Wine 清理完成，运行时显示设置仅通过会话级 `UMESHU_DISPLAY_CONFIG_FILE`（`umeshu_macos_write_display_config_ex`）传递给 `VK_LAYER_UMESHU_display`。

## 外部框架绑定（`bindings/`）

- MUST `bindings/flutter/umeshu/`、`bindings/mygo/umeshu/`、`bindings/react-native/umeshu/` 仅做薄绑定层，映射平台宿主提供的公开契约（AAR / Framework / `umeshu-backend`），不得在绑定层复制业务规划或 Wine 逻辑。
- MUST 上游 `GameSettings`、`LaunchOverrides`、`LiveSettingsPatch` 或生命周期事件结构变更时，同步核对所有受影响的绑定层类型定义与代码生成产物（如 Flutter Pigeon）。
- MUST 不支持的平台（如 Flutter 绑定的 iOS 端）显式返回 `unsupported`，不得静默吞错或崩溃。
