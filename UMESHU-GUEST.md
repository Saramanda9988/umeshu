# Umeshu 客体地址空间设计与验收

> 最后更新：2027-01-02 17:37 +08:00
>
> macOS 标准构建按签名配置选择地址布局。Android 保留独立实验构建。原设计基于 Umeshu `a7defaa`、Wine `53cfc0c7`、FEX `4f9c1f1e`。本节保留首轮历史记录并补充新验证结果，后文保留设计目标与验收条件。
>
> **macOS 实测**　Apple M2、macOS 27.2.1、16 KiB 宿主页。普通临时签名的标准包通过宿主窗口运行了 x86 D3D9 游戏。

## 本轮验收

**Android 标准构建维持恒等映射与固定共享页。macOS 标准构建在缺少授权文件时选择重定位共享页和 WoW64 客体窗口。** 所有 Apple Silicon 构建使用原生 16 KiB 宿主页，Windows 仍以 4 KiB 客体页管理访问权限。macOS 的固定地址布局仍需 Apple 的 `com.apple.developer.cross-architecture-support` 授权。

开发版使用 `python3 tools/build_android.py wine-fex-plan --guest-experimental` 或 `python3 tools/build_macos.py wine-plan --guest-experimental` 生成独立构建脚本。实验版 Wine 需要配套的原生组件与 FEX。启动设置中的 `env_overrides` 可分别指定 `UMESHU_GUEST32_MODE=identity|window` 与 `UMESHU_SHARED_DATA_MODE=fixed|relocated`。纯 x64 实例省略窗口状态，x86 重定位共享页须配合窗口模式。

