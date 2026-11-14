//! 用户态 ntsync：在共享内存（memfd）上用 futex 实现 Linux `/dev/ntsync` 的接口语义。
//!
//! Wine 11 的 ntdll 与 wineserver 已经通过 ntsync 设备管理同步对象，但 Android
//! 内核没有这个驱动，所有等待都要往返 wineserver。本 crate 以 C ABI 导出与设备
//! ioctl 对应的操作，链接进 wineserver 与 ntdll 的 Unix 侧，跨进程同样有效
//! （见设计文档 4.6）。
//!
//! 负责：信号量、互斥体、事件对象，单对象与多对象（wait-any / wait-all）等待，
//! 进程异常退出时的清理。
//! 不负责：对象命名、句柄与权限，这些仍由 wineserver 管理。
//!
//! 验收标准：Wine 的 ntsync 测试全部通过，行为与内核驱动一致。
//! 代码运行在 Wine 的 Unix 侧，可能处于信号上下文：不得分配内存，等待只能通过 futex。
