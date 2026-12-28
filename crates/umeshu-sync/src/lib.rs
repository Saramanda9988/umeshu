//! 用共享内存（`memfd`）和跨进程 futex 实现的 Wine 11 用户态 `ntsync` 后端。
//!
//! 供 `wineserver` 与 `ntdll.so` 在运行时通过 `dlopen("libumeshu_sync.so")` 加载。
//! 句柄表与权限校验仍由 `wineserver` 管理；热路径的等待、信号与互斥体释放直接在
//! 共享内存上完成，不产生 wineserver socket RPC、不做堆分配、不安装信号处理器。

pub mod abi;
pub mod arena;
pub mod futex;
pub mod lock;
pub mod object;
pub mod timer;
pub mod wait;

use core::ffi::c_void;

use abi::{EventArgs, MutexArgs, SemArgs, TimerArgs, TimerInfo, WaitArgs};
use arena::{ARENA_SIZE, Arena};

/// # Safety
/// `arena` 必须为有效且对齐的 [`Arena`] 指针（允许空指针，此时返回 `EINVAL`）。
#[inline]
unsafe fn arena_ref<'a>(arena: *mut Arena) -> Result<&'a Arena, i32> {
    if arena.is_null() || arena.align_offset(core::mem::align_of::<Arena>()) != 0 {
        return Err(abi::EINVAL);
    }
    // SAFETY: 调用方保证非空指针指向有效且在调用期间存活的 Arena。
    Ok(unsafe { &*arena })
}

/// 返回 C ABI 版本号（当前为 2）。
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_ntsync_abi_version() -> u32 {
    abi::ABI_VERSION
}

/// 返回共享内存 [`Arena`] 的精确字节数，供 `memfd` / `mmap` Sizing 使用。
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_ntsync_arena_size() -> usize {
    ARENA_SIZE
}

/// 在已映射的内存区域 `[base, base + len)` 上初始化新的同步 arena（仅 `wineserver`）。
///
/// # Safety
/// `base` 必须指向至少 `len` 字节可写且无并发访问的内存，`out_arena` 必须可写。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_arena_init(
    base: *mut c_void,
    len: usize,
    out_arena: *mut *mut Arena,
) -> i32 {
    if out_arena.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 调用方保证 base 与 len 有效且独占。
    match unsafe { Arena::init(base.cast::<u8>(), len) } {
        Ok(arena) => {
            // SAFETY: out_arena 非空且可写。
            unsafe { out_arena.write(core::ptr::from_ref(arena).cast_mut()) };
            abi::OK
        }
        Err(err) => {
            // SAFETY: out_arena 非空且可写。
            unsafe { out_arena.write(core::ptr::null_mut()) };
            err
        }
    }
}

/// 挂接到一个已由 `wineserver` 初始化的共享内存 arena（`ntdll.so`）。
///
/// # Safety
/// `base` 必须指向至少 `len` 字节可读写的共享内存，`out_arena` 必须可写。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_arena_attach(
    base: *mut c_void,
    len: usize,
    out_arena: *mut *mut Arena,
) -> i32 {
    if out_arena.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 调用方保证 base 与 len 指向有效共享映射。
    match unsafe { Arena::attach(base.cast::<u8>(), len) } {
        Ok(arena) => {
            // SAFETY: out_arena 非空且可写。
            unsafe { out_arena.write(core::ptr::from_ref(arena).cast_mut()) };
            abi::OK
        }
        Err(err) => {
            // SAFETY: out_arena 非空且可写。
            unsafe { out_arena.write(core::ptr::null_mut()) };
            err
        }
    }
}

