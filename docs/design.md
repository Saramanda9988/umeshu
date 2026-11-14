# Umeshu：移动端 Galgame & 轻量 Unity 游戏运行时设计

> **目标定位**：以 **Android** 为平台，**执行底座复用上游**（Wine、FEX-Emu、DXVK），**设备层与宿主层自研**（显示、呈现、音频、同步、时钟调控、生命周期），做出接近 Hitode 的“选文件夹 → 开始 → 玩”的体验和功耗表现，同时支持 32 位与 64 位游戏。
>
> - **核心场景 1**：直接运行 32 位 Windows 视觉小说（Galgame）原版 `.exe` 及汉化补丁。
> - **核心场景 2**：运行 64 位轻量 Unity 游戏（2D/2.5D AVG、Live2D/Spine 演出向独立游戏）。
> - **目标硬件**：搭载 **骁龙 8 Gen 2 / 8 Gen 3**（Adreno 740 / 750）的 **小米 / Redmi 机型（HyperOS）**。只承诺这一范围能正常工作，其他机型不做适配与验证。
> - **明确不做**：其他 SoC 与厂商（含天玑 / Mali、华为及 HarmonyOS）、Direct3D 12、3A 游戏、桌面生产力软件、自研 x86 JIT；iOS 不进入当前路线图（见第 9 节）。

## 0. 范围收窄带来的简化

- **GPU 驱动统一为 Adreno 7xx**：可以选用 Mesa 的开源 Turnip 驱动随包分发（也可以继续用高通系统驱动，二选一在 Phase 0 决定，见 4.3）。若选用 Turnip，BCn 纹理、几何着色器等 D3D11 所需特性都由驱动原生提供，跨厂商方案中的 BCn 软解与 Feature Level 兼容处理可以整体去掉。
- **内核与系统版本可控**：这两代机型的内核都是 4KB 页（16KB 页风险暂不相关），系统为 Android 13~15 上的 HyperOS。
- **测试矩阵小**：每代 1~2 台机型即可覆盖，兼容问题可以逐个复现。
- **代码不刻意绑死**：设备层仍按标准 Android / Vulkan 接口实现，以后扩展机型时不需要推倒重来，但扩展不在当前计划内。

---

## 1. 现有路线对比

| 路线代表 | 技术本质 | 32 位 Gal + 汉化补丁 | 64 位 Unity | 主要问题 |
| :--- | :--- | :--- | :--- | :--- |
| **引擎重实现**（Kirikiroid2、ONScripter、Aether 等） | 按引擎逆向/移植为原生代码 | 仅限已移植引擎；依赖 x86 DLL 的补丁不可用 | 不支持 | 每个引擎单独移植，冷门引擎与魔改引擎无法覆盖 |
| **Hitode** | 单进程：自研 x86→ARM64 JIT + 自研 NT 层 + 进程内 wineserver + Wine 11 原版 PE 模块 + 原生 DDraw/D3D9/音频/视频 | 设计上好，但项目处于早期，实际可运行的游戏有限 | 不支持（明确排除 x64、D3D10+、OpenGL） | 自研规模极大（Rust 约 38 万行），维护集中在少数人，长期可持续性不确定 |
| **Winlator 类容器** | proot + glibc rootfs + X11 + Box64/FEX + Wine + DXVK | 能跑，但编码、字体、解码器需手动配置 | 能跑，效果高度依赖 GPU 驱动 | 包体大、桌面式交互、按游戏调参、功耗高 |
| **本方案** | Bionic Wine + FEX + DXVK 作底座，自研 Android 设备层与宿主层 | 好（32 位系统 DLL 是 i386 PE，补丁可正常 Hook） | 支持（限定 Adreno 7xx） | 设备层自研工作量中等；功耗在部分游戏类型上不及 Hitode（见第 7 节） |

---

## 2. 设计原则

### 2.1 Hitode 的体验从哪里来

