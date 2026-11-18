//! 游戏进程与 App 进程之间的消息定义。
//!
//! 两侧通过 Unix socket 通信，`AHardwareBuffer` 与 fence 随消息以 fd 形式传递
//! （见设计文档 4.2~4.4）。本 crate 只定义消息格式与版本，不做 I/O，
//! 因此可以同时被 `umeshu-wsi`（游戏进程内）和 `umeshu-host`（App 进程内）依赖，
//! 也会以 C 头文件的形式提供给 Wine 驱动。
//!
//! 负责：帧提交（缓冲、脏区、fence）、窗口几何、输入事件、生命周期与音频控制消息。
//! 不负责：传输、重连、任何渲染或合成逻辑。

#![no_std]

/// 协议魔数 `"UMSH"`（小端 `0x4853_4D55`）。
pub const PROTOCOL_MAGIC: u32 = 0x4853_4D55;

/// 协议版本。两侧握手时比较，不一致即拒绝连接；任何不兼容的消息改动都要递增。
pub const PROTOCOL_VERSION: u32 = 1;

/// 单帧携带的最大脏矩形数量；超过该数量时自动合并为外接包围盒。
pub const MAX_DIRTY_RECTS: usize = 16;

/// 单个交换链/窗口允许注册的最大缓冲槽位数。
pub const MAX_SWAPCHAIN_SLOTS: usize = 8;

/// 协议消息类型标识。
#[repr(u16)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MessageKind {
    /// 游戏进程发起连接握手。
    Handshake = 1,
    /// 宿主进程确认握手并下发会话初始参数。
    HandshakeAck = 2,
    /// 注册或替换槽位对应的 `AHardwareBuffer`（附带 1 个 AHB fd）。
    BufferRegister = 3,
    /// 提交一帧图像及脏区（可选附带 1 个 acquire/present sync fence fd）。
    FramePresent = 4,
    /// 窗口创建、尺寸变更或销毁。
    WindowGeometry = 5,
    /// 宿主发往游戏进程的指针、滚轮、按键或 IME 输入事件。
    InputEvent = 6,
    /// 宿主通知输入活跃状态（用于游戏侧关闭忙等调控与解除 Present 限速）。
    InputActivity = 7,
    /// 前后台生命周期与音频焦点控制。
    LifecycleCmd = 8,
    /// 游戏进程上报帧耗时与忙等统计，供宿主喂给 ADPF。
    PerfReport = 9,
}

impl MessageKind {
    /// 从原始 `u16` 解析消息类型。
    #[must_use]
    pub const fn from_raw(raw: u16) -> Option<Self> {
        match raw {
            1 => Some(Self::Handshake),
            2 => Some(Self::HandshakeAck),
            3 => Some(Self::BufferRegister),
            4 => Some(Self::FramePresent),
            5 => Some(Self::WindowGeometry),
            6 => Some(Self::InputEvent),
            7 => Some(Self::InputActivity),
            8 => Some(Self::LifecycleCmd),
            9 => Some(Self::PerfReport),
            _ => None,
        }
    }
}

/// 固定长度的跨进程消息包头（16 字节，与 C 侧 `struct umeshu_packet_header` 对齐）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PacketHeader {
    /// 固定为 [`PROTOCOL_MAGIC`]。
    pub magic: u32,
    /// 固定为 [`PROTOCOL_VERSION`]。
    pub version: u32,
    /// 消息类型，对应 [`MessageKind`] 的底层值。
    pub kind: u16,
    /// 随 `SCM_RIGHTS` 附带的文件描述符个数（0..=2）。
    pub attached_fds: u16,
    /// 紧随包头之后的负载字节数。
    pub payload_len: u32,
}

impl PacketHeader {
    /// 包头固定字节数。
    pub const SIZE: usize = core::mem::size_of::<Self>();

    /// 构造指定类型的消息包头。
    #[must_use]
    pub const fn new(kind: MessageKind, payload_len: u32, attached_fds: u16) -> Self {
        Self {
            magic: PROTOCOL_MAGIC,
            version: PROTOCOL_VERSION,
            kind: kind as u16,
            attached_fds,
            payload_len,
        }
    }

