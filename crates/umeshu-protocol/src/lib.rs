//! 游戏与宿主共用的控制协议，涵盖窗口几何、输入、生命周期与性能报告。
//! v1 另保留共享缓冲呈现实验的缓冲注册与帧提交消息。
//! C 头文件与本模块共同定义线上格式，传输由调用方实现。

#![no_std]

pub mod diagnostic;

/// 协议魔数 `"UMSH"`（小端 `0x4853_4D55`）。
pub const PROTOCOL_MAGIC: u32 = 0x4853_4D55;

/// 协议版本。两侧握手时比较，不一致即拒绝连接；任何不兼容的消息改动都要递增。
pub const PROTOCOL_VERSION: u32 = 2;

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
    /// 宿主向绘图进程交付新一代 Surface（携带代号、尺寸、生产者与交付方式）。
    SurfaceDelivered = 10,
    /// 宿主通知绘图进程立即停止指定代号的提交并释放窗口与交换链资源。
    SurfaceRelease = 11,
    /// 绘图进程回报指定代号 Surface 的附着、释放、呈帧或失败状态。
    SurfaceAck = 12,
    /// 宿主请求切换当前 Surface 的生产者（GDI CPU 缓冲与 Vulkan 交换链之间切换）。
    ProducerSwitch = 13,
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
            10 => Some(Self::SurfaceDelivered),
            11 => Some(Self::SurfaceRelease),
            12 => Some(Self::SurfaceAck),
            13 => Some(Self::ProducerSwitch),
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
    /// `umeshu_vk_loader` Vulkan 交换链层。
    VulkanWsi = 2,
    /// Wine `wineaaudio.drv` 音频驱动。
    WineAAudioDrv = 3,
    /// 独立跨进程渲染器（GDI CPU 缓冲或 Vulkan 交换链生产者）。
    ExternalRenderer = 4,
    /// 独立 `execve` 运行时探测进程。
    ExecProbe = 5,
}

impl ClientRole {
    /// 从原始 `u32` 解析客户端角色。
    #[must_use]
    pub const fn from_raw(raw: u32) -> Option<Self> {
        match raw {
            1 => Some(Self::WineAndroidDrv),
            2 => Some(Self::VulkanWsi),
            3 => Some(Self::WineAAudioDrv),
            4 => Some(Self::ExternalRenderer),
            5 => Some(Self::ExecProbe),
            _ => None,
        }
    }
}

/// 握手特性位：启用忙等调控。
pub const FEATURE_BUSY_WAIT_THROTTLE: u32 = 1 << 0;
/// 握手特性位：启用静止/无输入 Present 限速。
pub const FEATURE_PRESENT_PACER: u32 = 1 << 1;
/// macOS 客户端通过角色高位请求逐帧释放。仅支持该协议的宿主在解析角色前去除此位。
pub const ROLE_FLAG_FRAME_RELEASE: u32 = 0x8000_0000;
/// 宿主通过握手应答授权逐帧释放。双方均同意时，每次提交用 `frame_digest` 携带序号。
/// 读取结束后，宿主返回 `SurfaceAck`，状态为 `FramePresented`，`window_id` 与代数对应原帧，
/// `frame_number` 等于原序号。`status_code` 为零表示成功，非零表示失败。
pub const FEATURE_FRAME_RELEASE: u32 = 1 << 2;

/// 检查双方是否均同意逐帧释放。单侧声明保持原有 v2 语义。
#[must_use]
pub const fn frame_release_negotiated(client_role: u32, feature_flags: u32) -> bool {
    client_role & ROLE_FLAG_FRAME_RELEASE != 0 && feature_flags & FEATURE_FRAME_RELEASE != 0
}

/// 握手请求负载（游戏进程 → 宿主进程）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HandshakePayload {
    /// 发送方进程 PID。
    pub pid: u32,
    /// 发送方角色：`1` = `wineandroid.drv`，`2` = `umeshu_vk_loader`，`3` = `wineaaudio.drv`。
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
    /// Wine `wineandroid.drv` 的 GDI / DirectDraw 窗口表面（CPU 缓冲接口）。
    GdiWindowSurface = 1,
    /// `umeshu_vk_loader` 的 Vulkan 交换链。
    VulkanSwapchain = 2,
}

impl SurfaceBackend {
    /// 从原始 `u32` 解析后端类型。
    #[must_use]
    pub const fn from_raw(raw: u32) -> Option<Self> {
        match raw {
            1 => Some(Self::GdiWindowSurface),
            2 => Some(Self::VulkanSwapchain),
            _ => None,
        }
    }
}

/// Surface 跨进程交付方式（用于记录 Android 14+ Binder `AParcel`、Android 13 AIDL 与共享缓冲回退）。
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SurfaceDeliveryMode {
    /// API 34+ 原生 Binder `AParcel`（`ANativeWindow_writeToParcel` / `ANativeWindow_readFromParcel`）。
    BinderAParcel = 1,
    /// Android 13+ AIDL 传递 `Surface` 并在绘图进程调用 `ANativeWindow_fromSurface`。
    BinderJavaSurface = 2,
    /// 窗口直接交付失败时，退回经 Unix socket 传递共享 `AHardwareBuffer` 的实验路径。
    SharedAhbFallback = 3,
}