拆开 Hitode 的实现，它的优势来自几个相互独立的部分，**大部分与“自研 JIT”和“单进程”无关**：

| Hitode 的优势 | 实际依赖 | 本方案如何获得 |
| :--- | :--- | :--- |
| GDI/DDraw 只重绘变化区域，相同帧不提交 | 自己掌握图形前端与呈现链路 | **对齐**：自研 Android 显示驱动，直接使用 Wine 窗口表面已有的脏区记录（4.2） |
| 呈现链路不拷贝、按需超分、请求低刷新率 | 自己掌握宿主侧合成 | **对齐**：App 侧合成器 + `ASurfaceControl` 零拷贝（4.4） |
| 识别忙等循环、让出 CPU | 自研 JIT + 协作式调度器 | **近似**：在 Wine 的时钟/消息 API 与 FEX 的 RDTSC 处做忙等调控（4.5）；不做协作式调度 |
| 等待/同步开销低 | 进程内 wineserver + 进程内 ntsync | **对齐**：用户态 ntsync（共享内存 + futex），不需要内核驱动（4.6） |
| 音频统一混音与时钟 | 自研音频 | **对齐**：自研 AAudio 驱动（4.7） |
| D3D9 记录绘制命令、跳过相同帧的渲染 | 自研 D3D9 前端 | **不对齐**：使用 DXVK，只能在呈现层去重和限速（4.3） |
| 只依赖基础 GPU 特性，驱动兼容面广 | 自研图形前端 | **不需要**：目标硬件限定 Adreno 7xx，驱动可控 |
| 多个 Windows 进程共存于一个宿主进程；可在 iOS 运行 | 自研 JIT 的“每进程 4GB 内存窗口”模型 | **不需要**：Android 允许多进程，游戏放在独立原生进程中即可 |

### 2.2 为什么不自研 JIT

- **Wine 已经为 CPU 后端定义了标准接口**：32 位 WoW64 通过 `BTCpu*` 系列导出（`BTCpuSimulate`、`BTCpuGetContext`、`BTCpuNotifyMemoryDirty` 等）接入转译器，64 位 ARM64EC 同理。FEX 以 `libwow64fex.dll` / `libarm64ecfex.dll` 的形式实现了这些接口，**不需要修改 Wine**。
- **自研 JIT 换不来与成本相称的收益**：视觉小说的 CPU 负载很低，转译性能不是瓶颈；功耗的大头在图形、呈现和忙等，这些都可以在 JIT 之外解决。而一个正确的 x86-32 JIT（x87、SSE、自修改代码、异常、补丁兼容）就是 Hitode 体量的主要来源，x86-64 更大。
- **可持续性**：FEX 有长期稳定的维护与商业投入（Valve 在其 ARM 设备上采用 FEX），协议为 MIT。
- **保留替换空间**：因为接入点是标准接口，将来若需要替换转译器，可以直接替换这两个 DLL，不影响其余部分。Box64 的 WoW64 后端可作为对照测试的备选，成熟度需实测。
- **针对性改造走 FEX fork**：如 RDTSC 忙等调控（4.5）、TSO 按游戏配置，均以小补丁形式维护。

### 2.3 为什么不做真正的单进程

FEX 在 Wine 中使用“客户地址 = 宿主地址”的模型，因此：

- 两个 32 位 Windows 进程无法共存于同一个宿主进程（都要占用 `0x400000` 等固定地址）。
- 不能放进 App 进程：Android 的 Java 运行时（ART）为压缩引用把 Java 堆放在低 4GB，与 32 位游戏的地址空间重叠。

单进程在 Hitode 中主要服务于 iOS（禁止 `fork`）和统一的内存模型。在 Android 上，它带来的同步与呈现收益可以通过用户态 ntsync 和共享缓冲区获得，不必付出自研 JIT 的代价。

### 2.4 改动边界

