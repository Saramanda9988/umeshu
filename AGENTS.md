# Umeshu Agent 地图

先读 [README.md](README.md) 了解仓库结构，再读 [docs/design.md](docs/design.md) 中与任务相关的章节。

## 约束

- MUST 上游源码管理规则：Wine 在独立 fork（`https://github.com/Saramanda9988/wine`，分支 `umeshu-11.0`）中维护并通过 git submodule 固定在 `upstream/wine`（裁剪模块通过 `configure` 开关进行，不直接删除上游源码目录）；FEX、DXVK、cnc-ddraw、Mesa、FreeType、FFmpeg 不修改上游源码本身，改动以补丁形式放在 `upstream/<名称>/patches/`，并在 `upstream/versions.toml` 中固定版本。
- MUST 运行在游戏进程内的代码（`umeshu-sync`、`umeshu_vk_loader`、Wine 驱动）不安装信号处理器、不引入带运行时的依赖；`umeshu-sync` 不分配内存。
- MUST 跨进程消息只在 `umeshu-protocol` 中定义，不兼容的改动递增 `PROTOCOL_VERSION`。
- MUST 提交信息格式：使用 `<操作>(<模块>): 具体信息` 模板（操作如 `feat` / `fix` / `perf` / `refactor` / `ci` / `docs` / `chore` / `test`；多模块用逗号分隔，例如 `fix(launch): ...`、`chore(wine): ...`、`docs(agents): ...`），不要省略操作类型直接写 `模块: ...`。
- SHOULD 新增依赖前说明理由；与 Android 无关的逻辑（如 `umeshu-profile`）保持可在桌面上测试。

平台目标为 Android 和 macOS。Android 面向高通骁龙与 Adreno GPU 的 ARM64 设备，按系统与驱动能力选择后端，首批跨品牌验证骁龙 8 Gen 2 和 8 Gen 3；macOS 面向 Apple Silicon ARM64 设备，采用 Umeshu 自打包的原生 ARM64 Wine + FEX + MoltenVK + `umeshu-display`（不依赖本机预装 Wine 或 Rosetta）。

## 开发验证

修改 Rust 组件或协议头文件后运行 `python3 tools/verify.py host`。检查 Wine 执行环境时另行运行 `python3 tools/verify.py wine`。两者均在 `target/harness/` 生成独立报告。

修复行为差异时，先记录最小输入与预期的可观察结果，再用相同输入比较修改前后的构建。报告应注明通过的场景、测试环境、证据文件，以及仍待设备或人工确认的项目。平台验收方法见[阶段计划](docs/stage.md)。