impl SurfaceDeliveryMode {
    /// 从原始 `u32` 解析交付方式。
    #[must_use]
    pub const fn from_raw(raw: u32) -> Option<Self> {
        match raw {
            1 => Some(Self::BinderAParcel),
            2 => Some(Self::BinderJavaSurface),
            3 => Some(Self::SharedAhbFallback),
            _ => None,
        }
    }
}

/// 宿主请求释放当前 Surface 的原因。
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SurfaceReleaseReason {
    /// `SurfaceHolder.Callback.surfaceDestroyed` 触发销毁。
    Destroyed = 1,
    /// 旋转、配置变化或强制重建触发新代替换。
    Recreated = 2,
    /// 需要在 GDI CPU 缓冲与 Vulkan 交换链生产者之间切换。
    ProducerSwitch = 3,
    /// 应用切入后台，要求停止提交并释放生产者占用。
    Background = 4,
    /// 会话有序退出。
    Shutdown = 5,
}

impl SurfaceReleaseReason {
    /// 从原始 `u32` 解析释放原因。
    #[must_use]
    pub const fn from_raw(raw: u32) -> Option<Self> {
        match raw {
            1 => Some(Self::Destroyed),
            2 => Some(Self::Recreated),
            3 => Some(Self::ProducerSwitch),
            4 => Some(Self::Background),
            5 => Some(Self::Shutdown),
            _ => None,
        }
    }
}

/// 绘图进程对指定代号 Surface 的确认状态。
#[repr(u32)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SurfaceAckState {
    /// 绘图进程已成功获取该代号窗口并建立目标生产者。
    Attached = 1,
    /// 绘图进程已停止提交并释放该代号关联的交换链与 `ANativeWindow` 引用。
    Released = 2,
    /// 该代号附着或呈现失败，具体错误码见 `status_code`。
    Failed = 3,
    /// 绘图进程已成功提交一帧，上报帧号、绘图进程号及当前高亮色块。
    FramePresented = 4,
}

impl SurfaceAckState {
    /// 从原始 `u32` 解析确认状态。
    #[must_use]
    pub const fn from_raw(raw: u32) -> Option<Self> {
        match raw {
            1 => Some(Self::Attached),
            2 => Some(Self::Released),
            3 => Some(Self::Failed),
            4 => Some(Self::FramePresented),
            _ => None,
        }
    }
}

/// Surface 交付与切换附加标志：Vulkan 生产者优先加载用户提供的 Turnip 驱动库。
pub const SURFACE_FLAG_USE_TURNIP: u32 = 1 << 0;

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
    /// 默认携带内容摘要，协商 [FEATURE_FRAME_RELEASE] 后携带帧序号。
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
    /// 次级弹窗或对话框窗口可见（不得覆盖主画布尺寸）。
    VisiblePopup = 4,
}

/// 窗口几何标志位：次级弹窗/对话框（携带于 [`WindowGeometryPayload::reserved`]，v2 向后兼容）。
pub const WINDOW_FLAG_POPUP: u32 = 1 << 0;
/// 窗口几何标志位：模态对话框（优先接收输入命中，不受主窗口禁用阻断）。
pub const WINDOW_FLAG_MODAL: u32 = 1 << 1;
/// 窗口几何标志位：窗口当前处于 `WS_DISABLED` 禁用态。
pub const WINDOW_FLAG_DISABLED: u32 = 1 << 2;
/// 窗口几何标志位：Vulkan Swapchain 已销毁或隐藏，允许 GDI 帧立即恢复呈现。
pub const WINDOW_FLAG_SWAPCHAIN_INACTIVE: u32 = 1 << 3;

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
    /// Unicode / IME 字符输入（`code` 为 Unicode 标量值 `U+0001..=U+10FFFF`，不含代理项）。
    UnicodeChar = 7,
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

/// 宿主向绘图进程交付新一代 Surface 的控制负载（宿主进程 → 绘图/游戏进程）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct SurfaceDeliveredPayload {
    /// 目标窗口标识（阶段 0 原型固定为 `1`，后续对应 Win32 `HWND`）。
    pub window_id: u64,
    /// 单调递增的 Surface 代号（每次创建/重建递增，用于过滤旧代事件）。
    pub surface_generation: u32,
    /// Surface 物理宽度（像素）。
    pub width: u32,
    /// Surface 物理高度（像素）。
    pub height: u32,
    /// 目标生产者类型（[`SurfaceBackend`] 底层值）。
    pub producer: u32,
    /// 本次窗口交付采用的路径（[`SurfaceDeliveryMode`] 底层值）。
    pub delivery_mode: u32,
    /// 附加位标志（如 [`SURFACE_FLAG_USE_TURNIP`]）。
    pub flags: u32,
}

/// 宿主通知绘图进程停止提交并释放指定代号 Surface 的控制负载（宿主进程 → 绘图/游戏进程）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct SurfaceReleasePayload {
    /// 目标窗口标识。
    pub window_id: u64,
    /// 需要停止提交并释放的 Surface 代号。
    pub surface_generation: u32,
    /// 释放原因（[`SurfaceReleaseReason`] 底层值）。
    pub reason: u32,
}