- **Wine**：固定在某个稳定版本，补丁保持最小（Bionic 构建、忙等调控钩子、ntsync 后端切换）。自研驱动作为独立的 `dlls/*.drv` 维护，升级 Wine 时只需重新应用少量补丁。
- **FEX、DXVK、cnc-ddraw**：fork 后只加针对性补丁，定期合并上游。
- **自研代码集中在设备层与宿主层**，总规模预计在数万行量级，而不是数十万行。

---

## 3. 总体架构

```mermaid
flowchart TD
    subgraph App["App 进程（Kotlin + JNI）"]
        Lib["游戏库 / VNDB 刮削 / 导入"]
        Rules["指纹扫描与零配置规则"]
        Super["会话监管：启动、暂停、恢复、崩溃回收"]
        Comp["合成器：ASurfaceControl 零拷贝 / 按需超分 / 请求刷新率"]
        Input["手势 / 虚拟键盘 / IME"]
    end

    subgraph GameProc["游戏进程组（从 nativeLibraryDir exec）"]
        Server["wineserver"]
        subgraph Game["游戏进程"]
            CPU["FEX：WoW64（32 位）/ ARM64EC（64 位）"]
            Gov["忙等调控（Wine 时钟/消息 API + FEX RDTSC）"]
            G2D["GDI / cnc-ddraw（GDI 渲染器）"]
            G3D["DXVK（D3D9 / D3D11）"]
            Drv["自研显示驱动：窗口表面 + 脏区"]
            WSI["自研 Vulkan WSI 层：AHardwareBuffer 交换链<br/>相同帧去重 / 限速"]
            VkDrv["Adreno 7xx Vulkan 驱动<br/>（Turnip 或高通系统驱动）"]
            WSI --> VkDrv
            Aud["自研 AAudio 音频驱动"]
            G2D --> Drv
            G3D --> WSI
        end
        Sync["用户态 ntsync（共享内存 + futex）"]
        Game <--> Server
        Game <--> Sync
        Server <--> Sync
    end

    Lib --> Rules --> Super --> GameProc
    Drv -- "AHardwareBuffer + 脏区" --> Comp
    WSI -- "AHardwareBuffer + fence" --> Comp
    Input -- "输入事件" --> Drv
```

**进程模型**：

- 每个游戏会话是一组原生进程：`wineserver` + 游戏进程（必要时加上 Wine 的桌面进程）。启动器型游戏（`launcher.exe` 拉起 `game.exe`）由 Wine 正常创建子进程。
- 与 App 进程隔离：游戏崩溃不影响启动器，也不受 ART 地址空间影响。
- 可执行文件以 `lib*.so` 命名放进 `nativeLibraryDir`（targetSdk 29 起禁止 exec 数据目录中的文件）。
- 进程数保持在个位数，远低于 Android 12 起的幽灵进程上限（32 个）；会话期间以前台服务承载。
- HyperOS 的后台管控比原生 Android 更激进，需要引导用户把省电策略设为“无限制”；Phase 0 验证游戏进程组在前台长时间运行、切后台再返回时不会被系统回收。

---

## 4. 自研模块

### 4.1 会话监管与生命周期

- 启动：准备 prefix、写入规则生成的配置、exec 游戏进程组、建立与合成器/输入的 Unix socket。
- 切到后台：先通知音频驱动暂停流，再对整个进程组发 SIGSTOP；回到前台 SIGCONT。
- Surface 销毁与重建只影响 App 侧合成器，游戏侧交换链不感知。
- 崩溃回收：收集日志与最后一帧状态，生成匿名兼容性报告。
- Manifest：关闭 `allowNativeHeapPointerTagging`；原生库按 16KB 对齐打包。

### 4.2 Android 显示驱动（win32u 用户驱动）