/// 创建 `memfd` 承载的共享 arena 并映射到当前进程（仅 `wineserver`）。
///
/// # Safety
/// `out_fd` 与 `out_arena` 必须为有效可写指针。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_memfd_create(
    out_fd: *mut libc::c_int,
    out_arena: *mut *mut Arena,
) -> i32 {
    if out_fd.is_null() || out_arena.is_null() {
        return abi::EINVAL;
    }
    #[cfg(any(target_os = "linux", target_os = "android"))]
    {
        const MFD_CLOEXEC: libc::c_uint = 0x0001;
        // SAFETY: 静态 NUL 结尾名称与合法 flags 传给 memfd_create 系统调用，不分配堆内存。
        let fd = unsafe {
            libc::syscall(
                libc::SYS_memfd_create,
                c"umeshu-ntsync".as_ptr(),
                MFD_CLOEXEC,
            ) as libc::c_int
        };
        if fd < 0 {
            return abi::ENOMEM;
        }
        // SAFETY: fd 刚由 memfd_create 返回，设定大小等于 ARENA_SIZE。
        if unsafe { libc::ftruncate(fd, ARENA_SIZE as libc::off_t) } != 0 {
            // SAFETY: 失败路径关闭已创建 fd。
            unsafe { libc::close(fd) };
            return abi::ENOMEM;
        }
        // SAFETY: 将 memfd 共享可读写映射至当前进程。
        let ptr = unsafe {
            libc::mmap(
                core::ptr::null_mut(),
                ARENA_SIZE,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                fd,
                0,
            )
        };
        if ptr == libc::MAP_FAILED {
            // SAFETY: 失败路径关闭 fd。
            unsafe { libc::close(fd) };
            return abi::ENOMEM;
        }
        // SAFETY: ptr 刚映射且长度为 ARENA_SIZE，当前进程独占。
        match unsafe { Arena::init(ptr.cast::<u8>(), ARENA_SIZE) } {
            Ok(arena) => {
                // SAFETY: 调用方保证 out_fd / out_arena 可写。
                unsafe {
                    out_fd.write(fd);
                    out_arena.write(core::ptr::from_ref(arena).cast_mut());
                }
                abi::OK
            }
            Err(err) => {
                // SAFETY: 失败路径解除映射并关闭 fd。
                unsafe {
                    libc::munmap(ptr, ARENA_SIZE);
                    libc::close(fd);
                    out_fd.write(-1);
                    out_arena.write(core::ptr::null_mut());
                }
                err
            }
        }
    }
    #[cfg(not(any(target_os = "linux", target_os = "android")))]
    {
        // SAFETY: 调用方保证 out_fd / out_arena 可写。
        unsafe {
            out_fd.write(-1);
            out_arena.write(core::ptr::null_mut());
        }
        abi::ENOSYS
    }
}

/// 将继承/接收到的 `memfd` 映射并校验为共享 arena（`ntdll.so`）。
///
/// # Safety
/// `out_arena` 必须为有效可写指针。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_memfd_map(
    fd: libc::c_int,
    out_arena: *mut *mut Arena,
) -> i32 {
    if fd < 0 || out_arena.is_null() {
        return abi::EINVAL;
    }
    #[cfg(any(target_os = "linux", target_os = "android"))]
    {
        let mut st: libc::stat =
            // SAFETY: libc::stat 为纯 POD 结构，全零初始化安全。
            unsafe { core::mem::zeroed() };
        // SAFETY: 对有效 fd 查询文件大小，避免对非 memfd（如字符设备 /dev/ntsync）误映射。
        if unsafe { libc::fstat(fd, &mut st) } != 0 || (st.st_size as usize) < ARENA_SIZE {
            // SAFETY: out_arena 非空可写。
            unsafe { out_arena.write(core::ptr::null_mut()) };
            return abi::EINVAL;
        }
        // SAFETY: fd 大小已校验 >= ARENA_SIZE，共享可读写映射。
        let ptr = unsafe {
            libc::mmap(
                core::ptr::null_mut(),
                ARENA_SIZE,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                fd,
                0,
            )
        };
        if ptr == libc::MAP_FAILED {
            // SAFETY: out_arena 非空可写。
            unsafe { out_arena.write(core::ptr::null_mut()) };
            return abi::ENOMEM;
        }
        // SAFETY: ptr 刚映射且长度为 ARENA_SIZE，attach 校验魔数、版本与大小。
        match unsafe { Arena::attach(ptr.cast::<u8>(), ARENA_SIZE) } {
            Ok(arena) => {
                // SAFETY: out_arena 非空可写。
                unsafe { out_arena.write(core::ptr::from_ref(arena).cast_mut()) };
                abi::OK
            }
            Err(err) => {
                // SAFETY: 校验失败解除映射。
                unsafe {
                    libc::munmap(ptr, ARENA_SIZE);
                    out_arena.write(core::ptr::null_mut());
                }
                err
            }
        }
    }
    #[cfg(not(any(target_os = "linux", target_os = "android")))]
    {
        // SAFETY: out_arena 非空可写。
        unsafe { out_arena.write(core::ptr::null_mut()) };
        abi::ENOSYS
    }
}

