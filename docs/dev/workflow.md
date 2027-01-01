# 变更流程、验证与自检清单

> 最后更新：2027-01-01 13:24 +08:00

## 变更原则

- SHOULD 改动前先通过 [anchors.md](anchors.md) 定位归属模块；优先在现有清晰边界内演进，若发现重复逻辑或现有抽象不再合理，应抽离通用实现并实施必要重构。
- SHOULD 保持改动聚焦，不顺手格式化或修改完全无关的文件；遇到结构性问题、较大重构或有更优架构想法时，鼓励主动向用户提出并确认后再推进。
- MUST 遵循 workspace lint 规则（`Cargo.toml`：`unsafe_op_in_unsafe_fn = "deny"`、`missing_docs = "warn"`、`clippy::undocumented_unsafe_blocks = "warn"`）；每个 `unsafe` 块必须说明安全不变量。
- SHOULD 新增第三方依赖前说明理由并确认不会污染进程内组件或破坏桌面可测性。
- MUST 文档落点分工：`README.md` 只保留面向外部读者的精简项目概览与导航链接，不得把实现细节、调试命令或阶段笔记堆进 `README.md`；研发约束写入 `docs/dev/` 对应领域文档，外部接入与架构细节写入 `docs/outter/` 或平台子目录 `README.md`；每次更新文档时在文档最上方同步更新 `最后更新` 时间戳（规则见 [doc-architecture.md](../iterate/doc-architecture.md)）。
- MUST 提交信息使用 `<操作>(<模块>): 具体信息` 格式（操作如 `feat` / `fix` / `perf` / `refactor` / `ci` / `docs` / `chore` / `test`；多模块用逗号分隔，例如 `fix(launch): ...`、`chore(wine): ...`、`docs(dev): ...`），不得省略操作类型。

## 行为差异与性能改动验证规则

- MUST 修复行为差异时，先记录最小输入与预期可观察结果，再用相同输入比较修改前后的构建，并保留报告或日志路径。
- MUST 报告结果时明确区分：通过的场景、测试环境、证据文件路径，以及仍待真机设备、正式签名授权或人工确认的项目；**严禁将 `blocked`、`failed`、`error` 或未执行的验证写成通过**（例如 macOS 正式版固定地址或 4 KiB 模式缺少 Apple `com.apple.developer.cross-architecture-support` 授权导致真实 Wine 报 `guest_address_space_unavailable` 时，须明确标注为环境阻塞）。
- SHOULD 涉及性能或节电的改动，同时记录机制计数（如跳过帧数、提交次数、唤醒次数）与同设备能耗/帧时序对照，仅在改善超过测量波动且无交互回归时调整默认值。

## 验证矩阵

