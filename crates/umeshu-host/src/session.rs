//! 主窗口的 Surface 生命周期、输入映射与控制消息。

use crate::geometry::{Letterbox, Rect, ScalingMode, Size};
use crate::transport::PeerInfo;
use umeshu_protocol::{
    InputEventKind, InputEventPayload, LifecycleCmdPayload, LifecycleCommand,
    ProducerSwitchPayload, SURFACE_FLAG_USE_TURNIP, SurfaceAckPayload, SurfaceAckState,
    SurfaceBackend, SurfaceDeliveredPayload, SurfaceDeliveryMode, SurfaceReleasePayload,
    SurfaceReleaseReason,
};

/// 诊断网格列数。
pub const DIAGNOSTIC_GRID_COLS: u32 = 4;
/// 诊断网格行数。
pub const DIAGNOSTIC_GRID_ROWS: u32 = 4;
/// 主窗口的协议标识。
pub const PRIMARY_WINDOW_ID: u64 = 1;

/// 宿主记录的当前 Surface 生命周期状态。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SurfaceLifecycleState {
    /// 尚未交付窗口，或绘图进程已释放窗口。
    Detached,
    /// 已发出交付消息，等待绘图进程确认。
    Attaching {
        /// 本次交付的代号。
        generation: u32,
        /// 请求连接窗口的生产者。
        producer: SurfaceBackend,
        /// 本次交付窗口的方式。
        delivery_mode: SurfaceDeliveryMode,
    },
    /// 绘图进程已连接当前窗口。
    Active {
        /// 已连接窗口的代号。
        generation: u32,
        /// 当前连接的生产者。
        producer: SurfaceBackend,
        /// 当前窗口的交付方式。
        delivery_mode: SurfaceDeliveryMode,
        /// 确认附着或呈帧的绘图进程号。
        renderer_pid: u32,
        /// 绘图进程最近确认的帧号。
        last_frame: u64,
        /// 最近确认的高亮色块，未选中时为 `-1`。
        active_tile: i32,
    },
    /// 已请求生产者停止提交并释放窗口。
    Releasing {
        /// 待释放窗口的代号。
        generation: u32,
        /// 宿主请求释放的原因。
        reason: SurfaceReleaseReason,
    },
    /// 绘图进程报告附着或呈帧失败。
    Failed {
        /// 发生错误的窗口代号。
        generation: u32,
        /// 绘图进程上报的状态码。
        status_code: i32,
    },
}

/// 宿主处理一条 Surface 确认消息的结果。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AckDisposition {
    /// 已接受当前窗口的确认。
    Accepted {
        /// 被确认的窗口代号。
        generation: u32,
        /// 绘图进程确认的状态。
        state: SurfaceAckState,
    },
    /// 旧代确认已被丢弃。
    IgnoredStale {
        /// 对端发来的代号。
        received_generation: u32,
        /// 宿主正在管理的代号。
        current_generation: u32,
    },
    /// 确认与当前窗口或生命周期不符，保存原始确认状态值。
    InvalidState(u32),
}

/// 管理一个主窗口的交付、绘图进程确认以及视口输入映射。
#[derive(Debug)]
pub struct HostSession {
    content_size: Size,
    view_size: Size,
    scaling_mode: ScalingMode,
    letterbox: Option<Letterbox>,
    current_generation: u32,
    lifecycle_epoch: u32,
    active_producer: SurfaceBackend,
    use_turnip: bool,
    state: SurfaceLifecycleState,
    peer: Option<PeerInfo>,
}

impl HostSession {
    /// 创建尚未交付窗口的会话；首次设置视图尺寸后才可映射输入。
    pub fn new(content_size: Size) -> Self {
        Self {
            content_size,
            view_size: Size::default(),
            scaling_mode: ScalingMode::Fit,
            letterbox: None,
            current_generation: 0,
            lifecycle_epoch: 0,
            active_producer: SurfaceBackend::GdiWindowSurface,
            use_turnip: false,
            state: SurfaceLifecycleState::Detached,
            peer: None,
        }
    }

    /// 更新视图尺寸，返回内容在视图中的目标矩形。
    pub fn set_view_size(&mut self, view_size: Size) -> Option<Rect> {
        self.view_size = view_size;
        self.letterbox = Letterbox::layout(self.content_size, self.view_size, self.scaling_mode);
        self.letterbox.map(|lb| lb.dst_rect())
    }