- 以上游 `wineandroid.drv` 为起点改写（它的窗口与缓冲代理可复用，但不支持 Vulkan，跨进程模型也需重做）。
- 每个顶层窗口的表面放在 `AHardwareBuffer` 或共享内存中。GDI 软件绘制（dibdrv）在 win32u 的 Unix 侧以原生 ARM64 执行，Wine 的窗口表面会记录脏区（`window_surface` 的 bounds），驱动刷新时只提交脏区，**没有变化就不提交**。
- 不显示虚拟桌面与窗口边框；跟踪游戏主窗口，处理分辨率切换与全屏切换；向 App 报告窗口几何以做触控逆映射。
- DDraw 走 cnc-ddraw 的 GDI 渲染器，因此 GDI 与 DDraw 游戏都汇入同一条带脏区的路径。需要在 cnc-ddraw fork 中加入主表面脏区追踪，避免每次刷新都整屏 `StretchDIBits`。
- 同时负责 Vulkan 表面创建（`vkCreateWin32SurfaceKHR` 落到 4.3 的 WSI 层）与输入注入。

### 4.3 Vulkan WSI 层（D3D9 / D3D11 路径）

- 以 Vulkan layer 形式插在 DXVK 与系统驱动之间，交换链图像建在 `AHardwareBuffer` 上，连同 fence 通过 `AHardwareBuffer_sendHandleToUnixSocket` 交给 App。
- **相同帧去重**：对交换链图像做低成本的 GPU 摘要（降采样后哈希），相同则不提交给合成器，App 侧也就不做超分与合成。
- **限速**：连续相同帧或无输入一段时间后，在 Present 中阻塞到较低帧率（如 20~30fps）；任何输入或画面变化立即恢复。游戏本身仍会渲染每一帧，这是与 Hitode 的主要差距。
- **Vulkan 驱动选择**（Phase 0 决定）：

| | Mesa Turnip（随包分发） | 高通系统驱动 |
| :--- | :--- | :--- |
| D3D11 特性（BCn、几何着色器等） | 完整，DXVK 可直接使用 | 不暴露 BCn，需要在本层做 BCn 软解（CPU 解码如 `bcdec`，解为 RGBA8） |
| 与 `AHardwareBuffer` 的互操作 | 需验证：在游戏进程中直接加载 Turnip 时，能否导入/导出 AHB 并被系统合成器正确显示（含 UBWC 压缩布局） | 原生支持 |
| 功耗与稳定性 | 社区驱动，需实测功耗与长时间运行稳定性 | 厂商调优 |
| 维护 | 跟随 Mesa 版本，需要自行构建与回归 | 随系统更新，行为可能随 HyperOS 版本变化 |

  倾向 Turnip：它让 Unity 的 D3D11 路径不需要任何特性兜底。若 AHB 互操作无法解决，则退回系统驱动 + BCn 软解。

### 4.4 App 合成器

- 不开超分时，把收到的 `AHardwareBuffer` 直接用 `ASurfaceTransaction_setBuffer` 交给系统合成，缩放与居中由系统合成器完成，**没有额外 GPU 拷贝**。
- 开超分时，只在收到新帧（或新脏区）时执行一次超分 pass，静止画面不重复计算。默认 FSR1，可选 Anime4K / CuNNy。
- 通过 `ASurfaceTransaction_setFrameRate` 请求刷新率：静止时请求低刷新率，让屏幕降频；有动画或输入时恢复。HyperOS 有自己的按应用刷新率策略，可能覆盖应用的请求，需要在目标机型上实测效果。
- 通过 ADPF（`APerformanceHint`）报告每帧实际工作量，避免系统为短时负载拉高 CPU 频率。

### 4.5 忙等调控

老游戏常用忙等等待下一帧：反复调用 `timeGetTime` / `GetTickCount` / `QueryPerformanceCounter`，或循环 `PeekMessage` / `Sleep(0)`，空转占满一个核心。

- 在本方案的 Wine 构建中，为这些函数加入按线程统计：短时间内大量调用、期间没有任何阻塞操作（等待、Present、`Sleep(>0)`）时，判定为忙等，返回前短暂休眠（到下一个 1ms 计时点或下一次刷新）。返回的时间值始终是真实时间，游戏计时不受影响。
- 游戏静态链接的 `rdtsc` 忙等，在 FEX fork 的 RDTSC 处理中加入同样的调控。
- 有按键或触摸按住时关闭调控，保证输入响应。
- 这是对 Hitode 机器层忙等识别的近似，需要用测试游戏集逐步调参，防止误伤依赖精确计时的游戏。

