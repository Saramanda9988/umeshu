# 远期规划：轻量 FTH（Fault Tolerant Heap）与内存容错机制

> 状态：未立项远期规划（待真实复现样本驱动）
> 最后更新：2026-12-30 23:40 +08:00
>
> [!CAUTION]
> **仅作远期备忘，默认忽略**：除非用户明确要求，Agent **MUST NOT** 读取、引用或按本文档内容修改任何代码、架构或规范。

---

## 1. 启动前提与纪律

1. 必须先有**可稳定复现的真实游戏/汉化补丁崩溃样本**，并确认该崩溃在原生 Windows 上依赖 Windows FTH / 堆容错存活，而非 Wine 本身违反 Windows 语义的通用 Bug。
2. 严禁为普通 Bug 修复遗留防回退开关；通用 Windows 行为差异必须直接修在 `upstream/wine` 主干并默认生效。
3. 所有底层容错原语必须满足：**语义正交、默认全关零热路径开销、无具体游戏或引擎硬编码**。

---

## 2. 候选底层原语与已核查的技术雷区

后续针对真实样本实验时，必须规避此前审阅发现的以下坑点：

| 候选原语 | 评估结论 | 必须处理的技术边界（`upstream/wine`） |
| --- | --- | --- |
| `UMESHU_HEAP_SLACK`（堆尾安全垫，如 16/32B） | **有实证时可优先评估** | `ntdll/loader.c` 创建进程主堆早于 `init_user_process_params()`，需确认环境变量读取时机；大块路径 `heap_allocate_large()` 不走 `block->tail_size`；需核验 `mark_block_tail()` 与 `HEAP_ADD_USER_INFO` 交互。 |
| `UMESHU_HEAP_DELAY_FREE`（小块延迟释放隔离） | **谨慎评估** | `dlls/ntdll/heap.c` 中 `heap_delay_free()` 位于 `heap_free_block_lfh()` 之前且每次释放都会抢占全局 `heap_lock`，直接复用会把无锁 LFH 退化为全局互斥锁瓶颈；跳过 `0xfeeefeee` 填充还会与 `validate_used_block()` 校验冲突，且每堆最多滞留约 4 MiB。 |
| `UMESHU_PIN_ACM_DRIVERS` / `UMESHU_NSI_SYNTHETIC_ADAPTER` | **按需单独验证** | ACM 涉及 `msacm32/driver.c` 与 `winmm/driver.c`（且 `winmmbase` 复用源码）；NSI 位于 `nsiproxy.sys/ndis.c`，须先确认无法用通用修复解决。 |
| `UMESHU_VM_FREE_DELAY_MS`（延迟 `MEM_RELEASE`） | **明确放弃** | `ntdll/unix/virtual.c` 延迟解映射会破坏同址重分配、`VirtualQuery` 语义与 32 位 2–4 GiB 虚拟地址空间上限，风险远大于收益。 |

---

## 3. 崩溃观测与自愈闭环的前置要求（若未来要做）

1. **不能依赖 POSIX `wait` 退出码识别 NTSTATUS**：Android `process.waitFor()` 与 macOS `waitpid()` 仅保留低 8 位（`0xC0000374` → `116`、`0xC0000005` → `5`），且汉化启动器 `handedOff` 后父进程返回 `0` 会掩盖游戏本体崩溃。若需可靠观测异常码，必须由 Wine 侧显式上报（走 `umeshu-protocol` 协议演进或受控崩溃状态记录）。
2. **不能按共享 `prefix_id = "default"` 持久化自愈状态**：否则某部作品触发的容错补丁会污染同一默认 prefix 下的其他游戏；必须绑定到具体游戏隔离维度，且严禁写回 `gameDir`。
3. **验证门禁**：实施任何堆原语前，须在 `tests/` 与 `tools/verify.py wine` 补充专门的越界写 / UAF 对照探针，验证默认关闭时标准 Windows 行为与性能零回归。
