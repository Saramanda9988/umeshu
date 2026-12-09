//! 共享内存 arena：对象槽位池、客户端表、等待者表与全局锁。
//!
//! 整个 arena 是一个 `#[repr(C)]` 定长结构，全部字段为原子整数，全零即合法初值，
//! 因此可以直接放在 memfd 上由多个进程同时映射。不做任何堆分配。
//!
//! 句柄编码：`(generation << 12) | slot_index`，generation 从 1 开始、19 位回绕，
//! 保证句柄为正的 31 位整数，并能拒绝已释放后被复用的槽位上的过期句柄。

use core::sync::atomic::{AtomicU32, AtomicU64, Ordering};

use crate::abi::{self, EventArgs, MAX_CLIENTS, MAX_OBJECTS, MAX_WAITERS, MutexArgs, SemArgs};
use crate::lock::ArenaLock;
use crate::object::{self, ObjState, ObjectSlot};
use crate::wait::WaiterSlot;

/// arena 魔数 `"UMSY"`。
const ARENA_MAGIC: u32 = 0x5953_4D55;
/// arena 布局版本；任何布局变化都要递增，wineserver 与 ntdll 必须来自同一次构建。
const ARENA_VERSION: u32 = 2;

const INDEX_BITS: u32 = 14;
const INDEX_MASK: u32 = (1 << INDEX_BITS) - 1;
/// 14 位代数 + 14 位索引 = 28 位正句柄（`< 1 << 28`），便于 Wine 在 31 位整数中附带类型标签。
const GENERATION_MASK: u32 = (1 << 14) - 1;
/// 活跃等待者位图字数（每个 `AtomicU64` 覆盖 64 个等待槽）。
pub(crate) const WAITER_MASK_WORDS: usize = MAX_WAITERS / 64;
const _: () = assert!(MAX_OBJECTS == 1 << INDEX_BITS);
const _: () = assert!(MAX_WAITERS == WAITER_MASK_WORDS * 64);

/// 共享内存中的 arena。
#[repr(C)]
pub struct Arena {
    magic: AtomicU32,
    version: AtomicU32,
    size: AtomicU32,
    pub(crate) lock: ArenaLock,
    alloc_hint: AtomicU32,
    pub(crate) active_waiters: AtomicU32,
    pub(crate) waiter_mask: [AtomicU64; WAITER_MASK_WORDS],
    clients: [AtomicU32; MAX_CLIENTS],
    objects: [ObjectSlot; MAX_OBJECTS],
    pub(crate) waiters: [WaiterSlot; MAX_WAITERS],
}

/// arena 的字节大小，用于 memfd / mmap。
pub const ARENA_SIZE: usize = core::mem::size_of::<Arena>();

impl Arena {
    /// 在 `[base, base + len)` 上初始化一个新的 arena（只由 wineserver 调用一次）。
    ///
    /// # Safety
    /// 该区域必须可读写、在返回的引用存活期间保持映射，且初始化期间没有其他进程访问。
    pub unsafe fn init<'a>(base: *mut u8, len: usize) -> Result<&'a Arena, i32> {
        Self::check_region(base, len)?;
        // SAFETY: 调用方保证区域可写且独占；全零是 Arena 的合法位模式。
        unsafe { core::ptr::write_bytes(base, 0, ARENA_SIZE) };
        // SAFETY: 已校验大小与对齐，且内容为合法的全零 Arena。
        let arena = unsafe { &*base.cast::<Arena>() };
        arena.version.store(ARENA_VERSION, Ordering::Relaxed);
        arena.size.store(ARENA_SIZE as u32, Ordering::Relaxed);
        arena.magic.store(ARENA_MAGIC, Ordering::Release);
        Ok(arena)
    }

    /// 挂接到一个已由 wineserver 初始化的 arena。
    ///
    /// # Safety
    /// 该区域必须可读写，并在返回的引用存活期间保持映射。
    pub unsafe fn attach<'a>(base: *mut u8, len: usize) -> Result<&'a Arena, i32> {
        Self::check_region(base, len)?;
        // SAFETY: 已校验大小与对齐；Arena 任意位模式都是合法的原子整数。
        let arena = unsafe { &*base.cast::<Arena>() };
        arena.validate()?;
        Ok(arena)
    }