    /// 校验魔数、协议版本及消息类型是否合法。
    pub const fn validate(&self) -> Result<MessageKind, ProtocolError> {
        if self.magic != PROTOCOL_MAGIC {
            return Err(ProtocolError::BadMagic(self.magic));
        }
        if self.version != PROTOCOL_VERSION {
            return Err(ProtocolError::VersionMismatch {
                expected: PROTOCOL_VERSION,
                found: self.version,
            });
        }
        match MessageKind::from_raw(self.kind) {
            Some(kind) => Ok(kind),
            None => Err(ProtocolError::UnknownKind(self.kind)),
        }
    }
}

/// 协议校验错误。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ProtocolError {
    /// 魔数不匹配。
    BadMagic(u32),
    /// 协议版本不一致。
    VersionMismatch {
        /// 当前端期望的版本。
        expected: u32,
        /// 对端发来的版本。
        found: u32,
    },
    /// 未知的消息类型编号。
    UnknownKind(u16),
    /// 消息体长度与预期结构体字节数不一致。
    PayloadSizeMismatch {
        /// 预期结构体大小（字节）。
        expected: usize,
        /// 实际收到的字节数。
        found: usize,
    },
    /// 编码目标缓冲区不足以容纳包头与负载。
    BufferTooSmall {
        /// 需要的字节数。
        needed: usize,
        /// 实际可用的字节数。
        available: usize,
    },
}

/// 握手客户端角色编码。
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ClientRole {
    /// Wine `wineandroid.drv` 显示与输入驱动。
    WineAndroidDrv = 1,
    /// `umeshu-wsi` Vulkan 交换链层。
    VulkanWsi = 2,
    /// Wine `wineaaudio.drv` 音频驱动。
    WineAAudioDrv = 3,
}

/// 握手特性位：启用忙等调控。
pub const FEATURE_BUSY_WAIT_THROTTLE: u32 = 1 << 0;
/// 握手特性位：启用静止/无输入 Present 限速。
pub const FEATURE_PRESENT_PACER: u32 = 1 << 1;

/// 握手请求负载（游戏进程 → 宿主进程）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HandshakePayload {
    /// 发送方进程 PID。
    pub pid: u32,
    /// 发送方角色：`1` = `wineandroid.drv`，`2` = `umeshu-wsi`，`3` = `wineaaudio.drv`。
    pub client_role: u32,
}

/// 握手应答负载（宿主进程 → 游戏进程）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HandshakeAckPayload {
    /// 宿主显示视口宽度（像素）。
    pub display_width: u32,
    /// 宿主显示视口高度（像素）。
    pub display_height: u32,
    /// 目标最高刷新率（毫赫兹，如 `60_000` 或 `120_000`）。
    pub max_refresh_mhz: u32,
    /// 位标志：bit 0 = 启用忙等调控，bit 1 = 启用静止 Present 限速。
    pub feature_flags: u32,
}

/// 图像来源后端类型。
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SurfaceBackend {
    /// Wine `wineandroid.drv` 的 GDI / DirectDraw 窗口表面。
    GdiWindowSurface = 1,
    /// `umeshu-wsi` 拦截的 DXVK / Vulkan 交换链。
    VulkanSwapchain = 2,
}

/// 像素坐标下的无符号脏矩形。
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct DirtyRect {
    /// 左上角 X 坐标（像素）。
    pub x: u32,
    /// 左上角 Y 坐标（像素）。
    pub y: u32,
    /// 矩形宽度（像素）。
    pub width: u32,
    /// 矩形高度（像素）。
    pub height: u32,
}

impl DirtyRect {
    /// 构造新的脏矩形。
    #[must_use]
    pub const fn new(x: u32, y: u32, width: u32, height: u32) -> Self {
        Self {
            x,
            y,
            width,
            height,
        }
    }

    /// 判断矩形面积是否为零。
    #[must_use]
    pub const fn is_empty(&self) -> bool {
        self.width == 0 || self.height == 0
    }

    /// 计算与另一矩形的最小外接包围盒。
    #[must_use]
    pub fn union(self, other: Self) -> Self {
        if self.is_empty() {
            return other;
        }
        if other.is_empty() {
            return self;
        }
        let x0 = self.x.min(other.x);
        let y0 = self.y.min(other.y);
        let x1 = self
            .x
            .saturating_add(self.width)
            .max(other.x.saturating_add(other.width));
        let y1 = self
            .y
            .saturating_add(self.height)
            .max(other.y.saturating_add(other.height));
        Self {
            x: x0,
            y: y0,
            width: x1 - x0,
            height: y1 - y0,
        }
    }
}