    /// 更新游戏内容尺寸，并按当前视图与缩放模式重新计算目标矩形。
    pub fn set_content_size(&mut self, content_size: Size) -> Option<Rect> {
        self.content_size = content_size;
        self.letterbox = Letterbox::layout(self.content_size, self.view_size, self.scaling_mode);
        self.letterbox.map(|lb| lb.dst_rect())
    }

    /// 更新视口缩放模式；当视图尺寸非空时按新模式重算目标矩形。
    pub fn set_scaling_mode(&mut self, mode: ScalingMode) -> Option<Rect> {
        self.scaling_mode = mode;
        if self.view_size.is_empty() {
            self.letterbox = None;
            return None;
        }
        self.letterbox = Letterbox::layout(self.content_size, self.view_size, self.scaling_mode);
        self.letterbox.map(|lb| lb.dst_rect())
    }

    /// 返回当前使用的视口缩放模式。
    #[must_use]
    pub const fn scaling_mode(&self) -> ScalingMode {
        self.scaling_mode
    }

    /// 将视图触点映射为内容像素坐标和色块编号；黑边上的点钳制到内容边缘。
    pub fn map_touch(&self, view_x: f32, view_y: f32) -> Option<(i32, i32, i32)> {
        if !view_x.is_finite() || !view_y.is_finite() {
            return None;
        }
        let (x, y) = self.letterbox?.view_to_content(view_x, view_y);
        Some((x, y, Self::tile_at(x, y, self.content_size)))
    }

    /// 返回从左到右、从上到下编号的色块（0 至 15）；空内容返回 `-1`。
    pub fn tile_at(content_x: i32, content_y: i32, content: Size) -> i32 {
        if content.is_empty() {
            return -1;
        }
        let index = |pixel: i32, extent: u32, count: u32| {
            let pixel = (pixel.max(0) as u32).min(extent - 1);
            (u64::from(pixel) * u64::from(count) / u64::from(extent)) as u32
        };
        (index(content_y, content.height, DIAGNOSTIC_GRID_ROWS) * DIAGNOSTIC_GRID_COLS
            + index(content_x, content.width, DIAGNOSTIC_GRID_COLS)) as i32
    }

    /// 为新窗口分配代号并生成交付消息。代号耗尽时必须创建新会话。
    pub fn begin_surface(
        &mut self,
        view_size: Size,
        producer: SurfaceBackend,
        delivery_mode: SurfaceDeliveryMode,
        use_turnip: bool,
    ) -> SurfaceDeliveredPayload {
        self.current_generation = self
            .current_generation
            .checked_add(1)
            .expect("Surface 代号已耗尽");
        self.set_view_size(view_size);
        self.active_producer = producer;
        self.use_turnip = use_turnip;
        self.state = SurfaceLifecycleState::Attaching {
            generation: self.current_generation,
            producer,
            delivery_mode,
        };
        SurfaceDeliveredPayload {
            window_id: PRIMARY_WINDOW_ID,
            surface_generation: self.current_generation,
            width: view_size.width,
            height: view_size.height,
            producer: self.active_producer as u32,
            delivery_mode: delivery_mode as u32,
            flags: self.surface_flags(),
        }
    }

    fn surface_flags(&self) -> u32 {
        if self.use_turnip {
            SURFACE_FLAG_USE_TURNIP
        } else {
            0
        }
    }

    /// 开始释放当前代窗口；尚未交付或已释放时返回 `None`。
    pub fn begin_release(&mut self, reason: SurfaceReleaseReason) -> Option<SurfaceReleasePayload> {
        if self.state == SurfaceLifecycleState::Detached {
            return None;
        }
        self.state = SurfaceLifecycleState::Releasing {
            generation: self.current_generation,
            reason,
        };
        Some(SurfaceReleasePayload {
            window_id: PRIMARY_WINDOW_ID,
            surface_generation: self.current_generation,
            reason: reason as u32,
        })
    }

    /// 生成当前代的切换消息；有生产者连接或正在附着时，须先发释放消息并等待释放确认。
    pub fn plan_producer_switch(
        &mut self,
        target: SurfaceBackend,
        use_turnip: bool,
    ) -> (Option<SurfaceReleasePayload>, ProducerSwitchPayload) {
        let release = match self.state {
            SurfaceLifecycleState::Active { .. } | SurfaceLifecycleState::Attaching { .. } => {
                self.begin_release(SurfaceReleaseReason::ProducerSwitch)
            }
            _ => None,
        };
        self.use_turnip = use_turnip;
        (
            release,
            ProducerSwitchPayload {
                window_id: PRIMARY_WINDOW_ID,
                surface_generation: self.current_generation,
                target_producer: target as u32,
                flags: self.surface_flags(),
                reserved: 0,
            },
        )
    }

