# Umeshu 非通用兼容性补丁清单与类 `.sdb` 机制设计

> 本文档整理从 `hitode-project/hitode` 全量 Issue、PR 及视觉小说实战中识别出的**非通用（游戏/引擎/汉化补丁特化）兼容性垫片（Shim）**。
>
> **收录边界**：凡属于“修正 Wine / DXVK / 显示链路偏离标准 Windows 行为”的通用修复，均已直接合入 Umeshu 主干与 `upstream/wine`；凡属于**容错型垫片、高开销特判、引擎私有启发式或依赖非标准行为的补丁**，均不硬编码进全局默认路径，而是收敛于本文档，供后续通过 Umeshu 的类 Windows `.sdb`（AppCompat Shim Database）声明式规则机制按需下发。

---

## 一、架构设计：机制与策略解耦的类 `.sdb` 规则体系

微软在 Windows 上处理历史程序与民间补丁的非标准行为，依赖 `.sdb`（Application Compatibility Database，如 `HeapPadAllocation`）与 FTH（Fault Tolerant Heap）机制，而非让所有正常进程承担全局副作用。

Umeshu 不在 Wine 侧重写完整的 Windows 二进制 `apphelp` `.sdb` 解析器（避免违背 `docs/dev/core-and-host.md` 中“所有游戏识别与规则收敛在 `umeshu-profile` + `umeshu-launch`”的分层原则），而是采用**机制与策略解耦**的三层架构：

### 1. 运行时 / Wine 侧：零常态开销的最小开关
- 在 `upstream/wine`、FEX 补丁或宿主运行时中只暴露**最小、无默认副作用的开关**（如环境变量 `UMESHU_HEAP_SLACK`、`UMESHU_NSI_SYNTHETIC`、`FEX_TSOENABLED`、`FEX_X87REDUCEDPRECISION` 等）。
- 未开启时（默认 `0` / 未设置），热路径零额外内存分配与指令开销，不改动 `server/protocol.def`，且 CI 探针保持严格标准行为，不掩盖真实 Bug。

### 2. 规划与下发层：复用 `LaunchOverrides` 的声明式规则库
- 在 `crates/umeshu-profile` + `crates/umeshu-launch` 之上维护随包内置、且支持管理器热更新的声明式兼容规则库（TOML/JSON，例如 `compat_shims.toml`）。
- 规则命中后编译为现有的 `LaunchOverrides`（`crates/umeshu-launch/src/overrides.rs`），经 `apply_overrides` 与 `validate_plan` 统一合并校验后落地，绝不向 `gameDir` 写回任何文件。

### 3. 三档匹配与自愈策略（解决民间汉化碎片化）

| 层级 | 匹配条件 | 典型用途 | 优先级 |
| --- | --- | --- | --- |
| **L1 精确规则** | `exe_sha256`、`file_version`、特定补丁 DLL 名/哈希、主程序名 + 特征文件 | 已知具体作品/特定汉化版的精确修补 | 最高（精确可控） |
| **L2 窄范围启发式** | PE 位数（32/64）+ 引擎家族 + `TextLocale`（如 CP936）+ 代理 DLL 存在性 | 覆盖碎片化的民间汉化长尾（例如仅对“32 位 + 非 Unity + CP936 + 本地代理 DLL / SoftPal / Siglus”开启堆尾缓冲，64 位与 Unity 一律不触发） | 中（严格限域） |
| **L3 类 FTH 被动自愈** | 宿主捕获特定崩溃码（如 `0xC0000374` 堆损坏）或短时间内重复异常退出 | 在管理器/播放器 UI 提示用户一键开启对应容错项，并持久化到该游戏的 `GameSettings` | 兜底（用户可见可逆） |

#### 建议规则格式草案

```toml
schema_version = 1

[[shim]]
id = "vn-chs-heap-overrun-slack"
category = "memory"
description = "32 位汉化补丁字符串轻度越界保护（SoftPal/Siglus 等）"
match.arch = "x86"
match.exclude_engines = ["unity"]
match.any_of = [
  { engines = ["softpal", "siglus"] },
  { locale = "zh_cn_gbk", has_proxy_dll = true },
]
overrides.env = { UMESHU_HEAP_SLACK = "16" }
```