缺少授权文件时，macOS 采用 [MetalSharp-Wine 的链接兼容设置](https://github.com/metalsharp/MetalSharp-Wine/blob/7fab485ba39bce79260ac83e6035a3bc0d9ad0c9/patches/wine/0001-configure-Support-native-aarch64-macOS-keep-4G-PAGEZ.patch)，将启动器的 `LC_BUILD_VERSION sdk` 设为 `12.0`。Wine 在实际运行时验证调度前后的线程状态。桌面后端识别带有 `.umeshu-guest-relocated` 或 `.umeshu-guest-experimental` 标记的无授权文件运行包，默认启用 `window` 与 `relocated`，保留调用方的显式设置。两端共享基础前缀模板，使用 `disable_wine_auto_update` 禁用 Wine 自动更新。

### 普通签名与原生图形验证

普通签名标准包在默认设置下通过[全部 20 项场景](tests/guest-probe/README.md#macos-普通签名运行包验证)，覆盖两种位数的 Windows 程序与跨位数子进程、GDI 输入、存档读档、WGL、D3D8 至 D3D11 和 x64 D3D11 资源映射。x86 与 x64 在同一台 M2 上的三角形像素摘要一致。D3D8 和 D3D9 为 `0x6fbf6273`，D3D10 和 D3D11 为 `0x84fa78e7`。原生 DXGI 将设备名按宿主宽字符类型填入描述结构，两个架构的游戏均读到 `Apple M2`。

标准包在 Apple M2 上通过 x86、x64、混合位数与可写页切换执行权限的测试。加载器兼容设置在 8 次线程调度后均保留了 `x18`。默认 SDK 的对照组为 0 次。构建清单中的 `minimum_macos` 来源于随包 Mach-O 的最低系统版本，本机运行验证使用 macOS 27.2.1。

x64 游戏调用 DXMT 时，ARM64EC 代码可把指针返回给 FEX 执行的代码。D3D11 的动态缓冲区与暂存资源必须使用 Windows 可访问的分配，由 Metal 共用这段内存。原先 `Map` 返回成功后，客体向未登记的 Metal 地址写入顶点会产生 `0xC0000005`。修正后的独立探针验证了动态缓冲区、暂存缓冲区读写、二维及三维动态纹理。FEX 的客体页面权限检查保持启用。

Android 真机与 macOS 的 x64 探针均检查已加载 Direct3D 映像中的 ARM64EC 代码页。Android 设备 `2211133C` 上，DXVK 两种架构的 D3D8、D3D9 读回摘要同为 `0x54064ac4`，D3D10、D3D11 同为 `0x84fa78e7`。这些摘要只用于同一设备的画面比较。

两端使用相同的基础前缀生成工具。随包模板在本地验证时取自旧 Android 构建中的 Linux 注册表，经新版工具重新处理后分别配置平台驱动。新建 x86、x64 前缀均省去 `wineboot --init` 和 `regedit`。macOS 还验证了模板缺失时首次静默生成和后续复用。升级补充字体码表时，已有的三个注册表文件、私有 DLL 和存档保持原样。

32 位 D3D8 与 D3D10 共用两端的客体地址转换。D3D8 的 PE 代理在原有着色器参数末尾提供声明和程序长度。D3D10 根据纹理格式、数组层和各级尺寸校验初始数据。映射记录随 COM 资源管理，资源换代后只释放原生映射。两端测试覆盖客体窗口、共享页重定位与失效映射。

播放器与 Android 宿主共用显示规划和帧率调度。窗口以 AppKit 点计量，虚拟桌面按启动时的屏幕像素和刷新率规划。自动化默认采用 1920 × 1080 与 60 Hz。真实游戏的限帧对照采用同一标题画面，关闭重复帧过滤后，以三组五秒采样的中位数比较。30 FPS 设置下测得 30.06 FPS，取消限制后测得 58.91 FPS。

### 早期实验记录

| 验收对象 | 实测结果与限制 |
| --- | --- |
| A1 与 D 的实例隔离 | [公共库](crates/umeshu-guest) 在 M2 上通过双窗口、参数嵌套、共享页与迟到回调检查。iOS ARM64 仅验证编译布局，未运行 iOS 应用。 |
| A2 与 C1 的 Android 部分 | [真机执行器](tests/guest-probe/android_device.py) 在 2211133C、Android 16、ARM64、4 KiB 宿主页上通过 37 项运行和 2 项旧 FEX 拒绝测试。覆盖 x86 两种基址、共享页重定位、x64 启动 x86、25 线程、内存异常及跨进程操作。独立跟踪确认三个进程采用不同基址。 |
| B1 | 首轮 [Apple 能力测试](tests/guest-apple/README.md) 通过 14 项，另有 9 项缺少运行条件。[线程对照实验](tests/guest-wine/darwin_abi.py) 中，默认 SDK 的 8 个线程均丢失 `x18`，兼容设置下 8 个线程均保留该值并通过线程隔离检查。 |
| B2 与 C1 的 macOS 部分 | 首轮固定布局在 K 处失败，单独重定位时报告 `guest_thread_abi`。[当前 Wine 验证](tests/guest-wine/README.md) 通过新前缀初始化、x64、x86、x64 启动 x86 和 ARM64 写入与执行切换。 |
| C2 的图形部分 | M2 原生 DXMT 通过 D3D8 至 D3D11 像素测试。Android 真机验证 GDI 点击与键盘、D3D9 绘制及索引绘制、OpenGL VBO 和 WGL 前后缓冲，D3D9 四种配置均得到像素摘要 `0x54064ac4`。本轮在 macOS 27.2.1、Apple M2、16 KiB 宿主页上以普通签名实验构建（`window` + `relocated`）通过 4 项场景探针（`target/harness/guest-core/mac/proof/`）：`q8-d3d9-x86`（x86 D3D9 经 `dxmt_native.dll` / Apple M2 Metal 绘制与回读，`fnv1a_32=0x6fbf6273`）、`q8-gdi-x86` 与 `q8-gdi-x64`（宿主呈现点击、按键与正常退出），以及 `q8-story-x86`（两阶段分支、存档、重启续读与正常退出）。 |
| C2 的音频部分 | Android 的四种布局分别验证静音和非零 PCM。独立测试 8 项通过，非零样本计数分别为 0、96,000。整包复测 47 项中，39 项客体与 ABI 检查均通过，音频 7 项通过，x86 恒等模式静音组在最后一条记录出现一次欠载。该组随后独立复测三轮静音和非零 PCM，六次通过。首轮仍记为 46 项通过、1 项失败。 |
| C2 的游戏部分 | Android 上的 `sislove` 私有副本启用 x86 窗口、固定共享页和 DXVK。进入中文剧情后新建存档，停止并重启同一前缀，读取 001 槽后恢复同一场景和对白，按 Enter 可继续。两次均主动停止，退出码 143，私有 wineserver 均结束。测试副本仅包含程序与资源包，未导入原存档，测试结束后移除副本及新存档。macOS 实验包的游戏测试见本节后续记录。 |
| C2 的 macOS 游戏部分 | `sislove` 私有副本使用 DXMT 和 Metal 宿主呈现。在修正 FEX 调用栈保护区的构建上，新建 001 号存档、从菜单退出、重启读档并按 Enter 继续。最终开发包另行验证了标题、新游戏、推进对白和正常退出。读档测试期间记录到音频欠载。 |
| 16 KiB 混合权限 | [原生测试](tests/fex-guest/README.md) 与 [Windows 场景](tests/guest-probe/macos_matrix.py) 分别验证地址转换和程序实际行为。最初 x64 读取与保护页共处一个宿主页的只读页时发生异常。FEX 现在通过 Wine 的稀疏页表检查 x64 访问，并按宿主页大小处理临时代码缓冲区末尾的保护页。两个架构的高级测试均通过。 |

**早期 macOS 实验包验收**　交付目录运行的 13 项场景全部通过，覆盖 x86 和 x64 的基础内存、高级异常与线程、GDI、剧情存读档、WGL 和 D3D9，另有 x64 启动 x86。省略地址设置时的 3 项默认配置测试也全部通过。本机报告为 `target/harness/guest-core/mac/proof/q16-matrix/matrix-result.json`、`q16-default/matrix-result.json` 和同级的 `mac-final.json`。测试仅涵盖这些场景及一台 Apple Silicon 设备。

[Android 图形场景生成器](tests/guest-probe/android_graphics.py) 复用公开的剧情与图形探针。Android 实机 23 项通过，包含四种配置下的存档、退出、重新启动及续读。WGL 原有前缓冲测试在四种配置下均失败，Android EGL 窗口映射修正后四组通过。同一输入的后缓冲和按键断言也通过。混合位数的窗口模式曾有一次等待超时，增加加载日志后两次通过，新包关闭日志后再次通过。首次超时的原因仍待确认。

游戏验收还发现窗口模式缺少字形、字符宽度、区域、画笔和窗口类别等 11 项服务。补充后通过[独立 PE32 探针](tests/guest-wine/gdi_probe.c)验证。在同一临时应用中替换 `wow64win.dll`，核对哈希与进程模式，关闭 Wine 调试日志后三种布局均通过。开启加载或异常跟踪时出现过两次超时，原因待查。完整游戏与 23 项图形测试使用补充前的运行包。窗口版 Win32k 分派表目前启用 174 个经审查的槽位，其余 1,366 个槽位保留拒绝，恒等模式沿用完整分派表。

[图形桥单测](tests/guest-gl/README.md) 将入口静态审查与实际调用分开记录。M2 上三项低地址解引用因系统保留区跳过。窗口模式仅允许经过审查的原生入口，尚未覆盖所有图形、媒体及异步调用。完整场景的性能、内存和功耗比较仍待验证。

进程内布局采用 [72 字节的版本 1 结构](crates/umeshu-guest/include/umeshu_guest.h)。Wine 使用 `__wine_umeshu_guest_layout` 提供快照。FEX 的 `__wine_umeshu_fex_guest_abi` 用于加载时校验。重定位视图保留 128 KiB，其中后 64 KiB 用于区分越界故障。遇到从前一页跨入共享页的指令，当前实现保守拒绝，前页可读时的精确异常语义仍需验证。

[诊断事件 19](crates/umeshu-protocol/include/umeshu_diagnostic.h) 在实验模式下区分 `requested` 和 `active`，事件 16 保留 NTSTATUS 和失败阶段。对照实验以实际模式、进程退出码和探针输出共同判定。能力检查失败时终止相应实例，原生单元测试与游戏测试分别记录。

## 设计决策

建议新建 **`crates/umeshu-guest`**，让 Android、macOS 和未来的 iOS 共享 Windows 客体地址的表示、转换规则、错误语义和一致性测试。Wine 管理每个进程的实际映射，FEX 负责把访存语义编译成 ARM64 指令，图形和多媒体桥负责辨认参数类型。

首个可交付目标是让 **Android 在恒等映射和高地址窗口两种模式下运行同一份 32 位探针**。并行验证 macOS 在普通开发签名下能否执行 Wine 所需的原生代码。将这两项实验分开，即使 macOS 尚有平台限制，也能在 Android 上独立验证地址转换的正确性。

| 平台 | 建议默认行为 | 验证目标 |
| --- | --- | --- |
| Android ARM64 | 保留现有恒等映射。新模式先限于开发构建的隔离测试 | 对照 4 KiB 与 16 KiB 设备，验证窗口模式与现有游戏行为一致 |
| macOS Apple Silicon | 优先保留经实测可用的原地址布局。受限环境先报告具体缺项 | 分别验证共享数据页重定位、x64 执行、WoW64 高地址窗口。每项独立判定 |
| iOS 与 iPadOS | 先提供地址模型和实例生命周期验证，暂不宣布游戏支持 | 验证同一宿主内两个 Windows 实例、可用地址空间、执行能力和资源回收 |

首版保留 Android 与 macOS 的多进程 Wine、现有 FEX、DXVK、DXMT 和宿主显示协议。iOS 可采用独立进程模型适配器。首版范围排除重新实现完整 Windows 内核、替换 CPU 翻译器以及更改系统安全设置。

**阅读指引**　[引导与 32 位窗口](#两个独立的地址问题) · [公共库接口](#umeshu-guest-的职责与接口) · [Wine 和 FEX](#如何接入-wine-和-fex) · [原生桥](#原生桥接的首批改造) · [iOS](#ios-扩展条件) · [验收计划](#分阶段实施与验收)

## 现有障碍与参考实现

本机 Apple M2 的 Wine 在创建首个线程数据时申请 `0x7FFE0000` 失败，返回 `0xC0000017`。此时尚未装载游戏。该错误证明固定映射失败，单靠错误码无法区分地址冲突、平台保留区域和其他内存限制。

[Wine 的启动顺序](upstream/wine/dlls/ntdll/unix/loader.c#L2018)决定了改造顺序。先执行 [virtual_alloc_first_thread_data](upstream/wine/dlls/ntdll/unix/virtual.c#L4615)，然后连接 wineserver，执行 [virtual_map_user_shared_data](upstream/wine/dlls/ntdll/unix/virtual.c#L5079)，再由 [init_startup_info](upstream/wine/dlls/ntdll/unix/env.c) 等逻辑处理实际映像。只调整后面的 `virtual_init_user_shared_data` 无法解决首次映射失败。

| 参考实现 | 值得复用的设计 | 适用边界 |
| --- | --- | --- |
| [Madeira 的 WoW64 设计](https://github.com/willfaust/Madeira/blob/c3f132ad8121a3b01b50bddd9be21e01ddfe21cd/docs/WOW64.md#L25-L51) | 每个 32 位 Windows 实例拥有独立地址窗口。Wine 和 FEX 从同一来源获取基址 | 面向 iOS 的单宿主进程模型。其 Wine 与 FEX 分支和 Umeshu 版本不同 |
| [Madeira 的共享数据页](https://github.com/willfaust/Madeira/blob/c3f132ad8121a3b01b50bddd9be21e01ddfe21cd/build/ntdll-unix/virtual_ios.c#L35143-L35186)及 [FEX 补丁](https://github.com/willfaust/Madeira/blob/c3f132ad8121a3b01b50bddd9be21e01ddfe21cd/build/fex-patches/0017-fexcore-kuser-rebase.patch#L52-L73) | 重定位共享页，翻译时优化可确定地址的读取 | 常量读取优化只覆盖部分指令。通用访存与原生 PE 访问仍须处理 |
| [MetalSharp 的 macOS 记录](https://github.com/metalsharp/MetalSharp-Wine/blob/main/docs/STATUS.md#L34-L61) | 分别调查低地址、x18、宿主页和代码执行条件；本仓实验 Wine 复用其 `-Wl,-platform_version,macos,26.4,12.0` 链接兼容设置以在普通签名下保留 `x18` | 其 32 位方案仍使用 Apple 授权，不能据此直接推断普通签名下的全场景支持（Umeshu 实验版 32 位改由高地址窗口与重定位共享页承载） |
| [Hitode 的寄存器和窗口约束](https://github.com/hitode-project/hitode/blob/master/docs/spec/a64.md#L246-L255) | 保留客体寄存器语义，在访存时引入基址 | 自研 JIT 的寄存器分配不能照搬到 FEX |

以上属于源码依据。正式采用外部实现前应核对具体提交、许可证、作者署名与补丁依赖。优先沿用本仓的 Wine 分支和 [FEX 固定版本](upstream/versions.toml#L31-L36)。

## 交叉评审与取舍

两轮 Neon XHigh 反方评审与 Wine、原生桥源码审查围绕以下分歧展开。下表区分设计选择和仍需实验确认的假设。

| 问题 | 选择及原因 | 需要推翻该选择的证据 |
| --- | --- | --- |
| 是否统一启用偏移 | Android 默认保留恒等映射，共享区间检查。测试时才强制高地址 | 恒等版本热循环出现额外指令或复制，需改为独立编译特化 |
| 跨进程是否要求同一基址 | 接受不同 B。共享对象按节与偏移识别，目标进程负责地址解释 | 发现无法转换的共享裸指针或要求相同宿主地址的操作，暂停该操作并单独设计 |
| TEB64 和 TEB32 是否要拆开 | 先检验现有成对布局及相对偏移契约，避免全面改动原生线程 ABI | 宿主页权限冲突、原生数据被错误暴露或相对偏移溢出时，改测分区布局 |
| 能否只修正 FEX | 同步覆盖原生 PE、内存查询、跨进程读写和原生桥 | 任一入口仍把高地址截断或把客体值当作原生指针，禁止启用该模式 |

## 两个独立的地址问题

### 原生启动和 x64 共享数据页

Windows 代码可以从固定地址 `K = 0x7FFE0000` 读取 `KUSER_SHARED_DATA`，其中包含持续更新的时间与处理器信息。原生启动层先选择一个可用的只读宿主视图 `S`。允许时取 `S = K`。受限时由 Wine 在合法的高地址保留一段空间，连接 wineserver 后映射原来的共享节，保留原有更新者。所有别名都引用同一份数据。

原生 ARM64 PE、Unix 侧 Wine 和 FEX 翻译出的 x64 指令需要分别处理。原生访问点至少包括 [ntdll](upstream/wine/dlls/ntdll/thread.c)、[kernelbase 的内存管理](upstream/wine/dlls/kernelbase/memory.c)、[同步](upstream/wine/dlls/kernelbase/sync.c)、[kernel32](upstream/wine/dlls/kernel32/process.c) 与 [win32u](upstream/wine/dlls/win32u/message.c)。它们应通过启动时初始化的内部访问器取得 `S`，并验证首次使用早于常规 DLL 初始化的情形。

x64 继续使用原有地址语义，仅对经过登记的特殊区间转换。访问完全落在共享页内时，宿主地址为 `S + (G - K)`。先验证常量、寄存器间接、非自然边界、向量、跨页和只读异常，再优化常量访问。跨界访问依照指令及相邻页权限处理，禁止将整个请求拼接到宿主页的空余部分。原生 ARM64EC 代码中仍有硬编码地址时，单靠 FEX 无法覆盖，应报告具体模块并暂停该配置的发布。

同一分类规则还要覆盖把 K 作为参数传入原生 DLL、`NtQueryVirtualMemory`、远程读取及写入。按客体地址查询应得到该页的客体范围与只读属性，内部 S 不能作为第二个 Windows 映射泄露。以 4 KiB 客体页为例，从 `0x7FFE0FFF` 开始读取 16 字节时，只有首字节位于共享页。还需测从 K 之前跨入、页末原子操作及写入拒绝。不能用相邻宿主字节补齐请求。

这项设计只解决指定区间。x64 低基址映像、显式低地址分配、无重定位表的 PE 和依赖低地址的启动器需另行测试。首版遇到无法满足的映射要求时保留 Windows 错误，避免把任意地址都解释成共享页别名。

### x86 的 4 GiB 地址窗口

客体地址指 Windows 程序观察到的地址，宿主地址指原生代码实际访问的地址。对每个 WoW64 进程，Wine 在首次选择 32 位映像地址之前确定窗口基址 `B`。恒等模式取 `B = 0`，沿用现有分配器。窗口模式独占一段基址为 4 GiB 整数倍的连续虚拟空间 `[B, B + 2³²)`，按需提交内存。预留虚拟空间和分配等量物理内存是两个概念。

```text
Windows x86 地址 G          0x00400000       0x7FFE0000
                                  │                │
窗口基址 B = 0x1000000000          │                │
                                  ▼                ▼
宿主地址 H = B + G          0x1000400000     0x107FFE0000
                                                │
                                     同一共享节的只读视图
```

`B + K` 必须在首个 32 位 TEB、栈和高地址优先分配之前保留。原生视图 `S` 与此视图共享同一节。x86 通过窗口寻址后不再套用 x64 特殊区间规则。4 GiB 是容器容量，进程可用范围仍按映像的 Large Address Aware 标志和 [Wine 的地址上限](upstream/wine/dlls/ntdll/unix/virtual.c#L4508)计算。保留低地址禁用区、系统保留区和页保护。

`B` 在地址空间存活期间固定。窗口无法完整预留时返回资源错误，释放本次预留。禁止覆盖既有映射、运行中迁移窗口或在同一进程内临时退回恒等模式。64 位启动器启动 32 位子进程时，由子进程依据实际映像独立选择。

## umeshu-guest 的职责与接口

建议首版采用 **无运行时依赖的 Rust 参考实现、进程内 C 内联头文件、同一套测试向量**。FEX 生成的访存指令遵循相同规则。游戏每次读写均调用 Rust 动态库会增加调用成本，也会使 ntdll 的早期初始化依赖新的加载顺序。

```text
crates/umeshu-guest/                 提案目录
    src/lib.rs                      no_std 地址类型、检查与参考运算
    include/umeshu_guest.h          固定宽度进程内 ABI 和内联运算
    tests/                          Rust、C、C++ 差分与布局测试
    tests/vectors/                  共享边界、错误和异常样本
```

| 组件 | 负责 | 约束 |
| --- | --- | --- |
| `umeshu-guest` | 地址域、转换、区间界限、结果类型、ABI 版本 | 纯运算，无进程全局基址、线程、系统调用、内存分配或信号处理器 |
| Wine ntdll | 主映像识别、虚拟地址预留、映射、保护、释放、查询接口 | 每个 Windows 进程只有一个权威布局，按实例持有 |
| Wine WoW64 与 Unix 桥 | 按调用签名转换指针、嵌套结构、异常和返回值 | 只在明确的边界转换一次 |
| FEX | 取指、访存、系统调用、代码缓存与失效 | 热代码按执行模式特化，不为恒等模式增加逐次查表 |
| `umeshu-launch`、平台宿主 | 选择允许的策略并展示实际结果 | 配置仅表达意图，不能指定宿主基址 |
| `umeshu-protocol` | 跨进程消息、结构化诊断及版本 | 继续作为唯一跨进程协议来源 |

### 进程内布局

建议 `GuestLayoutV1` 显式包含 `abi_version`、`struct_size`、进程实例标识和代次、客体位数、32 位映射模式、`base`、客体地址上限的后一地址、共享页视图、宿主页大小、Windows 页大小及分配单位。地址和长度字段采用固定宽度无符号整数，32 位上限的后一地址需要 64 位表示。使用显式填充，覆盖 i386、ARM64、ARM64EC 和 x64 的大小及偏移断言。

Wine 在引导时先建立原生共享页状态，确认客体架构后一次性发布完整、只读的布局快照。建议提供带版本的 Wine 私有查询，由 FEX 和 Unix 桥在初始化时取得。启动顺序应避开经尚未初始化的 FEX 查询自身布局的循环依赖。宿主地址仅交给同一进程内的可信原生组件。高地址模式下如果查询缺失、版本冲突或代次过期，停止该实例并报告原因。旧组件只允许使用确认过的恒等配置。

以 `umeshu-guest` 头文件为 C ABI 源头。Wine fork 维护同版本镜像并校验字节一致性，FEX 通过构建脚本引入相同头文件及 [有序补丁](upstream/fex/patches/)。Rust、C 与 JIT 共享固定测试向量，避免三种实现随时间产生差异。[macOS](.github/workflows/release.yml#L731) 和 [Android](.github/workflows/release.yml#L810) 的 FEX 缓存键应纳入头文件与生成配置摘要。两端构建时核对 Wine、FEX、DXMT 和 DXVK 的布局 ABI，故意混用旧 DLL 验证拒绝行为。

### 规则与反例

| 接口草案 | 用途 | 必须检查的反例 |
| --- | --- | --- |
| `decode_span32(layout, g, len)` | 非空、连续的客体字节区间转换为本地宿主地址 | `g = 0xfffffff0, len = 32` 越界。使用减法判界并检查基址加法 |
| `encode_span32(layout, h, len)` | 从同一实例中还原客体地址 | 调用方先验证实例和代次，函数再排除窗口外地址及尾部越界 |
| `translate_limit32(layout, limit)` | 处理分配上限、下限和边界 | `ZeroBits`、空地址、最高包含地址和区间末端各自有语义 |
| `classify_shared_access(layout, g, len, op)` | 对 x64 共享页访问分类 | 区分普通内存、页内读取、跨界和写保护异常 |

两个独立进程可以拥有数值相同的 H。地址运算无法识别指针来源，必须从调用上下文取得实例和代次。拿到客体区间后先检查 `g < end`、`len <= end - g`，再检查 `B + g` 及其末端是否可表示。逆向转换先验证 `h >= B`，再做减法和相同的区间检查。最后才收窄为 32 位。

空指针参数保持 NULL。CPU 对地址零的读写仍要产生正确的访问异常。零长度、可选指针、伪句柄和特殊哨兵由调用接口解释。句柄、计数、偏移、标志和文件描述符保留原数值。地址范围合法只说明算术可表示。映射存在性、读写权限、对象生存期和访问并发由 Wine 或所属桥接组件保证。

举例来说，[NtAllocateVirtualMemory 的 WoW64 实现](upstream/wine/dlls/wow64/virtual.c)中，`addr32` 和 `size32` 是调用者内存中的输入输出槽，`*addr32` 表示目标进程地址，`*size32` 是长度。跨进程时，由目标实例在自身上下文完成转换与分配，返回客体地址后再写入调用者的槽。跨进程传递进程句柄、客体地址和操作参数，禁止在本地解引用远端宿主指针。需同时覆盖混合位数调试器、共享节、跨进程读写、地址查询与进程退出竞态。

## 如何接入 Wine 和 FEX

### 地址空间生命周期

```text
创建 Windows 实例
    → 保留原生共享页视图，连接 wineserver 并映射共享节
    → 识别真实 PE 架构，选择并预留客体布局
    → 映射映像、共享页别名和线程环境，发布布局
    → 初始化 FEX 与原生桥，核对布局版本和所属实例
    → 运行
    → 停止新回调，等待在途调用，失效代码缓存，释放地址空间
```

**多进程无需相同的 B。** 共享对象由节身份、偏移和长度确定。进程 A 和 B 可以把同一个节映射到不同的宿主地址。Windows 要求固定客体地址时，各进程在自己的窗口内满足该要求。对跨进程地址操作，必须先核实请求属于调用者还是目标进程。现有 Wine 内部使用宿主地址的服务接口由目标适配层衔接，避免重复转换。实例标识和代次随异步任务保存，防止 PID 重用或窗口重新分配后旧任务写入新实例。

**映像选址与 PE 重定位分开计算。** 建议在 [virtual_map_main_module](upstream/wine/dlls/ntdll/unix/virtual.c#L4270) 取得映像信息后、调用 `load_builtin` 或 `virtual_map_image` 前完成首次窗口预留。保持现有 32 位主映像选址上限的客体语义。重定位差值为实际客体映像基址减去 PE 首选客体基址，计算时排除 B。首选地址和实际客体地址均为 `0x00400000` 时，重定位差值为零，宿主映射到高地址也无需因此修改 PE 内容。把无重定位表的 x86 样本加入首批测试。

Wine 保有预留区的唯一管理权。应将新区域接入其空闲区、映像视图、提交与释放记录。不能在独立分配器中先占满空间，再让 Wine 把整段识别为冲突。初次启动、子进程启动、服务进程和跨位数重启都需覆盖。失败时逆序释放本次资源，在新实例重新选择策略。

### 访问规则必须落实到指令和 ABI

| 检查位置 | 设计要求 |
| --- | --- |
| [Wine WoW64 指针辅助函数](upstream/wine/dlls/wow64/wow64_private.h)与 [虚拟内存系统调用](upstream/wine/dlls/wow64/virtual.c) | 区分地址、句柄、用户缓冲区和目标地址范围。审计结构数组及输出参数。避免全局替换 `ULongToPtr` |
| [Wine 线程分配](upstream/wine/dlls/ntdll/unix/virtual.c#L4658)及 FEX `GetWowTEB` | 保留 TEB64 与 TEB32 的有符号相对偏移。原生线程读宿主 TEB，客体 FS、PEB32、TEB32、自指针、栈、映像基址和系统调用跳板保存客体值 |
| FEX `Source/Windows/WOW64/Module.cpp` | 在 `BTCpuProcessInit` 前置布局校验。`HandleSyscallImpl` 从客体 ESP 读取返回地址和参数块前先转换，EIP 与 ESP 回写仍使用客体值。Unix 调用外层块在交给桥之前转换一次 |
| FEX `FEXCore/Source/Interface/Core/Addressing.cpp` 与 `JIT/MemoryOps.cpp` | 先按 x86 位宽及段基址求有效地址，在真正取指或访存时引入 B。保持 LEA、地址比较和整数运算语义。区分客体内存与翻译器自身的状态访问 |
| FEX 原子、向量、字符串和代码缓存 | 覆盖跨页读写、带锁指令、重复字符串、访存异常与自修改代码。缓存按实例、执行模式和客体 PC 区分。含有 B 或 S 的编译结果不得跨布局复用 |
| Wine 异常与调试 | 使用既有异常分派，向 x86 暴露客体异常地址、访存地址和寄存器。原生异常保留原域。禁止额外安装进程级信号处理器 |

[Wine 的 TEB 分配](upstream/wine/dlls/ntdll/unix/virtual.c#L4658)和 [FEX 的段寄存器初始化](https://github.com/FEX-Emu/FEX/blob/4f9c1f1e36443d22d7655477e34f51b95b685bf1/Source/Windows/WOW64/Module.cpp#L224-L229) 必须配套修改。优先验证成对 TEB 分配，校验 `WowTebOffset` 可以用有符号 32 位表示。FEX 取得宿主 TEB32 后先逆向编码，再设置 GDT 和 `fs_cached`。测试主线程、新线程和嵌套回调读取 `FS:[0x18]`、`FS:[0x30]`，验证均返回当前实例的客体值。

当前 TEB 分配块按 16 项分配，首块还放置 PEB。应以超过 16 个并发线程触发新块分配，在开启和关闭大地址支持两种情况下测量实际相对偏移，不能假定线程数量本身会导致溢出。另用合成布局覆盖有符号 32 位边界。16 KiB 宿主页上，优先让权限不同的原生数据和客体数据使用独立宿主页。如果分区后破坏 Windows 可见的结构关系或现有 WoW64 代码的相对寻址，必须先审计所有使用者，不能只修改 FEX 的 `GetWowTEB`。

对应的 FEX 源码以 [WoW64 模块](https://github.com/FEX-Emu/FEX/blob/4f9c1f1e36443d22d7655477e34f51b95b685bf1/Source/Windows/WOW64/Module.cpp#L489-L518)和 [地址运算](https://github.com/FEX-Emu/FEX/blob/4f9c1f1e36443d22d7655477e34f51b95b685bf1/FEXCore/Source/Interface/Core/Addressing.cpp)为审计起点。首个原型从实例上下文读取 B，先保证正确性。是否保留专用 ARM64 寄存器应由寄存器分配、ABI 审查与实测决定。

### 页保护与执行环境

地址平移无法消除 4 KiB 与 16 KiB 的页大小差异。布局应记录实际宿主页大小，Windows 页大小和分配单位分别建模。[Windows 的保留与提交规则](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc)和 [Android 的 16 KiB 页说明](https://developer.android.com/guide/practices/page-sizes)是验收依据。

[当前 Wine 的 get_host_page_vprot](upstream/wine/dlls/ntdll/unix/virtual.c#L999)聚合一个宿主页内各子页权限。举例来说，同一 16 KiB 宿主页内的四个 4 KiB 客体页分别为只读、可写、禁用和保护页。只汇总权限会使硬件无法区分这些访问。建议复用 Wine 的客体页记录，统一权限的整页使用硬件检查，混合页由 FEX 执行显式子页检查。保护改变需同步失效旧翻译和访问缓存，保留原子操作与保护页首次触发语义。

混合页原型应让所有访问者观察同一版本的权限。内存保护更新先阻止新的旧版本访问，等待在途访问到达安全点，更新子页记录和宿主保护，失效受影响的代码与缓存后恢复执行。测试一条线程反复切换保护，另一条执行热循环读取和原生桥调用，验证保护变更返回后不会沿用旧权限。只在访问前比较一次版本号不足以保证检查与使用之间的安全性。避免持有 Wine 虚拟内存锁等待会反向进入 Wine 的回调。

原生 PE、系统库与设备驱动可能在 FEX 之外访问这些页。允许复制时采用经检查的临时缓冲区。要求共享别名、长期映射或原子性的操作必须具备等价实现，否则拒绝对应模式。共享数据页及相邻保留区要按宿主页隔离，禁止把剩余字节当成可访问的客体页。

macOS 同时需要独立验证 **x18 与线程环境、JIT 和代码页权限、系统库调用前后的状态恢复**。[Apple ARM64 ABI](https://developer.apple.com/documentation/xcode/writing-arm64-code-for-apple-platforms)为平台保留 x18。当前 [Wine 的 ARM64 线程代码](upstream/wine/dlls/ntdll/unix/signal_arm64.c)以及 FEX 的 Windows 分派器使用相关约定。如果原生线程无法可靠恢复 TEB，应先停止该配置的游戏执行实验。共享页重定位本身不授予额外系统能力。

## 原生桥接的首批改造

以 32 位 D3D9 游戏为第一个完整样本。高地址模式下，所有从 PE 到 Unix 的桥都需要逐项说明指针、长度、方向、所属实例和有效期。未审计的入口应在此模式下明确拒绝，保留恒等模式现有行为。

| 边界 | 现有证据与处理方式 |
| --- | --- |
| DXVK 与 DXMT | [DXVK 的 D3D9 锁定](crates/umeshu-dxvk/unix/backend_d3d9_dxvk.cpp)有只检查首地址的分支，[DXMT 的 fitsGuestAddress](crates/umeshu-dxmt/unix/backend_iface.hpp)检查完整低位范围。两者改用同一逆向区间规则。能表示且生命周期有效才返回客体指针，否则使用窗口内中转缓冲，保持 Lock、Unlock、只读与回写语义 |
| x86 原生代理与 PE 备选 | [DXMT Unix 分派表](crates/umeshu-dxmt/unix/unix_dispatch.cpp)需保留调用来源。[着色器字节码](crates/umeshu-dxmt/unix/backend_d3d9_dxmt.cpp)是待转换指针，HWND 是句柄。还需独立审计 [WineMetal 的 WoW64 表](upstream/dxmt/src/winemetal/unix/winemetal_unix.c)和 Wine Vulkan 的 [生成器](upstream/wine/dlls/winevulkan/make_vulkan) |
| OpenGL | [wow64_map_buffer](upstream/wine/dlls/opengl32/unix_wgl.c)的持久映射与解除映射需成对验证。顶点参数在绑定 VBO 时代表偏移，未绑定时可能是客体指针。Android EGL 和 macOS CGL 保留各自呈现方式 |
| 音频 | [AAudio](upstream/wine/dlls/wineaaudio.drv/aaudio.c) 和 [CoreAudio](upstream/wine/dlls/winecoreaudio.drv/coreaudio.c) 区分输出槽地址和返回的音频缓冲地址。在创建音频流时完成映射或预分配，实时回调只处理有效的宿主指针 |
| 视频与异步调用 | [wg_sample 数据](upstream/wine/dlls/winegstreamer/umeshu_media_unix.c)需验证外层结构和内嵌的 `data`，分别按输入长度、输出容量、行距检查。保留不透明对象标识，直到回调结束才允许回收关联映射 |

例如，D3D9 的 `Lock` 在窗口外得到一块 GPU 可见内存时，不能截断地址返回。如果可中转，PE 在客体窗口内准备缓冲，Unix 桥解码该缓冲并根据锁标志复制，解锁时只回写有效区域。长期保留指针的调用需持有资源引用，不能只依靠地址落在窗口内。宿主控制消息继续使用现有句柄、共享内存槽位和代次。

## iOS 扩展条件

把布局绑定到 **Windows 进程实例**，而非宿主 PID 或单个线程。Android 与 macOS 可以先实现一个宿主进程对应一个实例。iOS 研究版需要允许同一个宿主进程拥有多个实例，线程局部状态仅缓存当前上下文，跨线程回调显式携带所属实例。两个实例可以拥有相同的客体 PC 和完全不同的代码与内存。

建议在 macOS 原生测试程序中同时创建 A、B 两个模拟实例。在相同客体地址填入不同数据，交错执行回调，销毁 A 后重用其地址窗口，验证旧回调被拒绝且 B 的图像和音频保持正常。这能验证实例隔离规则，无法替代 iOS 真机的应用生命周期测试。

iOS 另需处理 Wine 服务与进程模型、静态模块装载、执行权限、前后台切换、内存压力和图形呈现。详见 [Apple 的运行时约束](https://support.apple.com/guide/security/sec15bfe098e/web)。取得可用执行条件前，只开展纯地址运算、实例隔离和原生组件测试。窗口预留失败时报告资源不足，不在游戏运行中缩减地址空间。

## 分阶段实施与验收

**第一批合并范围**建议仅包含公共库、构建接入及独立 C 和 Rust 测试。先在同一测试进程中分配两个窗口，模拟同一调用的栈参数、嵌套指针、只读共享页和回调释放。用真实的 D3D9 着色器参数块验证兼容性。没有运行 FEX 的结果只计入契约测试。随后单独提交 Wine 映射与查询、FEX 翻译、各类原生桥和平台启用策略，每一步默认关闭试验模式。

建议将 A、B 两组实验并行，分别判断地址转换和 Apple 运行环境是否可行。A 组通过可独立合入测试工具，B 组受阻时仍能继续 Android 验证。每个阶段保留相同输入下的基线、实际布局、系统版本、页大小和失败阶段。

| 阶段 | 交付范围 | 通过条件 |
| --- | --- | --- |
| A1 公共契约 | `umeshu-guest`、C ABI、Rust 参考实现和边界样本 | 两种基址、两个实例、32 位上界、空值、反向编码和溢出结果一致。C、C++ 与 Rust 字段偏移一致 |
| A2 Android 差分 | Wine 预留窗口，FEX 取指与访存，WoW64 基础系统调用 | 同一份 x86 PE 在恒等和强制窗口模式下读写内存、查询时间、创建线程、输出固定文本并以 42 退出。另有 x64 启动 x86 子进程测试 |
| B1 macOS 能力验证 | 保持普通开发签名，分别记录 x18、宿主页大小、合法代码执行和共享节别名能力 | 先区分平台保留区和普通映射冲突。每个线程经系统调用、回调和上下文切换后仍能找到正确 TEB。共享页两个视图读取同一时间源且时间持续推进。缺项按环境受阻处理 |
| B2 macOS 引导与 x64 | Unix 和原生 PE 共享页访问器，FEX x64 区间处理 | 新建隔离前缀的 `wineboot -i` 成功，x64 PE 常量和动态地址读取均通过，越界和写保护返回预期异常 |
| C1 两端 WoW64 | 合并 A、B 的验证结果，覆盖 TEB、堆栈、共享节、异常和进程间操作 | 两个不同 B 的进程能共享指定页面，其他区域相互隔离。句柄、地址查询、线程和异常回调符合基线 |
| C2 游戏与原生桥 | DXMT、DXVK、WineMetal、OpenGL、音频和视频 | 真实 x86 和 x64 探针验证像素、输入、音频数据及退出。再以 `sislove` 私有副本验证 D3D9 首帧、交互和存档重载 |
| D iOS 可行性 | 多实例测试宿主与 iOS 独立适配评估 | 先通过实例隔离及回收。具备真机执行条件后再验证 PE、图形、后台恢复和内存压力 |

### 最小回归集合

| 输入 | 期待结果 |
| --- | --- |
| `B=0`、`B=0x1000000000`，同一 `G=0x00400000` | 分别得到 `0x00400000`、`0x1000400000`，逆变换均还原原值 |
| 容器上界为 2³²，`G=0xfffffff0`，长度分别为 16、32 | 仅前者通过容器算术检查。实际映射和 Windows 地址上限另行校验 |
| 共享页常量读取、寄存器计算读取、原生 PE 读取 | 同一时间源，数值随时间推进。写入得到预期访问异常 |
| 16 KiB 宿主页包含四种 4 KiB 权限 | 查询和实际读写一致，跨界指令的异常位置和副作用符合 Windows 参考样本 |
| A 读取 B 的同址内存，B 退出后地址被 C 重新使用 | 首次读取 B 的内容，旧请求无法读取 C |
| 资源映射首地址有效但尾部越界，或调用结束后回调迟到 | 明确拒绝或按接口采用中转，绝不截断指针或访问失效资源 |
| Android 恒等构建与启用新功能后的恒等模式 | 同机同场景比较启动耗时、帧时间中位数与 P95、驻留内存、音频欠载、缓冲复制字节及代码缓存失效次数 |

先使用 [现有 PE 探针](tests/pe-probe)、[诊断探针](tests/diagnostic-probe)、[图形探针](tests/dxvk-probe) 和 [WGL 场景](tests/scenarios/wgl_swap_x86.json)。新增地址探针建议独立放在 `tests/guest-probe/`，将其接入 [场景执行器](tools/scenarios/README.md)。同设备交替运行旧版与候选版，分开记录冷启动和缓存预热结果。根据基线波动给出性能容限，发布前固定阈值。禁止在游戏原目录生成测试文件。

### 诊断和启用策略

优先复用 [现有诊断类型 16](crates/umeshu-protocol/include/umeshu_diagnostic.h) 与 [宿主解码器](crates/umeshu-host/src/diagnostic_wire.rs)，保留原始 NTSTATUS 和失败的客体地址。建议增加可区分的原因，包括共享页映射失败、窗口预留失败、布局版本冲突、客体区间越界、宿主页保护能力不足、原生线程 ABI 不满足要求。普通游戏访问异常继续使用现有 Windows 异常语义，避免把每次可恢复的异常都记录成宿主致命错误。

宿主报告分别列出请求模式、实际模式、客体架构、宿主页大小和失败阶段。默认导出省略实际宿主基址。新增数据报字段时遵循 [协议规范](docs/dev/protocol-and-inproc.md)，Rust、C 及 Wine 镜像同步更新。进程内布局 ABI 与跨进程诊断协议独立版本化。

建议分开记录 `guest32_mode = identity | window` 与 `shared_data_mode = fixed | relocated`。32 位字段在纯 x64 进程中省略。只有经过能力验证和测试的组合才允许启动。特意在 Android 上测试 `window + fixed`，在此基础上再测试 `window + relocated`，这样可以区分两类故障。需要低地址视图的恒等 x86 配置必须确实映射 K。

首版只允许开发构建显式选择试验模式。正式默认行为保持原样。在 [宿主验证](docs/dev/workflow.md) 中加入公共转换测试，再分别运行 `python3 tools/verify.py wine` 和真实设备场景。只有实际执行并满足断言的场景计为 `passed`。缺执行条件记为 `blocked`，同时保存底层命令的真实退出码。模拟宿主的 GPU 测试不能替代 Windows 进程验收。回退时关闭试验策略并创建新进程，保留用户存档和原有设置。