    /// 处理当前代确认；先丢弃旧代消息，拒绝未知代号及释放期间迟到的呈帧确认。
    pub fn handle_surface_ack(&mut self, ack: SurfaceAckPayload) -> AckDisposition {
        let generation = self.current_generation;
        if ack.surface_generation < generation {
            return AckDisposition::IgnoredStale {
                received_generation: ack.surface_generation,
                current_generation: generation,
            };
        }
        let invalid = AckDisposition::InvalidState(ack.state);
        if ack.surface_generation != generation
            || self.state == SurfaceLifecycleState::Detached
            || ack.window_id != PRIMARY_WINDOW_ID
        {
            return invalid;
        }
        let Some(state) = SurfaceAckState::from_raw(ack.state) else {
            return invalid;
        };
        self.state = match state {
            SurfaceAckState::Attached | SurfaceAckState::FramePresented => {
                let (SurfaceLifecycleState::Attaching { delivery_mode, .. }
                | SurfaceLifecycleState::Active { delivery_mode, .. }) = self.state
                else {
                    return invalid;
                };
                if ack.producer != self.active_producer as u32 {
                    return invalid;
                }
                SurfaceLifecycleState::Active {
                    generation,
                    producer: self.active_producer,
                    delivery_mode,
                    renderer_pid: ack.renderer_pid,
                    last_frame: ack.frame_number,
                    active_tile: ack.active_tile,
                }
            }
            SurfaceAckState::Released => SurfaceLifecycleState::Detached,
            SurfaceAckState::Failed => SurfaceLifecycleState::Failed {
                generation,
                status_code: ack.status_code,
            },
        };
        AckDisposition::Accepted { generation, state }
    }

    /// 生成带递增纪元号的生命周期指令。纪元耗尽时必须创建新会话。
    pub fn next_lifecycle_cmd(&mut self, command: LifecycleCommand) -> LifecycleCmdPayload {
        self.lifecycle_epoch = self
            .lifecycle_epoch
            .checked_add(1)
            .expect("生命周期纪元已耗尽");
        LifecycleCmdPayload {
            command: command as u32,
            epoch: self.lifecycle_epoch,
        }
    }

    /// 按当前视口生成发往主窗口的输入消息。
    pub fn make_input_event(
        &self,
        kind: InputEventKind,
        view_x: f32,
        view_y: f32,
        code: u32,
        value: i32,
    ) -> Option<InputEventPayload> {
        let (x, y, _) = self.map_touch(view_x, view_y)?;
        Some(InputEventPayload {
            window_id: PRIMARY_WINDOW_ID,
            x,
            y,
            code,
            value,
            kind: kind as u8,
            reserved: [0; 7],
        })
    }