---

## 二、非通用兼容性补丁完整清单

### 1. `ntdll/heap.c` 堆块尾部越界缓冲（Heap Overrun Slack）
- **来源**：Hitode [PR #589](https://github.com/hitode-project/hitode/pull/589)（`heap-overrun-slack.patch`），影响 SoftPal、Siglus 等多款 32 位汉化视觉小说（快进文本或选项存档时确定性崩溃）。
- **根因**：部分民间汉化补丁写回更长译文时超出原缓冲区 1–11 字节。Windows 11 的 LFH 槽位离散且有 FTH 兜底常侥幸不崩；Wine `upstream/wine/dlls/ntdll/heap.c` (`heap_get_block_size`) 紧贴数据末尾放置下一块头，1 字节越界即破坏堆链表。
- **为何非通用**：Windows 11 规范不保证块尾存在 16B 余量；全局开启会推高 64 位 Unity 海量小对象内存占用与 LFH bin 升级，并压缩 32 位重度游戏紧缺的 2GB/3GB 虚拟地址空间（参见 Hitode `#198`），同时在测试中掩盖真实越界 Bug。
- **计划接入机制**：
  - Wine 侧在 `ntdll/heap.c` 进程初始化读取 `UMESHU_HEAP_SLACK`（默认 `0`；支持 `16` / `32` 字节，保留原请求长度与尾校验诊断兼容）。
  - 规则库通过 L1（已知崩溃汉化哈希）+ L2（32 位非 Unity + CP936 + 本地代理 DLL / SoftPal / Siglus）+ L3（捕获 `STATUS_HEAP_CORRUPTION` 提示开启）下发。

### 2. RealLive `rlgbk` 混合编码 `Gameexe.ini` 启动兼容
- **来源**：Hitode [#157](https://github.com/hitode-project/hitode/issues/157)（*CLANNAD* 汉化版）。
- **根因**：RealLive 启动早期在 `rlgbk` 钩子接管前按 Shift_JIS 解析 `Gameexe.ini`，GBK 字符串尾字节被误判为 Shift_JIS 先导字节吞掉分隔符/引号。
- **为何非通用**：仅限 RealLive + `rlgbk` 特定汉化加载时序，改动通用 Shift_JIS / GBK 转换表会破坏标准多字节 API 语义。
- **计划接入机制**：在 `umeshu-profile` 识别 RealLive + `rlgbk.dll` 组合后，通过规则库下发专用启动配置或隔离的只读覆盖映射（严禁写回 `gameDir`）。

### 3. FEX 内存序（`FEX_TSOENABLED`）与 x87 精度（`FEX_X87REDUCEDPRECISION`）精细游戏覆盖
- **来源**：Hitode [#280](https://github.com/hitode-project/hitode/issues/280)（*BALDR SKY ZERO* 并发卡死）、[#291](https://github.com/hitode-project/hitode/issues/291)（x87/SSE 浮点性能与精度权衡）。
- **现状与问题**：当前 `crates/umeshu-launch/src/lib.rs` 仅按粗粒度引擎名控制 `FEX_TSOENABLED`，且对 x86 自动模式默认设 `FEX_X87REDUCEDPRECISION=1`（FEX 上游默认关闭，因为部分渲染/物理解算对 80-bit x87 精度敏感）。
- **为何非通用**：不同游戏的并发模型和浮点精度敏感度差异极大，一刀切开/关会在性能与偶发渲染/死锁之间顾此失彼。
- **计划接入机制**：将引擎级与作品级 `fex_tso` / `fex_x87_reduced_precision` 迁移至声明式规则库统一管理，允许按具体游戏/版本精准开关。

### 4. `musica` 等特定引擎空闲消息循环与 DirectDraw 刷新节流
- **来源**：Hitode [PR #568](https://github.com/hitode-project/hitode/pull/568)（*musica* 引擎未控帧 DDraw 过渡与挂起定时器空转占满 92% CPU）。
- **根因**：特定引擎在挂起定时器未到期时密集调用 `PeekMessage` 空转并反复提交 DirectDraw 帧。
- **为何非通用**：在 `PeekMessage`/yield 上插值等待属于强侵入式引擎行为假设，对实时音频回调、输入低延迟或依赖高频轮询的通用 Win32 程序可能引入卡顿或掉帧。
- **计划接入机制**：以引擎/作品规则下发 `UMESHU_IDLE_LOOP_PACE` 或 `cnc-ddraw` 专属 `ddraw.ini` 参数（如 `maxfps` / `limiter` 模式），仅对验证过的引擎生效。

### 5. 已验证 Wine ACM 音频解码模块常驻（Pin）
- **来源**：Hitode [PR #567](https://github.com/hitode-project/hitode/pull/567)（短 MP3/ADPCM 音效反复打开/关闭流导致 `l3codeca.acm`/`msadp32.acm`/`imaadp32.acm` 频繁加载、卸载并重新转译）。
- **为何非通用**：改变 `winmm/driver.c` 正常的 `FreeLibrary` 模块卸载语义可能影响需要热替换驱动或严格检验引用计数的程序。
- **计划接入机制**：在 `winmm` / `msacm32` 提供开关 `UMESHU_PIN_ACM_DRIVERS=1`，由规则库针对高频短语音流的老视觉小说引擎按需启用。

### 6. CJK 0.5em/1.0em 固定比例字形拟合、CP936 强制常规字重与特定字体枚举兼容
- **来源**：Hitode [#295](https://github.com/hitode-project/hitode/issues/295)（*Ever17* 文本框字符间距异常）、[PR #585](https://github.com/hitode-project/hitode/pull/585)（CP936 下请求 Shift-JIS 字体名退化为极细字重）、[#571](https://github.com/hitode-project/hitode/issues/571)（CSystem 要求 `EnumFontFamiliesExW` 返回 `elfFullName == lfFaceName`）、[#492](https://github.com/hitode-project/hitode/issues/492)（*eden\**）。
- **为何非通用**：强制把比例替代字体压缩/拉伸到精确 0.5em/1.0em 或全局强制 CP936 weight=400 会破坏正常需要粗体/比例排版（尤其是 Unity UI 与现代高分视觉小说）的视觉效果；且 DirectWrite `HKCU\Software\Wine\Fonts\Replacements` 与 GDI `FontSubstitutes` 需按需精细映射。
- **计划接入机制**：在 `umeshu-font` 扩展可声明的字体规则字段（如 `force_regular_weight_cp936`、`fixed_ratio_metrics`、`strict_full_name_match`、`dwrite_replacements`），由规则库按引擎/作品下发。

### 7. FEX `DR0`–`DR3` 硬件数据断点（反调试 / DRM 保护）
- **来源**：Hitode [PR #596](https://github.com/hitode-project/hitode/pull/596)（*Kirikiri CHS* 及同类加壳/DRM 保护）。
- **根因**：保护壳通过 `SetThreadContext` 设置 `DR0`–`DR3` 硬件数据读写观察点并校验 `STATUS_SINGLE_STEP` 与 Win11 `RF` 标志；当前 `upstream/src/fex`（`FEX-2611.1`，`CoreState.h` / `WOW64/Module.cpp`）仅处理指令断点（`R/W == 00`），显式忽略数据观察点。
- **为何非通用**：在 ARM64 用户态模拟 x86 数据观察点需要页级 `mprotect` trap + 解释器/单步重放，对受保护页周边访问会带来显著性能损耗，绝不应对无 DRM 游戏全局开启。
- **计划接入机制**：跟踪 FEX 上游或在 `upstream/fex/patches/` 实现受 `FEX_ENABLE_DATA_WATCHPOINTS=1` 门控的数据断点路径，仅通过规则库对已知需要 `DR0`–`DR3` 自检的作品开启。

### 8. Android SELinux 限制下的 `\\.\Nsi` 合成虚拟网卡兜底
- **来源**：Hitode [PR #596](https://github.com/hitode-project/hitode/pull/596)。
- **根因**：部分加壳/授权校验游戏查询 `iphlpapi` / `\\.\Nsi` 获取本机 MAC 与网卡指纹，非 root Android 受 SELinux / netlink 限制可能返回空列表导致拒绝启动。
- **为何非通用**：对普通联网游戏或需要真实网络探测的场景，伪造固定 MAC 的虚拟以太网卡会造成路由/连接状态误判。
- **计划接入机制**：在 `upstream/wine/dlls/nsiproxy.sys` 增加受 `UMESHU_NSI_SYNTHETIC_ADAPTER=1` 控制的合成兜底（仅当真实查询为空且环境变量开启时返回环回 + 单张固定本地管理 MAC 的断开以太网卡），由规则库按需开启。

### 9. 裁剪旧版运行库与可选组件声明式声明（`MFC42` / `VC110` / `XAudio2 2.0–2.6` / `MCICDA` / `CLR`）
- **来源**：Hitode [#195](https://github.com/hitode-project/hitode/issues/195)（缺 `MFC42.DLL`）、[#543](https://github.com/hitode-project/hitode/issues/543)、`tools/wine_prune.py` 裁剪清单审计。
- **为何非通用**：Umeshu 面向移动端单包分发，有严格的包体约束（`docs/dev/upstream-and-build.md`），不宜把所有低频旧版 CRT/ATL/XAudio2/MCICDA/Mono 全量打入默认 AAR。
- **计划接入机制**：在规则库中声明作品依赖的可选组件 ID（如 `requires = ["mfc42", "xaudio2_4", "mcicda"]`），并配合 `umeshu-profile` 的递归 PE 导入表检测，在启动前给出精准缺失提示或由宿主按需拉取/暂存可选运行库包（不写入 `gameDir`）。

### 10. 特定作品图形与窗口兼容开关（DDraw / D3D9 / 帧率 / DPI）
- **来源**：Hitode [#80](https://github.com/hitode-project/hitode/issues/80)（LiveMaker 全屏）、[#192](https://github.com/hitode-project/hitode/issues/192)（视频→GDI 返回）、[#318](https://github.com/hitode-project/hitode/issues/318)（D3D8 无深度 Z-bias）、[#524](https://github.com/hitode-project/hitode/issues/524) / [#586](https://github.com/hitode-project/hitode/issues/586)（YU-RIS 高频空绘卡顿）。
- **为何非通用**：例如强制单核亲和（`singlecpu=true` 覆盖 Umeshu 默认 `false`）、指定退出 `cnc-ddraw` 回退 Wine 内置 `ddraw`、为老 16-bit 抖动色作品默认开启去抖动滤镜、为已知高频空绘引擎自动下发重复帧节流阈值、或强制指定虚拟桌面分辨率等，均高度依赖具体作品表现。
- **计划接入机制**：统一收口到规则库的 `overrides.graphics` / `overrides.display` / `overrides.ddraw_ini` / `overrides.dxvk_conf` 字段，保持 `umeshu-launch` 纯确定性映射。

---

## 三、后续实施建议（分期落地）

1. **阶段 1（数据结构与加载闭环）**：在 `crates/umeshu-profile` / `crates/umeshu-launch` 定义 `CompatShimDb` Schema 与匹配引擎（支持 L1 精确哈希 + L2 窄启发式），将匹配结果直接转换为 `LaunchOverrides` 并接入 `apply_overrides` + `validate_plan`，补充全量桌面单元测试。
2. **阶段 2（首批高价值 Shim 落地）**：优先接入 `#1`（`UMESHU_HEAP_SLACK`）、`#3`（FEX 精细规则迁移）、`#6`（字体规则扩展）与 `#9`（递归导入表缺失诊断）。
3. **阶段 3（类 FTH 崩溃自愈闭环）**：在 Android / macOS 宿主捕获典型退出码（`0xC0000374`、`0xC0000005` 早期启动崩溃等），通过生命周期回调通知管理器提供“启用兼容模式（堆越界保护 / TSO / 禁用 x87 降精度）”一键重试入口。