/// 缓冲槽位注册消息（随消息通过 `SCM_RIGHTS` 传递 1 个 `AHardwareBuffer` 描述符）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct BufferRegisterPayload {
    /// 窗口句柄标识（Win32 `HWND` 零扩展）。
    pub window_id: u64,
    /// 槽位索引（`0..MAX_SWAPCHAIN_SLOTS`）。
    pub slot_index: u32,
    /// 交换链代数（重建时递增，防止旧槽位混淆）。
    pub generation: u32,
    /// 缓冲宽度（像素）。
    pub width: u32,
    /// 缓冲高度（像素）。
    pub height: u32,
    /// 行跨距（像素）。
    pub stride_pixels: u32,
    /// `AHardwareBuffer_Format` 值（例如 `R8G8B8A8_UNORM = 1`）。
    pub ahb_format: u32,
}

/// 帧提交消息（可选随 `SCM_RIGHTS` 附带 1 个 GPU 完成 sync fence fd）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FramePresentPayload {
    /// 窗口句柄标识。
    pub window_id: u64,
    /// 内容摘要（用于检测重复帧和日志追踪）。
    pub frame_digest: u64,
    /// 槽位索引。
    pub slot_index: u32,
    /// 交换链代数。
    pub generation: u32,
    /// 逻辑画面宽度。
    pub width: u32,
    /// 逻辑画面高度。
    pub height: u32,
    /// 来源后端（[`SurfaceBackend`] 底层值）。
    pub backend: u32,
    /// 有效脏矩形个数：`0` 表示整帧有效，`1..=MAX_DIRTY_RECTS` 表示局部更新。
    pub dirty_count: u32,
    /// 脏矩形固定数组。
    pub dirty_rects: [DirtyRect; MAX_DIRTY_RECTS],
}

impl FramePresentPayload {
    /// 创建默认整帧脏区的帧提交消息。
    #[must_use]
    pub const fn full_frame(
        window_id: u64,
        slot_index: u32,
        generation: u32,
        width: u32,
        height: u32,
        backend: SurfaceBackend,
        frame_digest: u64,
    ) -> Self {
        Self {
            window_id,
            frame_digest,
            slot_index,
            generation,
            width,
            height,
            backend: backend as u32,
            dirty_count: 0,
            dirty_rects: [DirtyRect::new(0, 0, 0, 0); MAX_DIRTY_RECTS],
        }
    }

    /// 向帧提交消息追加一个脏矩形；若超出 [`MAX_DIRTY_RECTS`]，则折叠为单个外接包围盒。
    pub fn push_dirty_rect(&mut self, rect: DirtyRect) {
        if rect.is_empty() {
            return;
        }
        let count = self.dirty_count as usize;
        if count < MAX_DIRTY_RECTS {
            self.dirty_rects[count] = rect;
            self.dirty_count += 1;
        } else {
            let mut merged = rect;
            for existing in &self.dirty_rects {
                merged = merged.union(*existing);
            }
            self.dirty_rects = [DirtyRect::default(); MAX_DIRTY_RECTS];
            self.dirty_rects[0] = merged;
            self.dirty_count = 1;
        }
    }
}

/// 窗口状态事件标志。
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum WindowState {
    /// 窗口可见且作为当前主游戏画面表面。
    VisiblePrimary = 1,
    /// 窗口尺寸或客户区偏移变更。
    Resized = 2,
    /// 窗口已销毁。
    Destroyed = 3,
}

/// 窗口创建、尺寸变更或销毁消息负载（游戏进程 → 宿主进程）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct WindowGeometryPayload {
    /// 窗口句柄标识（Win32 `HWND` 零扩展）。
    pub window_id: u64,
    /// 客户区左上角 X 坐标。
    pub client_x: i32,
    /// 客户区左上角 Y 坐标。
    pub client_y: i32,
    /// 客户区宽度（像素）。
    pub width: u32,
    /// 客户区高度（像素）。
    pub height: u32,
    /// 窗口状态（[`WindowState`] 底层值）。
    pub state: u32,
    /// 保留对齐字段。
    pub reserved: u32,
}

/// 鼠标按键编码。
#[repr(u8)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MouseButton {
    /// 左键。
    Left = 1,
    /// 右键。
    Right = 2,
    /// 中键。
    Middle = 3,
}

