//! 与 `include/umeshu_sync.h` 一一对应的 C ABI 类型与常量。
//!
//! 结构体字段与 Linux `<linux/ntsync.h>` 的同名结构保持相同语义，便于 Wine 侧补丁
//! 只做“ioctl → 函数调用”的机械替换。任何改动都必须同步修改头文件。

/// 等待超时按 `CLOCK_REALTIME` 解释（默认 `CLOCK_MONOTONIC`）。
pub const WAIT_REALTIME: u32 = 0x1;
/// 单次等待最多的对象数（与内核 `NTSYNC_MAX_WAIT_COUNT` 相同）。
pub const MAX_WAIT_COUNT: usize = 64;
/// 同时挂接到一个 arena 的客户端进程上限。
pub const MAX_CLIENTS: usize = 32;
/// 一个 arena 内同时存活的同步对象上限（14 位索引 + 14 位代数 = 28 位正句柄）。
pub const MAX_OBJECTS: usize = 16384;
/// 同时处于阻塞等待中的线程上限（8 × 64 位活跃等待者位图）。
pub const MAX_WAITERS: usize = 512;
/// C ABI 版本号。
pub const ABI_VERSION: u32 = 2;
/// 表示“无限等待”的超时值。
pub const TIMEOUT_INFINITE: u64 = u64::MAX;

/// 成功。
pub const OK: i32 = 0;
/// 调用者不是互斥体持有者。
pub const EPERM: i32 = -1;
/// 对象句柄无效或已销毁。
pub const EBADF: i32 = -9;
/// The server owns this timer. Retry through wineserver.
pub const EAGAIN: i32 = -11;
/// 槽位池（对象或等待者）耗尽。
pub const ENOMEM: i32 = -12;
/// 参数不合法。
pub const EINVAL: i32 = -22;
/// 当前平台不支持该操作（如在非 Linux 平台上创建 memfd）。
pub const ENOSYS: i32 = -38;
/// 信号量或互斥体计数溢出。
pub const EOVERFLOW: i32 = -75;
/// 等待超时。
pub const ETIMEDOUT: i32 = -110;
/// 获得的互斥体已被遗弃（持有线程已死亡）。
pub const EOWNERDEAD: i32 = -130;

/// 信号量参数（对应 `struct ntsync_sem_args`）。
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct SemArgs {
    /// 当前计数。
    pub count: u32,
    /// 最大计数。
    pub max: u32,
}

/// 互斥体参数（对应 `struct ntsync_mutex_args`）。
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct MutexArgs {
    /// 持有者线程 ID，`0` 表示未被持有。
    pub owner: u32,
    /// 递归持有次数。
    pub count: u32,
}

/// 事件参数（对应 `struct ntsync_event_args`）。
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct EventArgs {
    /// 非零表示手动复位事件。
    pub manual: u32,
    /// 非零表示处于有信号状态。
    pub signaled: u32,
}

/// Keep the timer signaled until the next set.
pub const TIMER_MANUAL_RESET: u32 = 1;
/// Permit relative delays shorter than a millisecond.
pub const TIMER_HIGH_RESOLUTION: u32 = 2;

/// Immutable creation options for a waitable timer.
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct TimerArgs {
    /// Combination of TIMER_MANUAL_RESET and TIMER_HIGH_RESOLUTION.
    pub flags: u32,
}

/// Snapshot taken under the timer's slot lock.
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct TimerInfo {
    /// Time to local expiration. Server deadlines remain in Wine's clock domain.
    pub remaining_ns: u64,
    /// The next wait can acquire the timer.
    pub signaled: u32,
    /// Either backend has an outstanding expiration.
    pub armed: u32,
    /// The arena holds a monotonic deadline.
    pub local_armed: u32,
    /// The server schedules expiration and must handle changes.
    pub server_owned: u32,
    /// Acquisition preserves the signal.
    pub manual: u32,
    /// Sub-millisecond relative delays are allowed.
    pub high_resolution: u32,
}

/// 等待参数（对应 `struct ntsync_wait_args`）。
///
/// 与内核接口的区别：`objs` 指向 `int32_t` 对象句柄数组而不是 fd 数组，
/// `alert` 是事件对象句柄（`0` 表示没有）。
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct WaitArgs {
    /// 绝对超时（纳秒），时钟由 `flags` 决定；[`TIMEOUT_INFINITE`] 表示无限等待。
    pub timeout: u64,
    /// 指向 `count` 个 `int32_t` 句柄的用户态地址。
    pub objs: u64,
    /// 对象个数（`1..=MAX_WAIT_COUNT`）。
    pub count: u32,
    /// 输出：被满足的对象下标；`count` 表示被 alert 事件唤醒。
    pub index: u32,
    /// [`WAIT_REALTIME`] 等标志位。
    pub flags: u32,
    /// 等待线程 ID，获取互斥体时作为新持有者。
    pub owner: u32,
    /// alert 事件句柄，`0` 表示没有。
    pub alert: u32,
    /// 保留，必须为 0。
    pub pad: u32,
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn layouts_match_c_header() {
        assert_eq!(core::mem::size_of::<SemArgs>(), 8);
        assert_eq!(core::mem::size_of::<MutexArgs>(), 8);
        assert_eq!(core::mem::size_of::<EventArgs>(), 8);
        assert_eq!(core::mem::size_of::<TimerArgs>(), 4);
        assert_eq!(core::mem::size_of::<TimerInfo>(), 32);
        assert_eq!(core::mem::offset_of!(TimerInfo, remaining_ns), 0);
        assert_eq!(core::mem::offset_of!(TimerInfo, signaled), 8);
        assert_eq!(core::mem::offset_of!(TimerInfo, armed), 12);
        assert_eq!(core::mem::offset_of!(TimerInfo, local_armed), 16);
        assert_eq!(core::mem::offset_of!(TimerInfo, server_owned), 20);
        assert_eq!(core::mem::offset_of!(TimerInfo, manual), 24);
        assert_eq!(core::mem::offset_of!(TimerInfo, high_resolution), 28);
        assert_eq!(core::mem::size_of::<WaitArgs>(), 40);
    }
}