/// 绘图进程回报 Surface 生命周期与呈帧状态的负载（绘图/游戏进程 → 宿主进程）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct SurfaceAckPayload {
    /// 目标窗口标识。
    pub window_id: u64,
    /// 当前代号内单调递增的已提交帧号（非呈帧确认时为 `0`）。
    pub frame_number: u64,
    /// 该确认对应的 Surface 代号。
    pub surface_generation: u32,
    /// 确认状态（[`SurfaceAckState`] 底层值）。
    pub state: u32,
    /// 实际生效的生产者类型（[`SurfaceBackend`] 底层值）。
    pub producer: u32,
    /// 绘图进程真实 PID（用于验收跨进程呈现，必须不同于宿主 PID）。
    pub renderer_pid: u32,
    /// 阶段 0 色块原型当前高亮色块编号（`0..15`，无选中时为 `-1`）。
    pub active_tile: i32,
    /// 状态码：`0` 表示成功，负值表示错误码或 `VkResult`。
    pub status_code: i32,
}

/// 宿主请求在指定代号上切换生产者的控制负载（宿主进程 → 绘图/游戏进程）。
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ProducerSwitchPayload {
    /// 目标窗口标识。
    pub window_id: u64,
    /// 目标 Surface 代号。
    pub surface_generation: u32,
    /// 切换后的生产者类型（[`SurfaceBackend`] 底层值）。
    pub target_producer: u32,
    /// 附加位标志（如 [`SURFACE_FLAG_USE_TURNIP`]）。
    pub flags: u32,
    /// 保留对齐字段（必须置 `0`）。
    pub reserved: u32,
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
// SAFETY: 同上，32 字节无间隙。
unsafe impl WirePod for SurfaceDeliveredPayload {}
// SAFETY: 同上，16 字节无间隙。
unsafe impl WirePod for SurfaceReleasePayload {}
// SAFETY: 同上，40 字节无间隙。
unsafe impl WirePod for SurfaceAckPayload {}
// SAFETY: 同上，24 字节无间隙。
unsafe impl WirePod for ProducerSwitchPayload {}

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
impl Payload for SurfaceDeliveredPayload {
    const KIND: MessageKind = MessageKind::SurfaceDelivered;
}
impl Payload for SurfaceReleasePayload {
    const KIND: MessageKind = MessageKind::SurfaceRelease;
}
impl Payload for SurfaceAckPayload {
    const KIND: MessageKind = MessageKind::SurfaceAck;
}
impl Payload for ProducerSwitchPayload {
    const KIND: MessageKind = MessageKind::ProducerSwitch;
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
        assert_eq!(core::mem::size_of::<SurfaceDeliveredPayload>(), 32);
        assert_eq!(core::mem::size_of::<SurfaceReleasePayload>(), 16);
        assert_eq!(core::mem::size_of::<SurfaceAckPayload>(), 40);
        assert_eq!(core::mem::size_of::<ProducerSwitchPayload>(), 24);

        let ack = SurfaceAckPayload {
            window_id: 1,
            frame_number: 42,
            surface_generation: 3,
            state: SurfaceAckState::FramePresented as u32,
            producer: SurfaceBackend::VulkanSwapchain as u32,
            renderer_pid: 9999,
            active_tile: 7,
            status_code: 0,
        };
        let mut msg = [0u8; MAX_MESSAGE_SIZE];
        let n = encode_message(&ack, 0, &mut msg).expect("encode surface ack");
        assert_eq!(decode_payload::<SurfaceAckPayload>(&msg[..n]), Ok(ack));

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

        let ime = InputEventPayload {
            window_id: 1,
            x: 0,
            y: 0,
            code: 'あ' as u32,
            value: 1,
            kind: InputEventKind::UnicodeChar as u8,
            reserved: [0; 7],
        };
        assert_eq!(InputEventPayload::from_wire_bytes(ime.as_wire_bytes()), Ok(ime));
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

#[test]
fn frame_release_requires_both_v2_peers_to_opt_in() {
    let role = ClientRole::ExternalRenderer as u32;
    let flagged = role | ROLE_FLAG_FRAME_RELEASE;
    let existing = FEATURE_BUSY_WAIT_THROTTLE | FEATURE_PRESENT_PACER;
    assert_eq!(
        ClientRole::from_raw(role),
        Some(ClientRole::ExternalRenderer)
    );
    assert_eq!(ClientRole::from_raw(flagged), None);
    assert_eq!(
        ClientRole::from_raw(flagged & !ROLE_FLAG_FRAME_RELEASE),
        ClientRole::from_raw(role)
    );
    assert!(!frame_release_negotiated(role, existing));
    assert!(!frame_release_negotiated(
        role,
        existing | FEATURE_FRAME_RELEASE
    ));
    assert!(!frame_release_negotiated(flagged, existing));
    assert!(frame_release_negotiated(
        flagged,
        existing | FEATURE_FRAME_RELEASE
    ));
}
