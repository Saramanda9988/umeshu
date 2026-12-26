//! 视图坐标与游戏画面坐标之间的缩放与定位映射。
//!
//! 显示端用目标矩形布局游戏画面，输入端用同一变换将触点映射回游戏客户区。

/// 内容在视图中的缩放模式。
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[repr(u32)]
pub enum ScalingMode {
    /// 保持纵横比并居中适配（默认），多余区域留黑边。
    #[default]
    Fit = 0,
    /// 取最大整数倍缩放并居中；当内容大于视图时回退到 [`ScalingMode::Fit`]。
    Integer = 1,
    /// 拉伸铺满整个视图，不保持纵横比。
    Stretch = 2,
    /// 保持纵横比并居中铺满视图，裁剪超出视图的部分。
    Fill = 3,
}

impl ScalingMode {
    /// 从原始整数值解析缩放模式。
    #[must_use]
    pub const fn from_raw(raw: u32) -> Option<Self> {
        match raw {
            0 => Some(Self::Fit),
            1 => Some(Self::Integer),
            2 => Some(Self::Stretch),
            3 => Some(Self::Fill),
            _ => None,
        }
    }

    /// 返回 C ABI 使用的缩放模式值。
    #[must_use]
    pub const fn to_raw(self) -> u32 {
        self as u32
    }
}

impl From<umeshu_profile::ScalingMode> for ScalingMode {
    fn from(mode: umeshu_profile::ScalingMode) -> Self {
        use umeshu_profile::ScalingMode as ProfileMode;
        match mode {
            ProfileMode::Fit => Self::Fit,
            ProfileMode::Integer => Self::Integer,
            ProfileMode::Stretch => Self::Stretch,
            ProfileMode::Fill => Self::Fill,
        }
    }
}

/// 像素尺寸。
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Size {
    /// 宽度（像素）。
    pub width: u32,
    /// 高度（像素）。
    pub height: u32,
}

impl Size {
    /// 构造尺寸。
    #[must_use]
    pub const fn new(width: u32, height: u32) -> Self {
        Self { width, height }
    }

    /// 任一边为零即视为空。
    #[must_use]
    pub const fn is_empty(self) -> bool {
        self.width == 0 || self.height == 0
    }
}

/// 视图坐标系中的矩形（左上角 + 尺寸）。
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Rect {
    /// 左上角 X。
    pub x: i32,
    /// 左上角 Y。
    pub y: i32,
    /// 宽度。
    pub width: u32,
    /// 高度。
    pub height: u32,
}

/// 内容在视图中的缩放与居中（或拉伸）映射。
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Letterbox {
    content: Size,
    view: Size,
    dst: Rect,
    scale_x: f64,
    scale_y: f64,
}

impl Letterbox {
    /// 计算内容在视图中的等比适配；任一尺寸为空时返回 `None`。
    #[must_use]
    pub fn fit(content: Size, view: Size) -> Option<Self> {
        Self::layout(content, view, ScalingMode::Fit)
    }

    /// 按指定缩放模式计算内容在视图中的布局；任一尺寸为空时返回 `None`。
    #[must_use]
    pub fn layout(content: Size, view: Size, mode: ScalingMode) -> Option<Self> {
        if content.is_empty() || view.is_empty() {
            return None;
        }
        let sx = f64::from(view.width) / f64::from(content.width);
        let sy = f64::from(view.height) / f64::from(content.height);
        let fit = sx.min(sy);
        let (scale_x, scale_y) = match mode {
            ScalingMode::Fit => (fit, fit),
            ScalingMode::Integer => {
                let scale = if fit < 1.0 { fit } else { fit.floor() };
                (scale, scale)
            }
            ScalingMode::Stretch => (sx, sy),
            ScalingMode::Fill => (sx.max(sy), sx.max(sy)),
        };

        // 使用有符号差值，奇数像素的裁剪量在左侧或上侧多分配一个像素。
        let centered =
            |extent: u32, scaled: u32| (i64::from(extent) - i64::from(scaled)).div_euclid(2) as i32;
        let width = ((f64::from(content.width) * scale_x).round() as u32).max(1);
        let height = ((f64::from(content.height) * scale_y).round() as u32).max(1);
        let dst = Rect {
            x: centered(view.width, width),
            y: centered(view.height, height),
            width,
            height,
        };
        Some(Self {
            content,
            view,
            dst,
            scale_x,
            scale_y,
        })
    }

    /// 内容在视图中的目标矩形。
    #[must_use]
    pub const fn dst_rect(&self) -> Rect {
        self.dst
    }

    /// 内容尺寸。
    #[must_use]
    pub const fn content(&self) -> Size {
        self.content
    }

    /// 内容 → 视图的缩放倍数（等比模式下为统一倍率，拉伸模式下取两轴较小值；> 1 表示放大）。
    #[must_use]
    pub const fn scale(&self) -> f64 {
        if self.scale_x <= self.scale_y {
            self.scale_x
        } else {
            self.scale_y
        }
    }