/// 解除由 `umeshu_ntsync_memfd_create` 或 `umeshu_ntsync_memfd_map` 建立的映射。
///
/// # Safety
/// `arena` 必须是由 `memfd_create` / `memfd_map` 返回且尚未解除映射的指针。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_memfd_unmap(arena: *mut Arena) -> i32 {
    if arena.is_null() {
        return abi::EINVAL;
    }
    #[cfg(any(target_os = "linux", target_os = "android"))]
    {
        // SAFETY: 调用方保证 arena 由本模块 mmap 得到。
        if unsafe { libc::munmap(arena.cast::<c_void>(), ARENA_SIZE) } == 0 {
            abi::OK
        } else {
            abi::EINVAL
        }
    }
    #[cfg(not(any(target_os = "linux", target_os = "android")))]
    {
        abi::ENOSYS
    }
}

/// 绑定客户端槽位对应的宿主进程 PID（`wineserver`）。
///
/// # Safety
/// `arena` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_client_bind(
    arena: *mut Arena,
    client_idx: u32,
    pid: u32,
) -> i32 {
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    arena.client_bind(client_idx, pid).err().unwrap_or(abi::OK)
}

/// 创建信号量对象（`wineserver`），返回正句柄或负错误码。
///
/// # Safety
/// `arena` 与 `args` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_create_sem(
    arena: *mut Arena,
    args: *const SemArgs,
) -> i32 {
    if args.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    // SAFETY: args 非空且调用方保证可读。
    match arena.create_sem(unsafe { *args }) {
        Ok(h) | Err(h) => h,
    }
}

/// 创建互斥体对象（`wineserver`），返回正句柄或负错误码。
///
/// # Safety
/// `arena` 与 `args` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_create_mutex(
    arena: *mut Arena,
    args: *const MutexArgs,
) -> i32 {
    if args.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    // SAFETY: args 非空且调用方保证可读。
    match arena.create_mutex(unsafe { *args }) {
        Ok(h) | Err(h) => h,
    }
}

/// 创建事件对象（`wineserver`），返回正句柄或负错误码。
///
/// # Safety
/// `arena` 与 `args` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_create_event(
    arena: *mut Arena,
    args: *const EventArgs,
) -> i32 {
    if args.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    // SAFETY: args 非空且调用方保证可读。
    match arena.create_event(unsafe { *args }) {
        Ok(h) | Err(h) => h,
    }
}

/// Create an unsignaled waitable timer. Returns a handle or a negative status.
///
/// # Safety
/// The arena must be mapped and args must point to readable creation options.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_create_timer(
    arena: *mut Arena,
    args: *const TimerArgs,
) -> i32 {
    if args.is_null() || !args.is_aligned() {
        return abi::EINVAL;
    }
    // SAFETY: The caller keeps the arena and validated argument buffer live.
    match unsafe { arena_ref(arena).and_then(|a| a.create_timer(*args)) } {
        Ok(handle) | Err(handle) => handle,
    }
}

// SAFETY: Callers guarantee a live arena and writable non-null outputs.
unsafe fn timer_output<T>(
    arena: *mut Arena,
    out: *mut T,
    op: impl FnOnce(&Arena) -> Result<T, i32>,
) -> i32 {
    if !out.is_aligned() {
        return abi::EINVAL;
    }
    // SAFETY: The caller keeps the mapping live through op.
    match unsafe { arena_ref(arena) }.and_then(op) {
        Ok(value) => {
            if !out.is_null() {
                // SAFETY: Non-null aligned output is writable by contract.
                unsafe { out.write(value) };
            }
            abi::OK
        }
        Err(status) => status,
    }
}

/// Arm a local relative one-shot.
///
/// # Safety
/// The caller must keep the arena mapped. Any non-null output must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_timer_set(
    arena: *mut Arena,
    obj: i32,
    rel_ns: u64,
    out_prev: *mut u32,
) -> i32 {
    // SAFETY: The arena and output satisfy the caller's contract.
    unsafe { timer_output(arena, out_prev, |a| a.timer_set(obj, rel_ns).map(u32::from)) }
}