    fn check_region(base: *mut u8, len: usize) -> Result<(), i32> {
        if base.is_null() || len < ARENA_SIZE || base.align_offset(core::mem::align_of::<Arena>()) != 0 {
            return Err(abi::EINVAL);
        }
        Ok(())
    }

    /// 校验魔数、版本与大小。
    pub fn validate(&self) -> Result<(), i32> {
        if self.magic.load(Ordering::Acquire) != ARENA_MAGIC
            || self.version.load(Ordering::Relaxed) != ARENA_VERSION
            || self.size.load(Ordering::Relaxed) as usize != ARENA_SIZE
        {
            return Err(abi::EINVAL);
        }
        Ok(())
    }

    // ---- 句柄 ----

    fn encode_handle(index: usize, generation: u32) -> i32 {
        ((generation << INDEX_BITS) | index as u32) as i32
    }

    /// 解析句柄并返回对应槽位（不加锁；调用方需持锁后再读状态）。
    pub(crate) fn slot(&self, handle: i32) -> Result<&ObjectSlot, i32> {
        if handle <= 0 {
            return Err(abi::EBADF);
        }
        let raw = handle as u32;
        let slot = self
            .objects
            .get((raw & INDEX_MASK) as usize)
            .ok_or(abi::EBADF)?;
        if slot.is_free() || slot.generation() != raw >> INDEX_BITS {
            return Err(abi::EBADF);
        }
        Ok(slot)
    }

    /// 读取句柄对应对象的状态（调用方持锁）。
    pub(crate) fn state(&self, handle: i32) -> Result<(&ObjectSlot, ObjState), i32> {
        let slot = self.slot(handle)?;
        let state = slot.load().ok_or(abi::EBADF)?;
        Ok((slot, state))
    }

    // ---- 客户端 ----

    /// 记录客户端下标对应的进程 pid，供异常退出时回收锁与引用。
    pub fn client_bind(&self, client: u32, pid: u32) -> Result<(), i32> {
        let entry = self.clients.get(client as usize).ok_or(abi::EINVAL)?;
        let _g = self.lock.lock();
        entry.store(pid, Ordering::Relaxed);
        Ok(())
    }

    /// 客户端进程异常退出后的清理：接管其可能持有的锁，释放其引用与等待者槽位。
    ///
    /// 它持有的互斥体由 wineserver 按线程调用 [`Self::mutex_kill`] 遗弃，与内核驱动一致。
    pub fn cleanup_client(&self, client: u32) -> Result<(), i32> {
        let entry = self.clients.get(client as usize).ok_or(abi::EINVAL)?;
        let dead_pid = entry.load(Ordering::Relaxed);
        let _g = self.lock.lock_recovering(Some(dead_pid));
        // 先移除等待者，以便按仍存活的对象槽准确递减 waiter_count。
        self.remove_client_waiters(client);
        for slot in &self.objects {
            if !slot.is_free() {
                slot.clear_refs(client as usize);
                slot.release_if_unreferenced();
            }
        }
        entry.store(0, Ordering::Relaxed);
        Ok(())
    }

    // ---- 对象生命周期 ----

    fn create(&self, state: ObjState) -> Result<i32, i32> {
        let _g = self.lock.lock();
        let start = self.alloc_hint.load(Ordering::Relaxed) as usize;
        for i in 0..MAX_OBJECTS {
            let index = (start + i) % MAX_OBJECTS;
            let slot = &self.objects[index];
            if slot.is_free() {
                let generation = slot.activate(state, GENERATION_MASK);
                self.alloc_hint
                    .store(((index + 1) % MAX_OBJECTS) as u32, Ordering::Relaxed);
                return Ok(Self::encode_handle(index, generation));
            }
        }
        Err(abi::ENOMEM)
    }

    /// 创建信号量，返回句柄。
    pub fn create_sem(&self, args: SemArgs) -> Result<i32, i32> {
        if args.count > args.max {
            return Err(abi::EINVAL);
        }
        self.create(ObjState::Sem {
            count: args.count,
            max: args.max,
        })
    }