### 4.6 用户态 ntsync

- Wine 11 的 ntdll 已经内置 ntsync 客户端，wineserver 也会通过 `/dev/ntsync` 创建同步对象；但 Android 内核没有这个驱动，于是所有等待都要往返 wineserver，CPU 与功耗开销明显。
- 用共享内存（memfd）+ futex 在用户态实现 ntsync 设备的接口语义，供 wineserver 与游戏进程共同使用，跨进程同样有效。对 Wine 的改动只限于把设备操作切到这个库。
- 难点在多对象 wait-all 的原子性与异常退出时的清理，需要按 Wine 的 ntsync 测试逐项验证。
- Phase 1 先用 Wine 默认的服务器同步（慢但正确），Phase 2 切换。

### 4.7 AAudio 音频驱动

- 实现 Wine 的 mmdevapi Unix 后端（规模约数千行，可参照 `winepulse.drv` 的结构）。DirectSound、waveOut、XAudio2 都经由 mmdevapi 落到这里。
- 视觉小说不需要低延迟，默认使用 `AAUDIO_PERFORMANCE_MODE_POWER_SAVING` 与较大缓冲，降低唤醒频率。
- MIDI 使用内置软件合成器（如 FluidSynth + 可再分发的 SoundFont）。

### 4.8 输入

- 手势：单指点按 = 左键，长按 = 按下拖动，双指点按 = 右键，竖向滑动 = 滚轮，三指点按 = 呼出键盘；点击时按住按钮约 100ms，照顾轮询按键状态的游戏。
- IME：把 Android 输入法桥接到 Wine 的 IMM32，支持日文 VN 常见的名字输入。

---

## 5. 复用的上游组件

| 组件 | 用途 | 改动 |
| :--- | :--- | :--- |
| **Wine 11**（Bionic 构建，可从 Winlator Bionic 分支、MiceWine 等起步） | Windows 用户态、新式 WoW64、ARM64EC | 少量补丁：Bionic 适配、忙等调控钩子、ntsync 后端切换、代码页设置 |
| **FEX-Emu** | x86 / x64 转译（`libwow64fex.dll` / `libarm64ecfex.dll`） | RDTSC 调控、按游戏 TSO 配置 |
| **DXVK** | D3D9 / D3D11 → Vulkan | 默认帧率上限；若使用高通系统驱动，配合 WSI 层的 BCn 软解 |
| **Mesa Turnip**（Adreno 7xx） | Vulkan 驱动（候选，见 4.3） | 自行构建、按版本回归 |
| **cnc-ddraw** | DirectDraw，使用 GDI 渲染器 | 主表面脏区追踪 |
| **GStreamer**（Android 官方构建 + gst-libav） | winegstreamer 的视频解码 | 硬解经 NDK `AMediaCodec` 接入 |
| **FSR1 / Anime4K / CuNNy** | 超分 | 移植到合成器 |

**32 位与 64 位**：

- 32 位：WoW64 + FEX。32 位进程中的 kernel32、user32 等是 i386 PE，由 FEX 转译执行，汉化补丁的 IAT Hook 与 Inline Hook 能正常工作。
- 64 位：ARM64EC + FEX。系统 DLL 是 ARM64EC 代码，Hook x64 系统函数头的补丁会失效；Unity 常见的翻译方案（BepInEx / XUnity.AutoTranslator）主要 Hook 托管代码，通常不受影响。
- **内存序（TSO）**：Unity 多线程下关掉 TSO 模拟可能偶发崩溃，开启有明显性能损失，按游戏配置，默认值由 Phase 0 实测决定。

