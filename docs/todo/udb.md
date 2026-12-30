# 远期规划：UDB（作品与汉化补丁兼容规则库）

> 状态：未立项远期规划（待真实作品样本触发）
> 最后更新：2026-12-30 23:40 +08:00
>
> [!CAUTION]
> **仅作远期备忘，默认忽略**：除非用户明确要求，Agent **MUST NOT** 读取、引用或按本文档内容修改任何代码、架构或规范。

---

## 1. 启动前提（触发条件）

遵循 `AGENTS.md` “忠于 Windows 原生表现”原则，**在满足以下任一条件前不立项实施**：

1. 已积累至少 3–5 部以上经过真机/桌面复现、**确认无法通过通用 Wine / 字体 / 图形修复解决**、必须按具体作品或民间汉化补丁特判的游戏样本；
2. 游戏管理器（如 LunaBox）明确需要 Umeshu 返回作品级标准元数据（如 `canonical_title`、`vndb_id`、`steam_app_id`）及缺失运行库声明。

---

## 2. 已具备的前置基础（后续切勿重复建设）

- `umeshu-display` 已独立零业务依赖，`umeshu-profile` 已清理冗余图形数学。
- `umeshu-profile` 已支持 30 种主流视觉小说/独立游戏引擎识别、子版本、封包魔数嗅探及 PE `RT_VERSION`（`ProductName`、`CompanyName`、`OriginalFilename`、`FileDescription`、`FileVersion`）。
- `umeshu-launch` 已实现 `plan_with_overrides()` 合并前置（消灭后置文本修补）与 `RegistryValue::Delete`（支持 `windows_version` 等托管注册表项改回 `auto` 时的撤销清理）。

---

## 3. 推荐的简化落地形态（经交叉审阅收敛）

后续启动时，避免引入过重的多层抽象，采用最小可行设计：

1. **模块落点**：首期不新建独立 crate，直接在 `crates/umeshu-launch/src/compat/` 下实现离线内置匹配模块与内嵌 JSON 规则表（规则规模膨胀到需独立复用时再拆 crate）。
2. **扁平化 4 层优先级**：
   `Rust 通用引擎与架构推导 → 内置作品/补丁兼容推荐 → 用户持久化 GameSettings → 管理器单次 LaunchOverrides`（最终统一经 `DeviceCaps` 约束）。
   - 不做 L0–L3 四级目录与跨规则 `requires_rule`；引擎级通用逻辑（含动态 CLI 参数）保留在 Rust 中。
   - 多规则冲突由构建期/单测校验直接拒绝，不靠隐式遍历顺序兜底。
3. **受限安全字段集**：规则仅允许推荐安全配置子集（`windows_version`、`graphics`、`text_locale`、`dll_overrides`、`dxvk_conf`、`ddraw_ini`、`extra_args`、作品元数据、缺失运行库提示），**禁止**规则注入 `pre_commands`、任意 `write_files` 或破坏宿主保护的环境变量。
4. **抗汉化指纹与按需哈希**：
   - 保留同目录下全部候选 EXE（即使 `primary_executable` 为汉化启动器，仍可通过原版 EXE 命中作品规则）及代理 DLL 元数据。
   - 先按文件名、PE 时间戳、`SizeOfImage` 与 `VersionInfo` 做 O(1) 预过滤，**仅在候选规则需要精确区分版本时，按需对单个目标文件做有界哈希**（<= 4 MiB 全量，> 4 MiB 首尾 64 KiB + 长度），避免无差别扫描大文件拖慢启动。
5. **可观测性**：在 `LaunchPlan` / 诊断报告中输出命中的规则 ID、匹配依据与推荐项摘要即可，不做全字段 `Provenance` 映射表。
6. **配置模型与热更新边界**：
   - 不因 UDB 强推跨端 `GameSettings` v2 大迁移（历史持久化数据已写出默认值，无法自动区分“未设置”与“显式关闭”）；仅在现有 `Option` / `Auto` 明确不够用时再单独评估。
   - 在线 `overlay.json.zst` 热更新、签名校验与熔断机制延后至规则量具备实际维护需求，且 `validate_plan` 具备完整远程权限边界后再考虑。
