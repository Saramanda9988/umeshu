# 规划、宿主与桌面后端规范

> 最后更新：2026-12-31 16:20 +08:00
> 覆盖范围：`crates/umeshu-profile`、`crates/umeshu-font`、`crates/umeshu-launch`、`crates/umeshu-host`、`crates/umeshu-cli`。
> 本文件只约束模块边界与不变量，文件落点见 [anchors.md](anchors.md)。

## 分层与依赖方向

- MUST 保持单向依赖：`umeshu-profile` → `umeshu-font` → `umeshu-launch` → `umeshu-host` → `umeshu-cli`；不得反向引用或跨层绕过职责。
- MUST `umeshu-profile`、`umeshu-font` 与 `umeshu-launch` 保持纯数据与平台无关逻辑，可在桌面宿主（macOS / Linux）无设备直接完成全部单元测试。
- MUST 所有游戏识别启发式、图形通路决策、引擎/补丁规则、字体解析/别名映射与区域映射收敛在 `umeshu-profile`、`umeshu-font` 与 `umeshu-launch` 中；MUST NOT 将引擎特判、SFNT/TTC 解析或图形分支散落到 Android Kotlin 壳、macOS ObjC++ 或 `umeshu-cli` 执行器中。
- MUST 绝不向用户游戏目录 `gameDir` 写回任何生成配置（如 `ddraw.ini`、`dxvk.conf`）、暂存 DLL 或临时文件；所有运行时写入仅允许落在隔离的 prefix 或宿主受管目录内。

## `umeshu-profile`（游戏识别与用户设置）

- MUST `GameFacts` 保持只读事实语义，仅表达扫描出的客观信息与建议值；不得在 `GameFacts` 中混入宿主运行时路径或平台会话状态。
- MUST `GameFacts` 与 `GameSettings` 均携带并校验 `schema_version`；破坏性字段变更须递增版本号并在 `migrate.rs` 中提供从旧版配置的迁移路径，保持既有用户配置可加载。
- MUST `umeshu-profile` 不直接拉起子进程、不修改文件系统、不依赖 Android/macOS 平台 API。

## `umeshu-font`（字体解析、别名目录、TTC 合成与注册表规划）

- MUST 全仓 OpenType/TrueType/TTC `name` 表解析、Windows/Unity/视觉小说硬编码字体别名目录、轻量虚拟别名 `.ttc` 合成与缓存、Wine 字体注册表规划仅在 `umeshu-font` 中维护唯一真源。
- MUST `umeshu-font` 规划字体替换时将 `FontSubstitutes` 同步镜像至 `HKCU\Software\Wine\Fonts\Replacements`，保证 GDI 与 DirectWrite 字体替换行为一致。
- MUST `umeshu-font` 保持纯 Rust、不引入额外外部运行时依赖、不进入游戏进程；共享缓存 `.ttc` 须落在 `prefixes/` 之外（`<umeshu_root>/font-cache/`）或独立 prefix 私有子目录中，避免污染 `PrefixStore` 清点。

## `umeshu-launch`（启动规划、覆盖与 Schema）

- MUST 规划函数为确定性纯映射：`GameFacts` + `GameSettings` + `DeviceCaps` → `LaunchPlan`；相同输入必须产出一致且无运行时条件分支的落地计划。
- MUST 平台与架构专属参数（如 FEX 内存序、Turnip 参数、MoltenVK 选项）仅在对应平台与架构的 `DeviceCaps` 下生效，不得泄漏到无关平台；Android DXVK 默认放开 Turnip GMEM/UBWC（按需为 Adreno 740 注入 `TP_UBWC_FLAG_HINT`），仅 OpenGL/Zink 默认保留 `TU_DEBUG=sysmem,noubwc`。
- MUST DXVK 规划按目标架构探测并暂存核心 DLL（`d3d9`/`d3d11`/`dxgi`）及可选 DLL（`d3d8`/`d3d10`/`d3d10_1`/`d3d10core`），保持可选 x86 原生覆盖项可安全回退，不得因缺少可选 DLL 阻断启动。
- MUST 新增或修改可配置项时，同步检查四处闭环：`GameSettings`（`umeshu-profile`）、`SettingsSchema`（`schema.rs`）、规划与合并逻辑（`lib.rs` / `overrides.rs`）、计划校验器（`validate.rs`）。
- MUST 任何经宿主钩子（如 `beforeLaunch`）或声明式 `LaunchOverrides` 修改后的 `LaunchPlan`，在执行前都必须通过 `apply_overrides` 与 `validate_plan` 校验；不得绕过校验直接执行未验证的计划。

## `umeshu-host`（宿主存储、注册表、几何、诊断与 C ABI）