**视频**：很多 VN 的视频走 CRI USM、Bink 或 Unity 内置 VP8 解码，不经过系统解码器，winegstreamer 只覆盖 DirectShow / Media Foundation 路径，按实际失败案例逐步补齐。

**存储**：读取 `/sdcard` 需要 `MANAGE_EXTERNAL_STORAGE`；否则通过 SAF 复制到私有目录。外部存储的 FUSE 层加上 Wine 的大小写不敏感查找会拖慢启动，大量小文件的游戏建议复制。

---

## 6. 零配置规则

| 游戏痛点 | 自动识别条件 | 启动器自动处理 |
| :--- | :--- | :--- |
| **Unity 启动崩溃 / 黑屏** | 存在 `UnityPlayer.dll` + `*_Data/` | 追加 `-force-d3d11`；选用 ARM64EC 配置；按游戏数据库设定 TSO |
| **启动哪个 exe** | 目录下多个 `.exe` | 排除安装器、卸载器、配置工具，剩余候选让用户确认一次并记住 |
| **日文/简中乱码** | PE 资源语言表、脚本文件编码特征、汉化补丁特征 | 设置 Wine 的 ACP/OEMCP（932 / 936），通过注册表与 Wine 补丁实现，不依赖 Bionic 的 `setlocale`（只支持 C 与 C.UTF-8） |
| **方块字 / 字体缺失** | 游戏请求 MS Gothic、MS Mincho、SimSun 等 | 内置开源的度量兼容替代字体，写入 `FontSubstitutes`；不内置微软专有字体 |
| **要求插入光盘** | 目录内含 `.iso` / `.cue` | 解包镜像到目录，盘符设为光驱类型并写入卷标与序列号；CD 音轨与驱动级光盘保护不支持 |
| **劫持型汉化补丁** | 目录内存在 `version.dll`、`winmm.dll`、`d3d9.dll` 等系统同名 DLL | 自动设置 `WINEDLLOVERRIDES=...=n,b` |

---

## 7. 功耗预期

| 游戏类型 | Hitode | 本方案 | 差距来源 |
| :--- | :--- | :--- | :--- |
| GDI / DDraw 老 Gal，阅读文本时 | 不绘制、不提交，CPU 基本空闲 | 无脏区则不提交、不合成；CPU 取决于游戏循环，由忙等调控压低 | 接近；忙等调控为启发式，个别游戏可能不如 Hitode |
| D3D9 引擎（如 krkrz），静止画面 | 跳过相同帧的渲染 | 游戏仍渲染，呈现层去重并限速到 20~30fps | GPU 功耗高于 Hitode |
| 64 位 Unity | 不支持 | 帧率上限 + 无输入限速 + 低刷新率请求 | — |
| 后台 | 暂停 | 进程组 SIGSTOP，零占用 | 相同 |

---

## 8. 主要风险

| 风险 | 影响 | 应对 |
| :--- | :--- | :--- |
| 跨进程呈现与所选 Vulkan 驱动的互操作 | 黑屏、卡顿、Surface 重建崩溃 | Phase 0 验证 Turnip 的 AHB 互操作；Phase 1 优先实现呈现链路 |
| HyperOS 系统策略 | 后台回收、刷新率请求被覆盖、温控降频 | 引导设置省电策略；在每个 HyperOS 大版本上回归 |
| 16KB 页内核 | 目标机型均为 4KB 页，当前不受影响；若将来扩展到新机型，FEX 需要上游支持 | 转译器通过标准接口接入，可替换 |
| 忙等调控误伤 | 依赖精确计时的游戏变慢或卡顿 | 保守阈值、输入时关闭、按游戏可关 |
| 用户态 ntsync 的正确性 | 死锁、等待异常 | 先用服务器同步；以 Wine 的 ntsync 测试为验收标准 |
| Wine 版本升级成本 | 补丁冲突 | 补丁最小化，自研驱动独立目录维护 |

---

## 9. iOS：不进入当前路线图