    /// 内容 → 视图的水平缩放倍数。
    #[must_use]
    pub const fn scale_x(&self) -> f64 {
        self.scale_x
    }

    /// 内容 → 视图的垂直缩放倍数。
    #[must_use]
    pub const fn scale_y(&self) -> f64 {
        self.scale_y
    }

    /// 视图坐标逆映射到内容坐标，黑边和视图外的触点钳制到可见内容边缘。
    #[must_use]
    pub fn view_to_content(&self, x: f32, y: f32) -> (i32, i32) {
        // 裁剪轴按渲染矩形的实际像素尺寸逆映射，避免缩小时舍入误差被放大。
        let map_axis =
            |point: f32, extent: u32, origin: i32, rendered: u32, content: u32, scale: f64| {
                if rendered > extent {
                    let visible = point.clamp(0.0, (extent as f32).next_down());
                    (f64::from(visible) - f64::from(origin)) * f64::from(content)
                        / f64::from(rendered)
                } else {
                    (f64::from(point) - f64::from(origin)) / scale
                }
            };
        let cx = map_axis(
            x,
            self.view.width,
            self.dst.x,
            self.dst.width,
            self.content.width,
            self.scale_x,
        );
        let cy = map_axis(
            y,
            self.view.height,
            self.dst.y,
            self.dst.height,
            self.content.height,
            self.scale_y,
        );
        let max_x = f64::from(self.content.width - 1);
        let max_y = f64::from(self.content.height - 1);
        (
            cx.floor().clamp(0.0, max_x) as i32,
            cy.floor().clamp(0.0, max_y) as i32,
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn scaling_mode_roundtrips_raw_values() {
        assert_eq!(ScalingMode::default(), ScalingMode::Fit);
        use umeshu_profile::ScalingMode as ProfileMode;
        for (raw, mode, profile) in [
            (0, ScalingMode::Fit, ProfileMode::Fit),
            (1, ScalingMode::Integer, ProfileMode::Integer),
            (2, ScalingMode::Stretch, ProfileMode::Stretch),
            (3, ScalingMode::Fill, ProfileMode::Fill),
        ] {
            assert_eq!(ScalingMode::from_raw(raw), Some(mode));
            assert_eq!(mode.to_raw(), raw);
            assert_eq!(ScalingMode::from(profile), mode);
        }
        assert_eq!(ScalingMode::from_raw(4), None);
        assert_eq!(ScalingMode::from_raw(u32::MAX), None);
    }

    #[test]
    fn pillarbox_on_wide_screen() {
        let lb = Letterbox::fit(Size::new(800, 600), Size::new(2400, 1080)).expect("non-empty");
        assert_eq!(
            Letterbox::layout(Size::new(800, 600), Size::new(2400, 1080), ScalingMode::Fit),
            Some(lb)
        );
        assert_eq!(
            lb.dst_rect(),
            Rect {
                x: 480,
                y: 0,
                width: 1440,
                height: 1080
            }
        );
        assert_eq!(lb.view_to_content(480.0 + 720.0, 540.0), (400, 300));
        // 黑边上的点钳制到边缘
        assert_eq!(lb.view_to_content(10.0, 2000.0), (0, 599));
        assert_eq!(lb.view_to_content(2399.0, 0.0), (799, 0));
    }

    #[test]
    fn letterbox_on_tall_view_and_empty_inputs() {
        let lb = Letterbox::fit(Size::new(1280, 720), Size::new(1080, 2400)).expect("non-empty");
        let dst = lb.dst_rect();
        assert_eq!((dst.width, dst.height), (1080, 608));
        assert_eq!(dst.y, (2400 - 608) / 2);
        assert!(Letterbox::fit(Size::new(0, 720), Size::new(1080, 2400)).is_none());
        for mode in [
            ScalingMode::Fit,
            ScalingMode::Integer,
            ScalingMode::Stretch,
            ScalingMode::Fill,
        ] {
            assert!(Letterbox::layout(Size::new(0, 720), Size::new(1080, 2400), mode).is_none());
            assert!(Letterbox::layout(Size::new(1280, 720), Size::new(1080, 0), mode).is_none());
        }
    }

    #[test]
    fn integer_scaling_centers_largest_multiple_and_maps_touch() {
        let lb = Letterbox::layout(Size::new(640, 480), Size::new(2400, 1080), ScalingMode::Integer)
            .expect("non-empty");
        assert_eq!(
            lb.dst_rect(),
            Rect {
                x: 560,
                y: 60,
                width: 1280,
                height: 960,
            }
        );
        assert_eq!(lb.scale(), 2.0);
        assert_eq!(lb.scale_x(), 2.0);
        assert_eq!(lb.scale_y(), 2.0);
        assert_eq!(lb.view_to_content(560.0 + 200.0, 60.0 + 100.0), (100, 50));
        assert_eq!(lb.view_to_content(0.0, 0.0), (0, 0));
        assert_eq!(lb.view_to_content(2399.0, 1079.0), (639, 479));

        // 1x 整数倍
        let one_x = Letterbox::layout(Size::new(800, 600), Size::new(2400, 1080), ScalingMode::Integer)
            .expect("non-empty");
        assert_eq!(
            one_x.dst_rect(),
            Rect {
                x: 800,
                y: 240,
                width: 800,
                height: 600,
            }
        );
        assert_eq!(one_x.scale(), 1.0);
        assert_eq!(one_x.view_to_content(1200.0, 540.0), (400, 300));
    }

    #[test]
    fn integer_scaling_falls_back_to_fit_when_view_smaller_than_content() {
        for (content, view) in [
            (Size::new(1920, 1080), Size::new(1280, 720)),
            (Size::new(1280, 720), Size::new(1080, 2400)),
            (Size::new(800, 600), Size::new(1600, 500)),
        ] {
            assert_eq!(
                Letterbox::layout(content, view, ScalingMode::Integer),
                Letterbox::fit(content, view)
            );
        }
    }

    #[test]
    fn fill_crops_4_3_to_20_9() {
        let lb = Letterbox::layout(
            Size::new(800, 600),
            Size::new(2400, 1080),
            ScalingMode::Fill,
        )
        .unwrap();
        assert_eq!(lb.scale_x(), 3.0);
        assert_eq!(lb.scale_y(), 3.0);
        assert_eq!(
            lb.dst_rect(),
            Rect {
                x: 0,
                y: -360,
                width: 2400,
                height: 1800,
            }
        );
        for (vx, cx) in [(0.0, 0), (1200.0, 400), (2399.0, 799)] {
            for (vy, cy) in [(0.0, 120), (540.0, 300), (1079.0, 479)] {
                assert_eq!(lb.view_to_content(vx, vy), (cx, cy));
            }
        }
        assert_eq!(lb.view_to_content(-1.0, -300.0), (0, 120));
        assert_eq!(lb.view_to_content(2400.0, 1080.0), (799, 479));
    }

    #[test]
    fn fill_crops_widescreen_to_portrait_with_odd_excess_width() {
        let lb = Letterbox::layout(
            Size::new(1280, 720),
            Size::new(1080, 2400),
            ScalingMode::Fill,
        )
        .unwrap();
        assert_eq!(lb.scale_x(), 2400.0 / 720.0);
        assert_eq!(lb.scale_y(), lb.scale_x());
        assert_eq!(
            lb.dst_rect(),
            Rect {
                x: -1594,
                y: 0,
                width: 4267,
                height: 2400,
            }
        );
        for (vx, cx) in [(0.0, 478), (540.0, 640), (1079.0, 801)] {
            for (vy, cy) in [(0.0, 0), (1200.0, 360), (2399.0, 719)] {
                assert_eq!(lb.view_to_content(vx, vy), (cx, cy));
            }
        }
        assert_eq!(lb.view_to_content(-100.0, 0.0), (478, 0));
        assert_eq!(lb.view_to_content(1180.0, 2400.0), (802, 719));
    }

    #[test]
    fn fill_downscales_and_preserves_fractional_touches() {
        let content = Size::new(1600, 900);
        let view = Size::new(400, 225);
        assert_eq!(
            Letterbox::layout(content, view, ScalingMode::Fill),
            Letterbox::fit(content, view)
        );
        let lb = Letterbox::layout(content, Size::new(200, 225), ScalingMode::Fill).unwrap();
        assert_eq!(lb.scale(), 0.25);
        assert_eq!(lb.view_to_content(0.0, 0.0), (400, 0));
        assert_eq!(lb.view_to_content(199.75, 224.75), (1199, 899));
        assert_eq!(lb.view_to_content(200.0, 225.0), (1199, 899));

        let lb = Letterbox::layout(
            Size::new(1920, 1080),
            Size::new(100, 100),
            ScalingMode::Fill,
        )
        .unwrap();
        assert_eq!(lb.dst_rect().width, 178);
        assert_eq!(lb.view_to_content(50.0, 50.0), (960, 540));
    }

    #[test]
    fn stretch_fills_view_and_maps_asymmetric_coordinates() {
        let lb = Letterbox::layout(Size::new(800, 600), Size::new(2400, 1080), ScalingMode::Stretch)
            .expect("non-empty");
        assert_eq!(
            lb.dst_rect(),
            Rect {
                x: 0,
                y: 0,
                width: 2400,
                height: 1080,
            }
        );
        assert_eq!(lb.scale_x(), 3.0);
        assert_eq!(lb.scale_y(), 1.8);
        assert_eq!(lb.scale(), 1.8);
        assert_eq!(lb.view_to_content(0.0, 0.0), (0, 0));
        assert_eq!(lb.view_to_content(600.0, 180.0), (200, 100));
        assert_eq!(lb.view_to_content(1200.0, 540.0), (400, 300));
        assert_eq!(lb.view_to_content(2399.0, 1079.0), (799, 599));
        assert_eq!(lb.view_to_content(-10.0, 2000.0), (0, 599));
    }
}