/// 输入事件细分类型。
#[repr(u8)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum InputEventKind {
    /// 绝对指针坐标移动。
    PointerMove = 1,
    /// 鼠标按键按下。
    MouseDown = 2,
    /// 鼠标按键抬起。
    MouseUp = 3,
    /// 鼠标滚轮滚动（`value` 为带符号刻度，如 `±120`）。
    MouseWheel = 4,
    /// 虚拟键码按下（`code` 为 Win32 `VK_*`）。
    KeyDown = 5,
    /// 虚拟键码抬起（`code` 为 Win32 `VK_*`）。
    KeyUp = 6,
}

/// 宿主发往游戏进程的输入事件负载。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct InputEventPayload {
    /// 目标窗口标识（`0` 表示当前前台游戏窗口）。
    pub window_id: u64,
    /// 游戏画面空间 X 坐标。
    pub x: i32,
    /// 游戏画面空间 Y 坐标。
    pub y: i32,
    /// 按键码（[`MouseButton`] 或 Win32 `VK_*`）。
    pub code: u32,
    /// 附加数值（如滚轮 delta）。
    pub value: i32,
    /// 事件细分类型（[`InputEventKind`] 底层值）。
    pub kind: u8,
    /// 显式对齐填充字节（消除隐式末尾 padding，使结构体总大小固定为 32 字节）。
    pub reserved: [u8; 7],
}

/// 宿主输入活跃状态负载（用于通知游戏侧解除 Present 限速并暂时关闭忙等调控）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct InputActivityPayload {
    /// `1` 表示当前有手指按下或按键按住，`0` 表示全部抬起。
    pub active: u32,
    /// 单调递增序列号。
    pub sequence: u32,
}

/// 生命周期与音频控制指令。
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LifecycleCommand {
    /// 应用进入前台，恢复音频流与正常帧率。
    ResumeForeground = 1,
    /// 应用准备切入后台：先暂停音频流并刷空缓冲，随后宿主将对进程组发 `SIGSTOP`。
    PrepareBackground = 2,
    /// 请求游戏会话有序退出。
    RequestShutdown = 3,
}

/// 生命周期控制消息负载（宿主进程 → 游戏进程）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct LifecycleCmdPayload {
    /// 指令值（[`LifecycleCommand`] 底层值）。
    pub command: u32,
    /// 会话纪元号，用于过滤过期切换通知。
    pub epoch: u32,
}

/// 游戏进程性能与忙等统计上报负载（喂给宿主 ADPF `APerformanceHintSession`）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PerfReportPayload {
    /// 最近一帧实际 CPU+GPU 工作耗时（纳秒）。
    pub frame_work_ns: u64,
    /// 目标帧间隔（纳秒）。
    pub target_duration_ns: u64,
    /// 采样周期内触发忙等微睡的次数。
    pub throttled_spins: u32,
    /// 采样周期内被去重跳过的重复帧数量。
    pub deduplicated_frames: u32,
}

/// 零隐式填充、可按原始字节安全传输的协议结构体标记 trait。
///
/// # Safety
/// 实现类型必须是 `#[repr(C)]`、无隐式未初始化 padding 字节，且任意位模式均合法（全部字段为整数或整数数组）。
pub unsafe trait WirePod: Copy + Sized {
    /// 将结构体借用为原始字节切片，用于写入 Unix socket。
    #[must_use]
    fn as_wire_bytes(&self) -> &[u8] {
        // SAFETY: `Self` 实现了 `WirePod`，无任何未初始化填充字节，生命周期绑定于 `self`。
        unsafe {
            core::slice::from_raw_parts(
                core::ptr::from_ref(self).cast::<u8>(),
                core::mem::size_of::<Self>(),
            )
        }
    }

    /// 从精确长度的原始字节切片反序列化出结构体副本（容忍未对齐缓冲区）。
    fn from_wire_bytes(bytes: &[u8]) -> Result<Self, ProtocolError> {
        let expected = core::mem::size_of::<Self>();
        if bytes.len() != expected {
            return Err(ProtocolError::PayloadSizeMismatch {
                expected,
                found: bytes.len(),
            });
        }
        // SAFETY: 已校验 `bytes.len() == size_of::<Self>()`，且 `Self` 任意位模式均为有效值；
        // `read_unaligned` 不要求输入切片满足 `align_of::<Self>()`。
        Ok(unsafe { core::ptr::read_unaligned(bytes.as_ptr().cast::<Self>()) })
    }
}