- MUST `umeshu-host` 承接跨平台共享的宿主侧逻辑：`PrefixStore`（清点、文件锁、重置/删除、存档发现）、离线 Wine v2 注册表修补（`wine_registry.rs`）、prefix 模板克隆/目录补齐（含 `AppData/Local/Temp`）/文件暂存/实时控制文件（`prefix_ops.rs`）、共享模块符号链接（`prefix_links.rs`）、受管光盘镜像挂载与陈旧挂载清理（`disc_image.rs`）、`gm.dls` 准备（`gm_dls.rs`）、视口/触控几何（`geometry.rs`）以及结构化诊断接收与归类（`diagnostic_wire.rs`、`diagnostics.rs`）；不得在 Android Kotlin 与 `umeshu-cli` 中各写一套重复逻辑。
- MUST **结构化诊断归类与边界不变量**：
  - `DiagnosticReceiver` 在短临时/缓存目录下创建 `0o700` 私有目录并绑定 `UnixDatagram`，独立于图形流与 `WINEDEBUG` 采集记录（有界 128 条，满载时保留高优先级致命根因，`finish()` 排空待收数据报，释放时清理套接字与目录）；
  - `diagnostics::summarize` 产出统一 v1 结构（`schema_version: 1`、`coverage`、`primary_id`、`dropped_count`、`events`、`guest_failure`、`producer_seen`），IPC 快照受 64 KiB / 128 条上限保护（始终保留主因与未知扩展字段）；
  - 客体观测仅作证据：已恢复回退（`recovered: true`）、已捕获异常、系统引导进程（`system_process: true`）及用户主动停止（`stopped: true`）绝不得单独把会话判为失败；`loader_init_failed` 仅关联同进程此前发生的 `dll_not_found` / `dll_load_failed`；Windows 原始 32 位退出码与 Unix 进程退出/信号状态必须分开记录；
  - `diagnostics::failure` / `early_failure` 严禁泄漏环境变量值、命令行参数或绝对路径。
- MUST 建立指向共享 `WINE_DLL_DIR` 的 prefix 符号链接时，前提是目标 `wineserver` 具备写时拷贝保护标记；缺失该标记时不得建立共享符号链接，避免写入污染共享运行时。
- MUST 离线注册表修补仅在无活跃 `wineserver` 占用该 prefix 时执行，且保持写操作原子与编码正确。
- MUST 导出给 Android JNI 与 macOS 宿主的 C ABI 与 `crates/umeshu-host/include/umeshu_host.h` 保持严格同步；任何结构体布局、枚举值或所有权/释放约定变更必须同步更新头文件与 ABI 测试。新增 `umeshu_host_diagnostics_open` / `umeshu_host_diagnostics_read` 以整数令牌句柄跨 FFI 传递（绝不解引用调用方传入地址），`finish=1` 即使在取消路径也须调用一次以释放资源，句柄 `0` 仅归类宿主事件；规划/覆盖失败响应保留 `error` 并附带结构化 `diagnostics`。
- MUST 跨越 `extern "C"` 边界时妥善处理空指针、无效 UTF-8 与错误返回，禁止未捕获 panic 跨越 FFI 边界。

## `umeshu-cli`（`umeshu-backend` 桌面后端）

- MUST `umeshu-cli` 仅做 macOS/桌面运行时探测、prefix 落地、进程监管与 JSON CLI / NDJSON `serve` 协议适配，复用 `umeshu-profile`、`umeshu-launch` 与 `umeshu-host`。
- MUST 运行时探测严格遵守自包含原则：优先使用显式参数与 `UMESHU_RUNTIME_DIR` 指向的 Umeshu 随包运行时，不得静默回退到系统预装 Wine 或 Rosetta。
- MUST NDJSON `serve` 与 `launch` 协议输出保持每行合法单条 JSON，日志不得污染 stdout 协议流。`launch` 启动前清除继承的 `UMESHU_DIAGNOSTIC_SOCKET` 并绑定私有 `DiagnosticReceiver` 注入 Wine 与私有 `wineserver`；终态 `exited` 事件与 `session-report.json` 必须携带 `diagnostics`、`summary`、`private_server_stopped` 与 `report_saved`（落盘失败时追加 `host.report.write_failed` 并置 `abnormal=true`）；传入 `--diagnostic-events` 时增量输出实时 `diagnostic` 事件并在 `preparing` 中附带 `diagnostic_socket`；CLI stderr 与 `serve` JSON-RPC 错误保留既有 `error.code` / `error.message` 并附带 `error.diagnostics`。
- MUST 准备既有 macOS prefix 时自动修补缺失的标准目录（如 `AppData/Local/Temp`），并在启动前与退出清理阶段卸载残留的受管光盘挂载，收敛私有 `wineserver` 与游戏子进程生命周期，避免残留僵尸会话。