/// Cancel a local deadline.
///
/// # Safety
/// The caller must keep the arena mapped. Any non-null output must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_timer_cancel(
    arena: *mut Arena,
    obj: i32,
    out_prev: *mut u32,
) -> i32 {
    // SAFETY: The arena and output satisfy the caller's contract.
    unsafe { timer_output(arena, out_prev, |a| a.timer_cancel(obj).map(u32::from)) }
}

/// Read a local timer snapshot.
///
/// # Safety
/// The caller must keep the arena mapped. Any non-null output must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_timer_query(
    arena: *mut Arena,
    obj: i32,
    out_info: *mut TimerInfo,
) -> i32 {
    if out_info.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: The arena and output satisfy the caller's contract.
    unsafe { timer_output(arena, out_info, |a| a.timer_query(obj)) }
}

/// Replace scheduling from wineserver, applying manual reset.
///
/// # Safety
/// The caller must keep the arena mapped. Any non-null output must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_timer_server_claim(
    arena: *mut Arena,
    obj: i32,
    armed: u32,
    out_prev: *mut u32,
) -> i32 {
    // SAFETY: The arena and output satisfy the caller's contract.
    unsafe {
        timer_output(arena, out_prev, |a| {
            a.timer_server_claim(obj, armed != 0).map(u32::from)
        })
    }
}

/// Publish a wineserver expiration.
///
/// # Safety
/// The caller must keep the arena mapped.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_timer_server_signal(
    arena: *mut Arena,
    obj: i32,
    still_armed: u32,
) -> i32 {
    // SAFETY: The arena stays mapped throughout the operation.
    unsafe { arena_ref(arena) }
        .and_then(|a| a.timer_server_signal(obj, still_armed != 0))
        .err()
        .unwrap_or(abi::OK)
}

/// Cancel either schedule from wineserver.
///
/// # Safety
/// The caller must keep the arena mapped. Any non-null output must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_timer_server_cancel(
    arena: *mut Arena,
    obj: i32,
    out_prev: *mut u32,
) -> i32 {
    // SAFETY: The arena and output satisfy the caller's contract.
    unsafe {
        timer_output(arena, out_prev, |a| {
            a.timer_server_cancel(obj).map(u32::from)
        })
    }
}

/// Read either schedule from wineserver.
///
/// # Safety
/// The caller must keep the arena mapped. Any non-null output must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_timer_server_query(
    arena: *mut Arena,
    obj: i32,
    out_info: *mut TimerInfo,
) -> i32 {
    if out_info.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: The arena and output satisfy the caller's contract.
    unsafe { timer_output(arena, out_info, |a| a.timer_server_query(obj)) }
}

/// 为客户端增加对象引用。
///
/// # Safety
/// `arena` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_acquire_client_ref(
    arena: *mut Arena,
    obj: i32,
    client_idx: u32,
) -> i32 {
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    arena.acquire_client_ref(obj, client_idx).err().unwrap_or(abi::OK)
}

/// 释放客户端持有的对象引用。
///
/// # Safety
/// `arena` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_release_client_ref(
    arena: *mut Arena,
    obj: i32,
    client_idx: u32,
) -> i32 {
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    arena.release_client_ref(obj, client_idx).err().unwrap_or(abi::OK)
}

/// 服务端销毁对象；所有客户端引用归零后槽位才回收。
///
/// # Safety
/// `arena` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_server_destroy(arena: *mut Arena, obj: i32) -> i32 {
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    arena.server_destroy(obj).err().unwrap_or(abi::OK)
}

/// 客户端退出/崩溃后清理其全部引用、等待槽与可能残留的全局锁。
///
/// # Safety
/// `arena` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_cleanup_client(
    arena: *mut Arena,
    client_idx: u32,
) -> i32 {
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    arena.cleanup_client(client_idx).err().unwrap_or(abi::OK)
}

/// 释放信号量；`io_count` 输入为释放增量，成功时写回释放前的计数。
///
/// # Safety
/// `arena` 与 `io_count` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_sem_release(
    arena: *mut Arena,
    obj: i32,
    io_count: *mut u32,
) -> i32 {
    if io_count.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    // SAFETY: io_count 非空可读写。
    let add = unsafe { *io_count };
    match arena.sem_release(obj, add) {
        Ok(prev) => {
            // SAFETY: io_count 非空可写。
            unsafe { *io_count = prev };
            abi::OK
        }
        Err(e) => e,
    }
}

