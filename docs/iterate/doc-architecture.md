# Umeshu 文档架构与迭代指南

> 最后更新：2026-12-30 23:40 +08:00

## 1. 当前文档分层架构

```text
仓库根
├── README.md                    # 面向外部读者与开源用户的精简入口（不堆砌实现细节与开发笔记）
├── AGENTS.md                    # 面向开发 Agent 的薄路由地图与全局铁律（约 100 行）
├── CLAUDE.md                    # 重定向至 AGENTS.md（保证多工具单一真源）
├── platforms/*/README.md        # 平台局部构建、运行与自测操作说明
├── crates/umeshu-dxvk/README.md # DXVK 架构与宿主测试说明
├── bindings/*/README.md         # 外部语言绑定使用说明
└── docs/
    ├── dev/                     # 【内部 · Agent 开发规范层】只写约束、边界、落点与自检
    │   ├── anchors.md           # 全仓库职责 → 文件路径速查锚点
    │   ├── workflow.md          # 变更原则、提交格式、验证矩阵与交付自检清单
    │   ├── core-and-host.md     # umeshu-profile / umeshu-font / umeshu-launch / umeshu-host / umeshu-cli
    │   ├── protocol-and-inproc.md   # umeshu-protocol / umeshu-sync / umeshu-audio / umeshu-midi / umeshu-media
    │   ├── graphics-and-display.md  # umeshu-display / umeshu-gl / umeshu-dxvk / vk_loader
    │   ├── platforms-and-bindings.md # platforms/{android,macos} / apps / bindings
    │   └── upstream-and-build.md    # upstream / tools / .github/workflows
    ├── outter/                  # 【外部 · 用户与集成方文档层】
    │   ├── design.md            # 运行时设计总览
    │   └── plugin-integration.md # 游戏管理器接入指南（AAR / AIDL / Framework / CLI）
    ├── iterate/                 # 【元层 · 文档架构演进】
    │   └── doc-architecture.md  # 本文档（当前仅维护此一篇）
    └── todo/                    # 【远期规划 · 默认忽略】仅存放未立项构想，除非用户明确要求，Agent 必须忽略全部内容
```

## 2. 定期文档架构审计清单（给迭代 Agent）

每隔一段时间迭代文档架构时，按以下顺序检查并迭代文档：

1. **目录与落点对齐**：扫描 `crates/`、`platforms/`、`apps/`、`bindings/`、`tools/`、`upstream/`，核对 [docs/dev/anchors.md](../dev/anchors.md) 与 [AGENTS.md](../../AGENTS.md) 是否漏掉新模块或残留已删除路径。
2. **规则纯度审计**：逐篇抽查 `docs/dev/*.md`，清理混入的具体实现步骤、过时状态描述（如“待实现”“阶段 X”）、与源码脱节的符号名；确保只保留当前仍成立的约束与不变量。
3. **验证闭环审计**：对照 `tools/verify.py`、`.github/workflows/*.yml` 与 `Cargo.toml` lints，确认 [docs/dev/workflow.md](../dev/workflow.md) 中的验证矩阵与自检清单完整准确。
4. **门面与边界审计**：检查根目录 `README.md` 是否出现堆砌实现细节或开发笔记的情况，把研发约束下沉到 `docs/dev/`，把外部接入/用法细节下沉到 `docs/outter/` 或平台子目录 `README.md`。
5. **时间戳与元文档同步**：每次更新 `docs/` 下文档、`AGENTS.md` 或子目录 `README.md` 时，在文档标题下方最上方同步记录 `> 最后更新：YYYY-MM-DD HH:MM +08:00`（英文文档使用 `> Last updated: YYYY-MM-DD HH:MM +08:00`）；若本次迭代调整了文档目录结构、拆分了新领域文档等，同步更新本文档。