    /// 创建互斥体，返回句柄。`owner` 与 `count` 必须同时为零或同时非零。
    pub fn create_mutex(&self, args: MutexArgs) -> Result<i32, i32> {
        if (args.owner == 0) != (args.count == 0) {
            return Err(abi::EINVAL);
        }
        self.create(ObjState::Mutex {
            owner: args.owner,
            count: args.count,
            owner_dead: false,
        })
    }

    /// 创建事件，返回句柄。
    pub fn create_event(&self, args: EventArgs) -> Result<i32, i32> {
        self.create(ObjState::Event {
            manual: args.manual != 0,
            signaled: args.signaled != 0,
        })
    }

    /// 客户端获得对象时增加引用（相当于内核驱动中持有对象 fd）。
    pub fn acquire_client_ref(&self, handle: i32, client: u32) -> Result<(), i32> {
        let _g = self.lock.lock();
        self.slot(handle)?.add_ref(client as usize)
    }

    /// 客户端不再使用对象时释放引用（相当于 close 对象 fd）。
    pub fn release_client_ref(&self, handle: i32, client: u32) -> Result<(), i32> {
        let _g = self.lock.lock();
        let slot = self.slot(handle)?;
        slot.drop_ref(client as usize)?;
        slot.release_if_unreferenced();
        Ok(())
    }

    /// wineserver 销毁对象；所有客户端引用释放后槽位才会被回收。
    pub fn server_destroy(&self, handle: i32) -> Result<(), i32> {
        let _g = self.lock.lock();
        let slot = self.slot(handle)?;
        slot.mark_server_destroyed();
        slot.release_if_unreferenced();
        Ok(())
    }

    // ---- 对象操作 ----

    fn modify<R>(&self, handle: i32, f: impl FnOnce(&mut ObjState) -> Result<R, i32>) -> Result<R, i32> {
        let _g = self.lock.lock();
        let (slot, mut state) = self.state(handle)?;
        let ret = f(&mut state)?;
        slot.store(state);
        if slot.waiter_count() > 0 {
            self.wake_waiters();
        }
        Ok(ret)
    }

    fn read(&self, handle: i32) -> Result<ObjState, i32> {
        let _g = self.lock.lock();
        Ok(self.state(handle)?.1)
    }

    /// 释放信号量 `count` 次，返回释放前的计数。
    pub fn sem_release(&self, handle: i32, count: u32) -> Result<u32, i32> {
        self.modify(handle, |s| object::sem_release(s, count))
    }

    /// 读取信号量。
    pub fn sem_read(&self, handle: i32) -> Result<SemArgs, i32> {
        match self.read(handle)? {
            ObjState::Sem { count, max } => Ok(SemArgs { count, max }),
            _ => Err(abi::EINVAL),
        }
    }

    /// 设置事件，返回之前的状态。
    pub fn event_set(&self, handle: i32) -> Result<bool, i32> {
        self.modify(handle, |s| object::event_store(s, true))
    }

    /// 复位事件，返回之前的状态。
    pub fn event_reset(&self, handle: i32) -> Result<bool, i32> {
        self.modify(handle, |s| object::event_store(s, false))
    }

    /// 脉冲事件：置位、满足当前所有可满足的等待者、再复位。返回之前的状态。
    pub fn event_pulse(&self, handle: i32) -> Result<bool, i32> {
        let _g = self.lock.lock();
        let (slot, mut state) = self.state(handle)?;
        let prev = object::event_store(&mut state, true)?;
        slot.store(state);
        if slot.waiter_count() > 0 {
            self.wake_waiters();
        }
        // 等待者可能已经消费了信号（自动复位事件），重新读取后再复位。
        let mut state = slot.load().ok_or(abi::EBADF)?;
        object::event_store(&mut state, false)?;
        slot.store(state);
        Ok(prev)
    }

    /// 读取事件。
    pub fn event_read(&self, handle: i32) -> Result<EventArgs, i32> {
        match self.read(handle)? {
            ObjState::Event { manual, signaled } => Ok(EventArgs {
                manual: u32::from(manual),
                signaled: u32::from(signaled),
            }),
            _ => Err(abi::EINVAL),
        }
    }

    /// 线程 `owner` 释放互斥体一次，返回释放前的递归计数。
    pub fn mutex_unlock(&self, handle: i32, owner: u32) -> Result<u32, i32> {
        self.modify(handle, |s| object::mutex_unlock(s, owner))
    }

