# 跨进程协议与进程内组件规范

> 最后更新：2027-01-01 11:37 +08:00
> 覆盖范围：`crates/umeshu-guest`、`crates/umeshu-protocol`、`crates/umeshu-sync`、`crates/umeshu-audio`、`crates/umeshu-midi`、`crates/umeshu-media`。
> 本文件只约束安全边界、ABI 同步与进程内铁律，文件落点见 [anchors.md](anchors.md)。

## 游戏进程内组件铁律（全局适用）

运行在游戏进程或 Wine Unix 侧的代码（`umeshu-sync`、`umeshu-audio`、`umeshu-midi`、`umeshu-media`、`umeshu_vk_loader`、Wine 驱动）直接与被转译的 Windows 游戏共享地址空间与线程，必须遵守以下边界：

- MUST NOT 安装或覆盖任何进程级信号处理器（如 `SIGSEGV`、`SIGBUS`、`SIGILL`、`SIGUSR*`），避免破坏 Wine/FEX 的异常处理与断点机制。
- MUST NOT 引入带独立异步运行时、重型初始化器或全局背景线程池的第三方依赖（例如禁止在进程内 crate 引入 `serde` / `serde_json` / `tokio` 等）。
- MUST NOT 让 Rust panic 跨 `extern "C"` 边界展开；所有 FFI 入口必须校验指针与参数边界并返回显式错误码。
- MUST 所有导出 C 接口的 crate 与其 `include/umeshu_*.h` 头文件保持严格同步，且由 `tests/` 中的 C 编译/布局校验测试覆盖。
- MUST 不暴露或依赖宿主 JavaVM / ART 状态；进程间通信一律通过受控的 Unix socket、文件描述符或 `umeshu-protocol` 消息完成。

## `umeshu-guest` 客体地址与进程内布局

**MUST** 保持 `no_std`、零外部依赖和纯地址运算。进程内布局独立于跨进程协议，宿主地址仅供同一进程内的原生组件使用。Rust、C 与 Wine 镜像遵循相同版本、宽度、字段偏移和区间规则。变更时同步更新共用样本与跨架构编译测试。

**MUST** 由实例所有者保证地址映射的有效期及访问权限。异步使用前核对当前实例与代次，在途访问结束后方可解除映射。指针转换须检查完整区间，句柄及偏移量保留原值。可选空指针和 CPU 零地址访问按各自契约处理。

## `umeshu-protocol`（跨进程线协议与结构化诊断通道）

- MUST 跨进程控制消息与结构化诊断数据报只在 `umeshu-protocol` 中定义，不得在宿主、Wine 驱动或图形后端侧私自追加未登记的线协议结构或魔数。
- MUST `crates/umeshu-protocol/src/{lib.rs,diagnostic.rs}` 与 `crates/umeshu-protocol/include/{umeshu_protocol.h,umeshu_diagnostic.h,umeshu_diagnostic_unix.h}` 逐字段、逐常量严格同步，不引入任何序列化运行时依赖；且 `upstream/wine` 中的三份镜像头文件（`dlls/wineandroid.drv/umeshu_protocol.h`、`include/wine/umeshu_diagnostic.h`、`include/wine/umeshu_diagnostic_unix.h`）必须与 `crates/umeshu-protocol/include/` 逐字节一致（由 `crates/umeshu-protocol/tests/c_handshake.rs` 强制校验）。
- MUST 线协议结构使用固定宽度整数与显式填充，确保 32/64 位与 C/Rust 布局完全一致，并由 `tests/c_handshake.rs` 与 `tests/handshake.c` 校验。
- MUST 任何不兼容的线协议布局、语义或常量改动都必须递增 `UMESHU_PROTOCOL_VERSION`（当前为 `2`）或 `UMESHU_DIAGNOSTIC_VERSION`（当前为 `1`）；兼容扩展既有保留位或可选特性时须验证旧客户端行为不受影响。
- MUST **可选逐帧释放协商（macOS v2 兼容扩展）**：仅当客户端在 `Handshake.client_role` 置位 `UMESHU_ROLE_FLAG_FRAME_RELEASE`（`0x80000000u`）且宿主在 `HandshakeAck.feature_flags` 授予 `UMESHU_FEATURE_FRAME_RELEASE`（`1u << 2`）时生效（`frame_release_negotiated`）；支持该特性的宿主须在角色分发前剥离该标志位。协商生效后，每次 `FRAME_PRESENT` 用 `frame_digest` 传递帧序号，宿主读取完成或丢弃后必回发 `UMESHU_MSG_SURFACE_ACK`（`state = UMESHU_SURFACE_ACK_FRAME_PRESENTED`，匹配 `window_id`、`surface_generation = generation`、`frame_number = frame_digest`，`status_code` 为 `0` 或负 errno）；未协商的 v2 会话保持原有摘要语义且不收额外 ack。
- MUST **独立结构化诊断通道（`UMESHU_DIAGNOSTIC_SOCKET`）**：独立于图形控制流和 `WINEDEBUG`，每条数据报固定 256 字节小端无指针 `umeshu_diagnostic` / `diagnostic::Record`（魔数 `UMESHU_DIAGNOSTIC_MAGIC = 0x47444D55` `"UMDG"`，版本 `1`，`Kind` `1..=19`，覆盖进程启停含完整 32 位 Windows 退出码、DLL 加载/初始化失败、缺导出、未处理异常、FailFast、FEX 断言与未实现函数经 `__wine_umeshu_fex_diagnostic`、错误弹窗、AAudio/CoreAudio、媒体解码、图形/呈现失败含 `HRESULT` 或 `UMESHU_DIAGNOSTIC_VK_RESULT`、窗口显示、音频统计、客体布局及地址空间故障。布局消息禁止附带宿主地址，逆向编码失败的 `guest_address_range` 事件须将地址字段置零）。Unix 生产端（`umeshu_diagnostic_unix.h`）以单次非阻塞 `SOCK_DGRAM | SOCK_CLOEXEC` + `sendto(..., MSG_DONTWAIT)` 发送，严禁继承描述符、安装信号处理器、持锁、堆分配或写日志；D3D 生产端辅助头文件（`umeshu_diagnostic_d3d.hpp`）对连续重复的 `(opcode, hr)` 故障去重且不干扰正常成功路径。