/// 查询信号量状态。
///
/// # Safety
/// `arena` 与 `out_args` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_sem_read(
    arena: *mut Arena,
    obj: i32,
    out_args: *mut SemArgs,
) -> i32 {
    if out_args.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    match arena.sem_read(obj) {
        Ok(args) => {
            // SAFETY: out_args 非空可写。
            unsafe { out_args.write(args) };
            abi::OK
        }
        Err(e) => e,
    }
}

/// 置位事件；`out_prev` 可为空。
///
/// # Safety
/// `arena` 必须有效；`out_prev` 非空时必须可写。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_event_set(
    arena: *mut Arena,
    obj: i32,
    out_prev: *mut u32,
) -> i32 {
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    match arena.event_set(obj) {
        Ok(prev) => {
            if !out_prev.is_null() {
                // SAFETY: out_prev 非空可写。
                unsafe { out_prev.write(u32::from(prev)) };
            }
            abi::OK
        }
        Err(e) => e,
    }
}

/// 复位事件；`out_prev` 可为空。
///
/// # Safety
/// `arena` 必须有效；`out_prev` 非空时必须可写。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_event_reset(
    arena: *mut Arena,
    obj: i32,
    out_prev: *mut u32,
) -> i32 {
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    match arena.event_reset(obj) {
        Ok(prev) => {
            if !out_prev.is_null() {
                // SAFETY: out_prev 非空可写。
                unsafe { out_prev.write(u32::from(prev)) };
            }
            abi::OK
        }
        Err(e) => e,
    }
}

/// 脉冲事件；`out_prev` 可为空。
///
/// # Safety
/// `arena` 必须有效；`out_prev` 非空时必须可写。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_event_pulse(
    arena: *mut Arena,
    obj: i32,
    out_prev: *mut u32,
) -> i32 {
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    match arena.event_pulse(obj) {
        Ok(prev) => {
            if !out_prev.is_null() {
                // SAFETY: out_prev 非空可写。
                unsafe { out_prev.write(u32::from(prev)) };
            }
            abi::OK
        }
        Err(e) => e,
    }
}

/// 查询事件状态。
///
/// # Safety
/// `arena` 与 `out_args` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_event_read(
    arena: *mut Arena,
    obj: i32,
    out_args: *mut EventArgs,
) -> i32 {
    if out_args.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    match arena.event_read(obj) {
        Ok(args) => {
            // SAFETY: out_args 非空可写。
            unsafe { out_args.write(args) };
            abi::OK
        }
        Err(e) => e,
    }
}

/// 释放互斥体一次；`io_args->owner` 为调用线程 ID，成功时 `io_args->count` 写回释放前递归计数。
///
/// # Safety
/// `arena` 与 `io_args` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_mutex_unlock(
    arena: *mut Arena,
    obj: i32,
    io_args: *mut MutexArgs,
) -> i32 {
    if io_args.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    // SAFETY: io_args 非空可读。
    let owner = unsafe { (*io_args).owner };
    match arena.mutex_unlock(obj, owner) {
        Ok(prev) => {
            // SAFETY: io_args 非空可写。
            unsafe { (*io_args).count = prev };
            abi::OK
        }
        Err(e) => e,
    }
}

/// 线程死亡时遗弃其持有的互斥体。
///
/// # Safety
/// `arena` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_mutex_kill(
    arena: *mut Arena,
    obj: i32,
    dead_tid: u32,
) -> i32 {
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    arena.mutex_kill(obj, dead_tid).err().unwrap_or(abi::OK)
}

/// 查询互斥体状态；若已遗弃，返回 `UMESHU_SYNC_EOWNERDEAD`。
///
/// # Safety
/// `arena` 与 `out_args` 必须有效。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_mutex_read(
    arena: *mut Arena,
    obj: i32,
    out_args: *mut MutexArgs,
) -> i32 {
    if out_args.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    match arena.mutex_read(obj) {
        Ok((args, owner_dead)) => {
            // SAFETY: out_args 非空可写。
            unsafe { out_args.write(args) };
            if owner_dead {
                abi::EOWNERDEAD
            } else {
                abi::OK
            }
        }
        Err(e) => e,
    }
}