    /// 遗弃线程 `tid` 持有的互斥体。
    pub fn mutex_kill(&self, handle: i32, tid: u32) -> Result<(), i32> {
        self.modify(handle, |s| object::mutex_kill(s, tid))
    }

    /// 读取互斥体；被遗弃时返回 `(args, true)`，FFI 层据此返回 `EOWNERDEAD`。
    pub fn mutex_read(&self, handle: i32) -> Result<(MutexArgs, bool), i32> {
        match self.read(handle)? {
            ObjState::Mutex {
                owner,
                count,
                owner_dead,
            } => Ok((MutexArgs { owner, count }, owner_dead)),
            _ => Err(abi::EINVAL),
        }
    }
}

/// 测试辅助：在堆上分配一块对齐的内存并初始化 arena（只用于单元测试）。
#[cfg(test)]
pub(crate) mod testing {
    use super::*;

    pub struct TestArena {
        buf: Vec<u64>,
    }

    impl TestArena {
        pub fn new() -> Self {
            let mut buf = vec![0u64; ARENA_SIZE.div_ceil(8)];
            let len = buf.len() * 8;
            // SAFETY: buf 由本结构独占并保持存活，大小与对齐满足要求。
            unsafe { Arena::init(buf.as_mut_ptr().cast(), len) }.expect("init");
            Self { buf }
        }

        pub fn arena(&self) -> &Arena {
            // SAFETY: 构造时已初始化，buf 存活期间引用有效。
            unsafe { &*self.buf.as_ptr().cast::<Arena>() }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::testing::TestArena;
    use super::*;

    #[test]
    fn init_attach_and_handle_validation() {
        let t = TestArena::new();
        let arena = t.arena();
        assert!(arena.validate().is_ok());

        let h = arena
            .create_event(EventArgs {
                manual: 1,
                signaled: 0,
            })
            .unwrap();
        assert!(h > 0);
        assert_eq!(arena.event_set(h), Ok(false));
        assert_eq!(
            arena.event_read(h),
            Ok(EventArgs {
                manual: 1,
                signaled: 1
            })
        );
        assert_eq!(arena.sem_read(h), Err(abi::EINVAL));
        assert_eq!(arena.event_set(0), Err(abi::EBADF));
        assert_eq!(arena.event_set(h + 1), Err(abi::EBADF));
    }

    #[test]
    fn object_freed_only_after_server_and_clients_release() {
        let t = TestArena::new();
        let arena = t.arena();
        let h = arena.create_sem(SemArgs { count: 0, max: 4 }).unwrap();
        arena.acquire_client_ref(h, 3).unwrap();
        arena.server_destroy(h).unwrap();
        assert_eq!(arena.sem_release(h, 1), Ok(0), "客户端仍持有引用");
        arena.release_client_ref(h, 3).unwrap();
        assert_eq!(arena.sem_read(h), Err(abi::EBADF));

        // 槽位复用后旧句柄必须失效。
        let h2 = arena.create_sem(SemArgs { count: 0, max: 1 }).unwrap();
        assert_ne!(h, h2);
        assert_eq!(arena.sem_read(h), Err(abi::EBADF));
    }

    #[test]
    fn cleanup_client_drops_its_refs() {
        let t = TestArena::new();
        let arena = t.arena();
        arena.client_bind(2, 0x7fff_1234).unwrap();
        let h = arena
            .create_mutex(MutexArgs { owner: 0, count: 0 })
            .unwrap();
        arena.acquire_client_ref(h, 2).unwrap();
        arena.acquire_client_ref(h, 2).unwrap();
        arena.server_destroy(h).unwrap();
        assert!(arena.mutex_read(h).is_ok());
        arena.cleanup_client(2).unwrap();
        assert_eq!(arena.mutex_read(h), Err(abi::EBADF));
    }

    #[test]
    fn create_rejects_invalid_args() {
        let t = TestArena::new();
        let arena = t.arena();
        assert_eq!(arena.create_sem(SemArgs { count: 2, max: 1 }), Err(abi::EINVAL));
        assert_eq!(
            arena.create_mutex(MutexArgs { owner: 5, count: 0 }),
            Err(abi::EINVAL)
        );
    }
}