## `umeshu-sync`（用户态 `ntsync` 与共享内存定时器）

- MUST 零堆分配：运行路径禁止任何动态内存分配（仅依赖 `libc` 的原始系统调用与共享 `memfd` + futex）。
- MUST 不修改 Wine `server/protocol.def`，通过运行时 `dlopen("libumeshu_sync.so")` 接入 `wineserver` 与 `ntdll.so`；当前 C ABI 为 **v2**（`UMESHU_NTSYNC_ABI_VERSION = 2`）、共享内存布局为 **Arena v4**，要求 `wineserver`、`ntdll.so` 与 `libumeshu_sync.so` 来自同一次构建并由 `tests/timer_abi.{c,rs}` 校验布局。
- MUST 严守两级锁顺序（`Arena.lock` → 升序 `ObjectSlot.lock`），正确处理多对象原子等待（`WaitAll` / `WaitAny`）、互斥体持有者异常退出遗弃（`EOWNERDEAD`，含过期后仍须保留已交接的遗弃互斥体所有权）、共享内存一次性等待定时器（`KIND_TIMER` 按需到期、`SLOT_RECHECK` 防丢唤醒、与服务端周期/APC/绝对定时器的 `SERVER_OWNER` ↔ `LOCAL_ARMED` 原子交接）以及异常进程退出后的状态清理，不得产生跨会话死锁或句柄泄漏。
- MUST 遵循 Windows 一致的定时器精度边界：普通（非 `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`）非零相对等待定时器对齐至不早于 `now + delay` 的首个整毫秒（1.0 ms）单调时钟边界，忠实还原 Windows `timeBeginPeriod(1)` 下的 1 ms 系统时钟中断网格并合并同毫秒唤醒（`umeshu-sync` 本地快路径与 Wine `server/timer.c` 慢路径保持一致）；`0` 立即到期、绝对时间与 `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`（`NtCreateTimer2`）保持不对齐。
- MUST 保持环境变量开关契约：宿主机存在 `/dev/ntsync` 时默认优先使用内核驱动，`UMESHU_SYNC=0` 在 `wineserver` 与 `ntdll` 双侧严格生效并回退经典 wineserver 等待，`UMESHU_SYNC=1` 强制启用用户态实现。

## `umeshu-audio`（原生 DirectSound 音频处理）

- MUST 无额外运行时依赖（当前零外部 crate 依赖），仅提供确定性的原生混音、NEON 重采样与浮点归一化 C ABI。
- MUST 处理路径不得分配全局状态或破坏音频线程实时性；缓冲区长度、声道数与采样率边界必须校验。
- MUST 保持音频处理与 Android 音频输出驱动（`wineaaudio.drv`）解耦，`umeshu-audio` 本身保持桌面可测试。

## `umeshu-midi`（原生 SoundFont MIDI 合成）

- MUST 每个合成句柄独立持有其解码后的音色库与渲染上下文，句柄销毁时彻底释放，不依赖跨句柄共享可变全局状态。
- MUST 控制线程向音频渲染线程传递 MIDI 消息必须通过预分配有界无锁队列（`rtrb`），禁止在音频回调中阻塞等待锁。
- MUST 在 C ABI 边界捕获音色库解析等潜在 panic（对应 workspace `panic = "unwind"` 注释说明），防止损坏的 `.sf2`/`.sf3` 导致整个游戏进程崩溃。
- SHOULD 审慎评估音频回调路径上的分配风险（已知 `oxisynth = 0.1.0` 行为），升级或替换合成器前须验证实时性与许可兼容性。

## `umeshu-media`（原生视频解码与色彩转换）

- MUST 严格隔离 Android 平台解码代码（`#[cfg(target_os = "android")]` 下的 `AMediaCodec` / 零拷贝 AHB）与平台无关的码流解析、色彩空间转换（含 ARM64 NEON YUV420→RGBA32 快路径及标量桌面回退）与音频辅助模块，保证非 Android 部分可在桌面完整测试。
- MUST 保持与 Wine `winedmo` / `winegstreamer` Unix 桥接（`HAVE_UMESHU_MEDIA`）的 C ABI 契约稳定，不要求宿主引入完整 Android GStreamer 运行时。
- MUST 硬件解码或零拷贝路径不可用时向调用方返回清晰状态以便回退至裁剪版 FFmpeg 软件路径，不得静默输出花屏或泄露 AHB / MediaCodec 句柄。