    /// 最近一次交付的代号；首次交付前为零。
    pub fn current_generation(&self) -> u32 {
        self.current_generation
    }
    /// 当前窗口的生命周期状态。
    pub fn state(&self) -> SurfaceLifecycleState {
        self.state
    }
    /// 当前显示与输入共用的视口变换。
    pub fn letterbox(&self) -> Option<Letterbox> {
        self.letterbox
    }
    /// 保存已完成握手的对端信息。
    pub fn set_peer(&mut self, peer: PeerInfo) {
        self.peer = Some(peer);
    }
    /// 返回已完成握手的对端信息。
    pub fn peer(&self) -> Option<PeerInfo> {
        self.peer
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::transport::{Connection, accept_handshake};
    use std::os::unix::net::UnixStream;
    use std::time::Duration;
    use umeshu_protocol::{ClientRole, HandshakeAckPayload, HandshakePayload};

    const GDI: SurfaceBackend = SurfaceBackend::GdiWindowSurface;
    const MODE: SurfaceDeliveryMode = SurfaceDeliveryMode::BinderAParcel;
    const PORTRAIT: Size = Size::new(400, 800);
    const LANDSCAPE: Size = Size::new(800, 400);

    fn ack(delivery: SurfaceDeliveredPayload, state: SurfaceAckState) -> SurfaceAckPayload {
        SurfaceAckPayload {
            window_id: delivery.window_id,
            frame_number: 0,
            surface_generation: delivery.surface_generation,
            state: state as u32,
            producer: delivery.producer,
            renderer_pid: 42,
            active_tile: -1,
            status_code: 0,
        }
    }

    #[test]
    fn rotation_discards_old_acks_without_losing_current_frame() {
        let mut session = HostSession::new(LANDSCAPE);
        assert_eq!(session.begin_release(SurfaceReleaseReason::Destroyed), None);
        let old = session.begin_surface(PORTRAIT, GDI, MODE, false);
        assert_eq!(
            old,
            SurfaceDeliveredPayload {
                window_id: 1,
                surface_generation: 1,
                width: 400,
                height: 800,
                producer: GDI as u32,
                delivery_mode: MODE as u32,
                flags: 0
            }
        );
        session
            .begin_release(SurfaceReleaseReason::Destroyed)
            .unwrap();
        let released = ack(old, SurfaceAckState::Released);
        assert_eq!(
            session.handle_surface_ack(released),
            AckDisposition::Accepted {
                generation: 1,
                state: SurfaceAckState::Released
            }
        );
        assert_eq!(session.state(), SurfaceLifecycleState::Detached);
        let new = session.begin_surface(LANDSCAPE, GDI, MODE, false);
        assert_eq!(new.surface_generation, 2);
        let frame = SurfaceAckPayload {
            frame_number: 27,
            active_tile: 13,
            ..ack(new, SurfaceAckState::FramePresented)
        };
        assert_eq!(
            session.handle_surface_ack(frame),
            AckDisposition::Accepted {
                generation: 2,
                state: SurfaceAckState::FramePresented
            }
        );
        let active = SurfaceLifecycleState::Active {
            generation: 2,
            producer: GDI,
            delivery_mode: MODE,
            renderer_pid: 42,
            last_frame: 27,
            active_tile: 13,
        };
        for state in [
            SurfaceAckState::Attached,
            SurfaceAckState::Released,
            SurfaceAckState::FramePresented,
            SurfaceAckState::Failed,
        ] {
            assert_eq!(
                session.handle_surface_ack(ack(old, state)),
                AckDisposition::IgnoredStale {
                    received_generation: 1,
                    current_generation: 2
                }
            );
            assert_eq!(session.state(), active);
        }
        for invalid in [
            SurfaceAckPayload {
                surface_generation: 3,
                ..frame
            },
            SurfaceAckPayload { state: 99, ..frame },
            SurfaceAckPayload {
                window_id: 2,
                ..frame
            },
        ] {
            assert_eq!(
                session.handle_surface_ack(invalid),
                AckDisposition::InvalidState(invalid.state)
            );
            assert_eq!(session.state(), active);
        }
        let failed = SurfaceAckPayload {
            status_code: -7,
            ..ack(new, SurfaceAckState::Failed)
        };
        assert_eq!(
            session.handle_surface_ack(failed),
            AckDisposition::Accepted {
                generation: 2,
                state: SurfaceAckState::Failed
            }
        );
        assert_eq!(
            session.state(),
            SurfaceLifecycleState::Failed {
                generation: 2,
                status_code: -7
            }
        );
    }

    #[test]
    fn switch_releases_attaching_or_active_producer_first() {
        let vk = SurfaceBackend::VulkanSwapchain;
        for attached in [false, true] {
            let mut session = HostSession::new(LANDSCAPE);
            let old = session.begin_surface(PORTRAIT, GDI, MODE, false);
            if attached {
                session.handle_surface_ack(ack(old, SurfaceAckState::Attached));
            }
            let (release, switch) = session.plan_producer_switch(vk, true);
            assert_eq!(
                release.unwrap(),
                SurfaceReleasePayload {
                    window_id: 1,
                    surface_generation: 1,
                    reason: SurfaceReleaseReason::ProducerSwitch as u32
                }
            );
            assert_eq!(
                switch,
                ProducerSwitchPayload {
                    window_id: 1,
                    surface_generation: 1,
                    target_producer: vk as u32,
                    flags: SURFACE_FLAG_USE_TURNIP,
                    reserved: 0
                }
            );
            let late = ack(old, SurfaceAckState::FramePresented);
            assert_eq!(
                session.handle_surface_ack(late),
                AckDisposition::InvalidState(late.state)
            );
            assert_eq!(
                session.state(),
                SurfaceLifecycleState::Releasing {
                    generation: 1,
                    reason: SurfaceReleaseReason::ProducerSwitch
                }
            );
            session.handle_surface_ack(ack(old, SurfaceAckState::Released));
            assert_eq!(session.plan_producer_switch(vk, true).0, None);
            let new = session.begin_surface(PORTRAIT, vk, MODE, true);
            assert_eq!(
                (new.surface_generation, new.producer, new.flags),
                (2, vk as u32, SURFACE_FLAG_USE_TURNIP)
            );
        }
    }

    #[test]
    fn touch_tracks_all_tiles_across_rotation_and_resize() {
        let mut session = HostSession::new(Size::new(400, 400));
        assert_eq!(session.map_touch(0.0, 0.0), None);
        for (view, left, top) in [(PORTRAIT, 0, 200), (LANDSCAPE, 200, 0)] {
            let rect = session.set_view_size(view).unwrap();
            assert_eq!(
                (rect.x, rect.y, rect.width, rect.height),
                (left, top, 400, 400)
            );
            for row in 0..4 {
                for col in 0..4 {
                    let (x, y) = (100 * col, 100 * row);
                    assert_eq!(
                        session.map_touch((left + x) as f32, (top + y) as f32),
                        Some((x, y, row * 4 + col))
                    );
                }
            }
            assert_eq!(session.map_touch(1000.0, 1000.0), Some((399, 399, 15)));
        }
        session.set_content_size(LANDSCAPE);
        assert_eq!(session.letterbox().unwrap().content(), LANDSCAPE);
        assert_eq!(
            session
                .make_input_event(InputEventKind::MouseWheel, 750.0, 330.0, 0, -120)
                .unwrap(),
            InputEventPayload {
                window_id: 1,
                x: 750,
                y: 330,
                code: 0,
                value: -120,
                kind: InputEventKind::MouseWheel as u8,
                reserved: [0; 7]
            }
        );
        assert_eq!(session.set_content_size(Size::default()), None);
        assert_eq!(session.map_touch(1.0, 1.0), None);
        for (epoch, command) in [
            (1, LifecycleCommand::PrepareBackground),
            (2, LifecycleCommand::ResumeForeground),
        ] {
            assert_eq!(
                session.next_lifecycle_cmd(command),
                LifecycleCmdPayload {
                    command: command as u32,
                    epoch
                }
            );
        }
    }

    #[test]
    fn renderer_socket_handshake_delivery_release_and_delayed_ack() {
        let (a, b) = UnixStream::pair().unwrap();
        let (mut host, mut renderer) = (Connection::new(a).unwrap(), Connection::new(b).unwrap());
        for conn in [&host, &renderer] {
            conn.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        }
        let mut session = HostSession::new(LANDSCAPE);
        let hello = HandshakePayload {
            pid: 42,
            client_role: ClientRole::ExternalRenderer as u32,
        };
        renderer.send(&hello, &[]).unwrap();
        let reply = HandshakeAckPayload {
            display_width: 400,
            display_height: 800,
            max_refresh_mhz: 60000,
            feature_flags: 0,
        };
        session.set_peer(accept_handshake(&mut host, &reply).unwrap());
        assert_eq!(
            session.peer(),
            Some(PeerInfo {
                pid: 42,
                role: ClientRole::ExternalRenderer
            })
        );
        assert_eq!(renderer.recv().unwrap().payload(), Ok(reply));
        let delivery = session.begin_surface(PORTRAIT, GDI, MODE, false);
        host.send(&delivery, &[]).unwrap();
        let received = renderer.recv().unwrap().payload().unwrap();
        assert_eq!(delivery, received);
        renderer
            .send(&ack(received, SurfaceAckState::Attached), &[])
            .unwrap();
        assert_eq!(
            session.handle_surface_ack(host.recv().unwrap().payload().unwrap()),
            AckDisposition::Accepted {
                generation: 1,
                state: SurfaceAckState::Attached
            }
        );
        let release = session
            .begin_release(SurfaceReleaseReason::Recreated)
            .unwrap();
        host.send(&release, &[]).unwrap();
        assert_eq!(renderer.recv().unwrap().payload(), Ok(release));
        renderer
            .send(&ack(received, SurfaceAckState::Released), &[])
            .unwrap();
        assert_eq!(
            session.handle_surface_ack(host.recv().unwrap().payload().unwrap()),
            AckDisposition::Accepted {
                generation: 1,
                state: SurfaceAckState::Released
            }
        );
        let next = session.begin_surface(LANDSCAPE, GDI, MODE, false);
        host.send(&next, &[]).unwrap();
        assert_eq!(renderer.recv().unwrap().payload(), Ok(next));
        renderer
            .send(&ack(received, SurfaceAckState::FramePresented), &[])
            .unwrap();
        assert_eq!(
            session.handle_surface_ack(host.recv().unwrap().payload().unwrap()),
            AckDisposition::IgnoredStale {
                received_generation: 1,
                current_generation: 2
            }
        );
        assert_eq!(
            session.state(),
            SurfaceLifecycleState::Attaching {
                generation: 2,
                producer: GDI,
                delivery_mode: MODE
            }
        );
    }

    #[test]
    fn fill_maps_every_visible_pixel_across_resize_and_mode_changes() {
        let mut session = HostSession::new(Size::new(80, 60));
        assert_eq!(session.set_scaling_mode(ScalingMode::Fill), None);
        assert_eq!(session.map_touch(0.0, 0.0), None);
        for (view, offset) in [
            (Size::new(240, 108), (0, 36)),
            (Size::new(108, 180), (66, 0)),
        ] {
            let rect = session.set_view_size(view).unwrap();
            assert_eq!((rect.x, rect.y), (-offset.0, -offset.1));
            for y in 0..view.height {
                for x in 0..view.width {
                    let (cx, cy, _) = session.map_touch(x as f32, y as f32).unwrap();
                    assert_eq!(
                        (cx, cy),
                        ((x as i32 + offset.0) / 3, (y as i32 + offset.1) / 3)
                    );
                }
            }
        }
        assert_eq!(session.scaling_mode(), ScalingMode::Fill);
        assert_eq!(session.map_touch(f32::NAN, 0.0), None);
        session.set_content_size(Size::new(320, 180));
        assert_eq!(session.map_touch(0.0, 0.0), Some((106, 0, 1)));
        session.set_scaling_mode(ScalingMode::Fit);
        assert_eq!(session.map_touch(0.0, 0.0), Some((0, 0, 0)));
    }

    #[test]
    fn live_scaling_mode_switching_updates_rect_and_touch_mapping() {
        let mut session = HostSession::new(Size::new(640, 480));
        assert_eq!(session.scaling_mode(), ScalingMode::Fit);
        // 视图尚未就绪时切换模式仅记录设置，不产出矩形
        assert_eq!(session.set_scaling_mode(ScalingMode::Integer), None);
        assert_eq!(session.scaling_mode(), ScalingMode::Integer);

        // 首次设置视图即按 Integer 生效（2x 居中）
        let int_rect = session.set_view_size(Size::new(2400, 1080)).unwrap();
        assert_eq!(
            int_rect,
            Rect {
                x: 560,
                y: 60,
                width: 1280,
                height: 960,
            }
        );
        assert_eq!(
            session.map_touch(560.0 + 640.0, 60.0 + 480.0),
            Some((320, 240, 10))
        );

        // 运行期切换到 Stretch，铺满整屏并按非对称倍率映射触控
        let stretch_rect = session.set_scaling_mode(ScalingMode::Stretch).unwrap();
        assert_eq!(session.scaling_mode(), ScalingMode::Stretch);
        assert_eq!(
            stretch_rect,
            Rect {
                x: 0,
                y: 0,
                width: 2400,
                height: 1080,
            }
        );
        assert_eq!(session.map_touch(600.0, 270.0), Some((160, 120, 5)));
        assert_eq!(session.map_touch(2399.0, 1079.0), Some((639, 479, 15)));

        // 运行期切回 Fit，保持 4:3 等比适配
        let fit_rect = session.set_scaling_mode(ScalingMode::Fit).unwrap();
        assert_eq!(session.scaling_mode(), ScalingMode::Fit);
        assert_eq!(
            fit_rect,
            Rect {
                x: 480,
                y: 0,
                width: 1440,
                height: 1080,
            }
        );
        assert_eq!(session.map_touch(480.0, 0.0), Some((0, 0, 0)));

        // Integer 模式下更新内容尺寸按 1x 整数倍重算；视图小于内容时自动回退到 Fit
        assert_eq!(
            session.set_scaling_mode(ScalingMode::Integer),
            Some(int_rect)
        );
        let one_x_rect = session.set_content_size(Size::new(1920, 1080)).unwrap();
        assert_eq!(
            one_x_rect,
            Rect {
                x: 240,
                y: 0,
                width: 1920,
                height: 1080,
            }
        );
        // 缩小视图使宽和高小于内容，确认回退 Fit 不裁剪
        let fallback_rect = session.set_view_size(Size::new(1280, 720)).unwrap();
        assert_eq!(
            fallback_rect,
            Rect {
                x: 0,
                y: 0,
                width: 1280,
                height: 720,
            }
        );
    }
}