/// 等待任意一个对象就绪。
///
/// # Safety
/// `arena` 与 `args` 必须有效，且 `args->objs` 指向至少 `args->count` 个可读 `int32_t`。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_wait_any(
    arena: *mut Arena,
    client_idx: u32,
    args: *mut WaitArgs,
) -> i32 {
    if args.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    // SAFETY: 调用方保证 args 与 args->objs 有效。
    match unsafe { arena.wait(client_idx, &mut *args, false) } {
        Ok(()) => abi::OK,
        Err(e) => e,
    }
}

/// 原子等待全部对象同时就绪。
///
/// # Safety
/// `arena` 与 `args` 必须有效，且 `args->objs` 指向至少 `args->count` 个可读 `int32_t`。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_ntsync_wait_all(
    arena: *mut Arena,
    client_idx: u32,
    args: *mut WaitArgs,
) -> i32 {
    if args.is_null() {
        return abi::EINVAL;
    }
    // SAFETY: 交由 arena_ref 校验。
    let arena = match unsafe { arena_ref(arena) } {
        Ok(a) => a,
        Err(e) => return e,
    };
    // SAFETY: 调用方保证 args 与 args->objs 有效。
    match unsafe { arena.wait(client_idx, &mut *args, true) } {
        Ok(()) => abi::OK,
        Err(e) => e,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::abi::TIMEOUT_INFINITE;

    #[test]
    fn c_abi_roundtrip_event_sem_mutex_and_wait() {
        let len = umeshu_ntsync_arena_size();
        assert_eq!(len, ARENA_SIZE);
        assert_eq!(umeshu_ntsync_abi_version(), 2);

        let mut buf = vec![0u64; len.div_ceil(8)];
        let mut arena: *mut Arena = core::ptr::null_mut();
        assert_eq!(
            // SAFETY: buf 足够大且对齐。
            unsafe { umeshu_ntsync_arena_init(buf.as_mut_ptr().cast(), buf.len() * 8, &mut arena) },
            abi::OK
        );
        assert!(!arena.is_null());

        let mut attached: *mut Arena = core::ptr::null_mut();
        assert_eq!(
            // SAFETY: buf 已初始化。
            unsafe { umeshu_ntsync_arena_attach(buf.as_mut_ptr().cast(), buf.len() * 8, &mut attached) },
            abi::OK
        );
        assert_eq!(arena, attached);

        let ev_args = EventArgs { manual: 0, signaled: 0 };
        // SAFETY: arena 与 ev_args 有效。
        let ev = unsafe { umeshu_ntsync_create_event(arena, &ev_args) };
        assert!(ev > 0 && ev < (1 << 28));

        let mut prev = 99u32;
        // SAFETY: arena 与 prev 有效。
        assert_eq!(unsafe { umeshu_ntsync_event_set(arena, ev, &mut prev) }, abi::OK);
        assert_eq!(prev, 0);

        let objs = [ev];
        let mut w = WaitArgs {
            timeout: TIMEOUT_INFINITE,
            objs: objs.as_ptr() as u64,
            count: 1,
            index: u32::MAX,
            flags: 0,
            owner: 42,
            alert: 0,
            pad: 0,
        };
        // SAFETY: arena、w、objs 均有效。
        assert_eq!(unsafe { umeshu_ntsync_wait_any(arena, 0, &mut w) }, abi::OK);
        assert_eq!(w.index, 0);

        let mut m_args = MutexArgs { owner: 42, count: 1 };
        // SAFETY: arena 与 m_args 有效。
        let mtx = unsafe { umeshu_ntsync_create_mutex(arena, &m_args) };
        assert!(mtx > 0);
        // SAFETY: arena 有效。
        assert_eq!(unsafe { umeshu_ntsync_mutex_kill(arena, mtx, 42) }, abi::OK);
        // SAFETY: arena 与 m_args 有效。
        assert_eq!(unsafe { umeshu_ntsync_mutex_read(arena, mtx, &mut m_args) }, abi::EOWNERDEAD);

        // SAFETY: arena 有效。
        assert_eq!(unsafe { umeshu_ntsync_server_destroy(arena, ev) }, abi::OK);
        // SAFETY: arena 有效。
        assert_eq!(unsafe { umeshu_ntsync_server_destroy(arena, mtx) }, abi::OK);
    }
}