// SAFETY: 以下协议结构体均为 `#[repr(C)]`，仅包含原始整数与定长数组，且无任何隐式对齐间隙。
unsafe impl WirePod for PacketHeader {}
// SAFETY: 同上，8 字节无间隙。
unsafe impl WirePod for HandshakePayload {}
// SAFETY: 同上，16 字节无间隙。
unsafe impl WirePod for HandshakeAckPayload {}
// SAFETY: 同上，32 字节无间隙。
unsafe impl WirePod for BufferRegisterPayload {}
// SAFETY: 同上，16 字节无间隙。
unsafe impl WirePod for DirtyRect {}
// SAFETY: 同上，296 字节无间隙。
unsafe impl WirePod for FramePresentPayload {}
// SAFETY: 同上，32 字节无间隙。
unsafe impl WirePod for WindowGeometryPayload {}
// SAFETY: 同上，32 字节（含显式 `reserved: [u8; 7]`）无间隙。
unsafe impl WirePod for InputEventPayload {}
// SAFETY: 同上，8 字节无间隙。
unsafe impl WirePod for InputActivityPayload {}
// SAFETY: 同上，8 字节无间隙。
unsafe impl WirePod for LifecycleCmdPayload {}
// SAFETY: 同上，24 字节无间隙。
unsafe impl WirePod for PerfReportPayload {}

/// 与某个 [`MessageKind`] 一一对应的消息负载。
pub trait Payload: WirePod {
    /// 该负载对应的消息类型。
    const KIND: MessageKind;
}

impl Payload for HandshakePayload {
    const KIND: MessageKind = MessageKind::Handshake;
}
impl Payload for HandshakeAckPayload {
    const KIND: MessageKind = MessageKind::HandshakeAck;
}
impl Payload for BufferRegisterPayload {
    const KIND: MessageKind = MessageKind::BufferRegister;
}
impl Payload for FramePresentPayload {
    const KIND: MessageKind = MessageKind::FramePresent;
}
impl Payload for WindowGeometryPayload {
    const KIND: MessageKind = MessageKind::WindowGeometry;
}
impl Payload for InputEventPayload {
    const KIND: MessageKind = MessageKind::InputEvent;
}
impl Payload for InputActivityPayload {
    const KIND: MessageKind = MessageKind::InputActivity;
}
impl Payload for LifecycleCmdPayload {
    const KIND: MessageKind = MessageKind::LifecycleCmd;
}
impl Payload for PerfReportPayload {
    const KIND: MessageKind = MessageKind::PerfReport;
}

/// 单条消息（包头 + 最大负载）的最大字节数，收发缓冲区按此分配即可。
pub const MAX_MESSAGE_SIZE: usize = PacketHeader::SIZE + core::mem::size_of::<FramePresentPayload>();

/// 把包头与负载编码进 `out`，返回写入的字节数。不分配内存。
///
/// `attached_fds` 只写进包头，fd 本身由传输层经 `SCM_RIGHTS` 随同一条消息发送。
pub fn encode_message<P: Payload>(
    payload: &P,
    attached_fds: u16,
    out: &mut [u8],
) -> Result<usize, ProtocolError> {
    let body = payload.as_wire_bytes();
    let needed = PacketHeader::SIZE + body.len();
    if out.len() < needed {
        return Err(ProtocolError::BufferTooSmall {
            needed,
            available: out.len(),
        });
    }
    // 负载大小是编译期常量且远小于 u32::MAX。
    let header = PacketHeader::new(P::KIND, body.len() as u32, attached_fds);
    out[..PacketHeader::SIZE].copy_from_slice(header.as_wire_bytes());
    out[PacketHeader::SIZE..needed].copy_from_slice(body);
    Ok(needed)
}

/// 解析并校验位于 `bytes` 开头的包头，返回包头与消息类型。
pub fn decode_header(bytes: &[u8]) -> Result<(PacketHeader, MessageKind), ProtocolError> {
    let Some(raw) = bytes.get(..PacketHeader::SIZE) else {
        return Err(ProtocolError::PayloadSizeMismatch {
            expected: PacketHeader::SIZE,
            found: bytes.len(),
        });
    };
    let header = PacketHeader::from_wire_bytes(raw)?;
    let kind = header.validate()?;
    Ok((header, kind))
}