| 改动范围 | 必跑命令 | 产出与依据 |
| --- | --- | --- |
| Rust crate、C ABI / 协议 / 诊断头文件、着色器、Wine 裁剪规则、构建脚本、`crates/umeshu-dxvk/`、`crates/umeshu-dxmt/`、`tools/scenarios/` | `python3 tools/verify.py host` | 在 `target/harness/` 生成报告，覆盖 Python 语法（含 `tools/scenarios/*.py`、`tests/test_scenarios*.py`）与全部 `tests/test_*.py` 单测（含 `wine_prune` / `ffmpeg_codecs` / `display_shaders` / `zink_android` / `runtime_builds` / `scenarios_*`）、Android & macOS Wine 裁剪校验、`umeshu-display` Vulkan 层与宿主呈现测试、macOS 合成器与自动化协议测试（macOS 上）、`make -C crates/umeshu-dxvk host-test` + `make -C crates/umeshu-dxmt host-test`（含 `test_host_present_e2e`）+ builtin 签名校验、`tools/eval_dxmt_parity.py` DXVK↔DXMT 对齐评测、DXVK 补丁试应用以及 `cargo check/clippy/test --workspace --locked`（含协议与 `upstream/wine` 头文件逐字节一致性校验） |
| 场景自动化、诊断契约、视觉/性能/基线回归 | `python3 tools/verify.py scenario`（或 `python3 -m tools.scenarios run\|matrix\|perf\|compare ...`，详参 `tools/scenarios/README.md`） | 支持 `--driver mock\|macos\|android`、`--scenario`/`--matrix`/`--perf`/`--manifest`，在 `target/harness/` 输出 `result.json` 与 `report.html`；四态退出码为 `passed=0`、`failed=1`、`blocked=2`、`error=3`，**仅 `passed` 计入通过** |
| Wine 执行环境或基线改动 | `python3 tools/verify.py wine`（实验运行时可加 `--runtime-dir <dir> --guest-probe-dir <dir>`） | 在 `target/harness/` 生成独立报告。默认模式需将包内 `wine/bin` 置于 `PATH` 首位，macOS 正式版默认固定地址与 `UMESHU_WINE_4K_PAGES=1`（4 KiB 选项）仍须正式签名及 `com.apple.developer.cross-architecture-support` 授权；传入 `--runtime-dir` 与 `--guest-probe-dir` 时默认以 `UMESHU_GUEST32_MODE=window`、`UMESHU_SHARED_DATA_MODE=relocated` 验证包内 Wine + FEX 与 `tests/guest-probe`（PE64/PE32/跨位数），配合 `build_macos.py wine-plan --guest-experimental` 普通签名实验构建（通过 `-Wl,-platform_version,macos,26.4,12.0` 保留 `x18`，可用 `tests/guest-wine/darwin_abi.py` 单独核对）可在无该授权下运行（仅限实验开发构建，当前已在 macOS 27.2.1 Apple M2 16 KiB 验证探针） |
| Windows 结构化诊断端到端验证 | `sh tests/diagnostic-probe/build.sh`（需 `LLVM_MINGW`）+ `tests/scenarios/diagnostics_missing_dll_x{86,64}.json` | 在 `WINEDEBUG=-all` 与隔离 prefix 下校验 `dll_not_found` / `loader_init_failed` / `unhandled_exception` / `process_exited`（完整 32 位退出码）等诊断事件，详参 `tests/diagnostic-probe/README.md` |
| `crates/umeshu-display/shaders/*.comp` 改动 | `python3 tools/compile_display_shaders.py --check`（修改后先重新生成再跑 `verify.py host`） | 确认生成的 `*_spv.h` 与 `src/shaders_spv.rs` 与 `.comp` 源码一致 |
| Android 宿主 / JNI / AIDL / 插件 APK / Debug 自动化宿主 | `platforms/android/` 下 Gradle 构建（含 `:mobile:assembleDebug :mobile:assembleRelease :mobile:compileDebugUnitTestKotlin`）与真机探针，必要时 `python3 tools/build_android.py collect-device` | 核对设备报告 JSON 落盘于 `target/harness/`，确认 Release APK 不包含 `AutomationActivity` 且 `AutomationHostTest` 通过 |
| macOS Framework / 合成器 / 播放器 / `winemac.drv` 跨进程传输 | `make -C platforms/macos/umeshu host-test`（`verify.py host` 在 macOS 上自动执行；初始化 `upstream/wine` 后自动串跑 `python3 tests/macos-host/run.py`） | 核对 `macos-host-compositor` 与跨进程 `winemac.drv` ↔ `UmeshuRuntime.framework` 联测通过（使用合成 GDI 像素与 Win32 回调，无需启动真实 Wine）；涉及实机 GPU 时另核对 `umeshu-player --self-test` |
| Flutter / MyGo / React Native 绑定 | 对应绑定目录的静态分析与单元测试（如 `.github/workflows/flutter.yml`） | 确认与宿主 API / Schema / AIDL / 诊断字段契约一致 |

## 交付前自检清单

### 通用与代码边界

- [ ] 未向用户的 `gameDir` 写入任何生成配置、补丁或临时文件
- [ ] 所有新增 `unsafe` 块均附带清晰的安全不变量说明，公共项补齐文档注释
- [ ] 新增依赖已说明理由，且未引入到游戏进程内 crate
- [ ] 提交信息符合 `<操作>(<模块>): 具体信息` 模板

### 协议、C ABI 与跨平台一致性

- [ ] 修改 `umeshu-protocol` 时 Rust 定义、`include/{umeshu_protocol,umeshu_diagnostic,umeshu_diagnostic_unix}.h` 与 `upstream/wine` 镜像头文件逐字节同步，不兼容改动已递增 `UMESHU_PROTOCOL_VERSION` 或 `UMESHU_DIAGNOSTIC_VERSION`
- [ ] 修改任一 `crates/*/include/*.h` 时同步更新实现与 C ABI 测试
- [ ] 修改 `GameSettings` / `LaunchPlan` / `LaunchOverrides` / `SettingsSchema` 时同步核对规划、校验、宿主消费与绑定层
- [ ] 改动非通用平台逻辑时已核查并同步修复 Android 与 macOS 双端，且行为尽量忠于 Windows 原生表现

### 进程内与上游合规

- [ ] 游戏进程内代码（`umeshu-sync`、`umeshu_vk_loader`、Wine 驱动等）未安装信号处理器、未引入带运行时的依赖；`umeshu-sync` 未分配堆内存
- [ ] 上游源码改动严格遵守 Wine submodule 或 `upstream/<名称>/patches/` + `upstream/versions.toml` 规则
- [ ] 修改 `docs/dev/` 规范或仓库目录结构时已同步更新 [anchors.md](anchors.md)、[AGENTS.md](../../AGENTS.md) 与文档最上方 `最后更新` 时间戳

### 验证与报告

- [ ] 已运行 `python3 tools/verify.py host` 并确认全部检查项通过（涉及自动化场景时另核对 `python3 tools/verify.py scenario`）
- [ ] 汇报中已列出通过的场景、环境、证据文件以及待真机/正式签名授权/人工确认项，未将阻塞项记作通过