iOS 禁止 `fork/exec`、强制 16KB 页、限制 JIT 可执行内存。本方案依赖多进程、4KB 页（FEX）和 Vulkan（DXVK），三点在 iOS 上都不满足；在 iOS 上运行 Windows 程序需要的正是 Hitode 那样的单进程、自管内存窗口、自研 JIT 架构。

若将来需要 iOS，较现实的做法是把开源的原生引擎实现（krkr 系、ONScripter、Ren'Py 等）作为插件接入同一套启动器，与本方案的执行底座无关。注意部分引擎为 GPL-2.0-only，与 AGPLv3 不兼容。

---

## 10. 开源协议

Umeshu 作为独立仓库，与 LunaBox 一样以 **AGPL-3.0** 开源；LunaBox 移动端作为使用方接入。GPLv3 第 13 条允许 GPLv3 代码与 AGPLv3 代码合并，因此 Hitode（GPL-3.0）中可独立使用的部分（手势时序、导入、编码检测、超分 Shader 移植等）可以直接复用。GPL-2.0-only 的组件与 (A)GPLv3 不兼容，引入前需逐个确认。

| 组件 | 协议 |
| :--- | :--- |
| Wine | `LGPL-2.1-or-later` |
| FEX-Emu | `MIT` |
| DXVK | `zlib` |
| cnc-ddraw | `MIT` |
| GStreamer、FFmpeg、FluidSynth | `LGPL-2.1`（FFmpeg 不开启 `--enable-gpl`） |
| FSR1、Anime4K | `MIT` |
| Hitode | `GPL-3.0` |

---

## 11. 路线图

工期按 2~3 名有 Wine / Vulkan / Android NDK 经验的工程师估计。

### Phase 0：验证（约 2 周）

- 测试机：8 Gen 2 与 8 Gen 3 的小米 / Redmi 机型各一台（如 Xiaomi 13 / Redmi K60 Pro 与 Xiaomi 14 / Redmi K70 Pro）。
- 用现有的 Bionic Wine 工程运行约 20 款目标游戏（10 款带汉化补丁的老 Gal + 10 款 Unity），记录失败原因并统计分布。
- 对同样的游戏测量功耗与 CPU 占用，找出忙等型游戏，作为 4.5 的基准集。
- 驱动选型：分别用 Turnip 与高通系统驱动运行 Unity 样本，对比兼容性与功耗；验证 Turnip 与 `AHardwareBuffer` 的互操作。
- HyperOS：验证后台管控、刷新率请求、温控对长时间游玩的影响。
- 产出：失败原因分布、驱动选型结论、优先级清单、修正后的工期。

### Phase 1：核心链路（约 3~4 个月）

- 目标：在目标机型上，一款 32 位 Gal（带汉化补丁）和一款 64 位 Unity 游戏能从启动器直接全屏进入游戏，前后台切换正常。
- 交付：
  1. Bionic 下 Wine + FEX（WoW64 & ARM64EC）+ DXVK + cnc-ddraw 的可复现构建流水线。
  2. 会话监管与进程生命周期（4.1）。
  3. Android 显示驱动（4.2）与 Vulkan WSI 层的基本交换链（4.3）。
  4. App 合成器的零拷贝路径（4.4）。
  5. AAudio 音频驱动（4.7）与基础手势（4.8）。

### Phase 2：功耗与兼容（约 3~4 个月，之后持续）

- 功耗：脏区提交、相同帧去重与限速、忙等调控、低刷新率请求、ADPF、用户态 ntsync。以 Phase 0 的基准集量化效果。
- 兼容：按 Phase 0 的失败分布逐项修复（若选用高通系统驱动，含 BCn 软解）；视频管线；IME。
- 零配置规则库（第 6 节）。

### Phase 3：产品化

- 由 LunaBox 移动端接入 Umeshu：游戏库与 VNDB 刮削复用 LunaBox 现有能力；Umeshu 侧提供存档目录、分游戏配置与超分选项的接口。
- 匿名兼容性报告与规则库持续扩充。