/// 从完整消息（包头 + 负载）中取出指定类型的负载，校验类型与长度。
pub fn decode_payload<P: Payload>(message: &[u8]) -> Result<P, ProtocolError> {
    let (header, kind) = decode_header(message)?;
    if kind != P::KIND {
        return Err(ProtocolError::UnknownKind(header.kind));
    }
    let end = PacketHeader::SIZE + header.payload_len as usize;
    let Some(body) = message.get(PacketHeader::SIZE..end) else {
        return Err(ProtocolError::PayloadSizeMismatch {
            expected: end,
            found: message.len(),
        });
    };
    P::from_wire_bytes(body)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn packet_header_roundtrip_and_validation() {
        assert_eq!(PacketHeader::SIZE, 16);
        let hdr = PacketHeader::new(
            MessageKind::FramePresent,
            core::mem::size_of::<FramePresentPayload>() as u32,
            1,
        );
        assert_eq!(hdr.validate(), Ok(MessageKind::FramePresent));

        let mut bad_ver = hdr;
        bad_ver.version = PROTOCOL_VERSION + 1;
        assert_eq!(
            bad_ver.validate(),
            Err(ProtocolError::VersionMismatch {
                expected: PROTOCOL_VERSION,
                found: PROTOCOL_VERSION + 1,
            })
        );
    }

    #[test]
    fn dirty_rects_collapse_to_bounding_box_on_overflow() {
        let mut frame = FramePresentPayload::full_frame(
            0x1001,
            0,
            1,
            1280,
            720,
            SurfaceBackend::GdiWindowSurface,
            42,
        );
        for i in 0..MAX_DIRTY_RECTS {
            let offset = (i as u32) * 10;
            frame.push_dirty_rect(DirtyRect::new(offset, offset, 8, 8));
        }
        assert_eq!(frame.dirty_count as usize, MAX_DIRTY_RECTS);

        // 第 17 个脏矩形触发外接包围盒折叠
        frame.push_dirty_rect(DirtyRect::new(200, 300, 20, 40));
        assert_eq!(frame.dirty_count, 1);
        assert_eq!(frame.dirty_rects[0], DirtyRect::new(0, 0, 220, 340));
    }

    #[test]
    fn wire_pod_sizes_match_c_header() {
        assert_eq!(core::mem::size_of::<PacketHeader>(), 16);
        assert_eq!(core::mem::size_of::<HandshakePayload>(), 8);
        assert_eq!(core::mem::size_of::<HandshakeAckPayload>(), 16);
        assert_eq!(core::mem::size_of::<BufferRegisterPayload>(), 32);
        assert_eq!(core::mem::size_of::<DirtyRect>(), 16);
        assert_eq!(core::mem::size_of::<FramePresentPayload>(), 296);
        assert_eq!(core::mem::size_of::<WindowGeometryPayload>(), 32);
        assert_eq!(core::mem::size_of::<InputEventPayload>(), 32);
        assert_eq!(core::mem::size_of::<InputActivityPayload>(), 8);
        assert_eq!(core::mem::size_of::<LifecycleCmdPayload>(), 8);
        assert_eq!(core::mem::size_of::<PerfReportPayload>(), 24);

        let evt = InputEventPayload {
            window_id: 0x1234,
            x: 640,
            y: 360,
            code: MouseButton::Left as u32,
            value: 0,
            kind: InputEventKind::MouseDown as u8,
            reserved: [0; 7],
        };
        let bytes = evt.as_wire_bytes();
        assert_eq!(InputEventPayload::from_wire_bytes(bytes), Ok(evt));
    }

    #[test]
    fn encode_decode_message_roundtrip() {
        let mut buf = [0u8; MAX_MESSAGE_SIZE];
        let cmd = LifecycleCmdPayload {
            command: LifecycleCommand::PrepareBackground as u32,
            epoch: 7,
        };
        let len = encode_message(&cmd, 0, &mut buf).expect("buffer is large enough");
        assert_eq!(len, PacketHeader::SIZE + 8);
        let (header, kind) = decode_header(&buf[..len]).expect("valid header");
        assert_eq!(kind, MessageKind::LifecycleCmd);
        assert_eq!(header.payload_len, 8);
        assert_eq!(decode_payload::<LifecycleCmdPayload>(&buf[..len]), Ok(cmd));
        assert!(decode_payload::<InputActivityPayload>(&buf[..len]).is_err());

        let mut small = [0u8; 8];
        assert_eq!(
            encode_message(&cmd, 0, &mut small),
            Err(ProtocolError::BufferTooSmall {
                needed: 24,
                available: 8
            })
        );
    }
}
