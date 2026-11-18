//! 视图坐标与游戏画面坐标之间的等比缩放（letterbox）映射。
//!
//! 合成器用它计算 `ASurfaceTransaction_setGeometry` 的目标矩形，输入用它把触点
//! 逆映射回游戏客户区坐标；两边共用同一份计算，保证“看到的位置就是点到的位置”。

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

/// 把内容等比放进视图并居中（上下或左右留黑边）的映射。
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Letterbox {
    content: Size,
    dst: Rect,
    scale: f64,
}

impl Letterbox {
    /// 计算内容在视图中的等比适配；任一尺寸为空时返回 `None`。
    #[must_use]
    pub fn fit(content: Size, view: Size) -> Option<Self> {
        if content.is_empty() || view.is_empty() {
            return None;
        }
        let scale = f64::min(
            f64::from(view.width) / f64::from(content.width),
            f64::from(view.height) / f64::from(content.height),
        );
        let width = ((f64::from(content.width) * scale).round() as u32).clamp(1, view.width);
        let height = ((f64::from(content.height) * scale).round() as u32).clamp(1, view.height);
        let dst = Rect {
            x: ((view.width - width) / 2) as i32,
            y: ((view.height - height) / 2) as i32,
            width,
            height,
        };
        Some(Self {
            content,
            dst,
            scale,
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

    /// 内容 → 视图的缩放倍数（> 1 表示放大）。
    #[must_use]
    pub const fn scale(&self) -> f64 {
        self.scale
    }

    /// 视图坐标逆映射到内容坐标；落在黑边上的点钳制到最近的内容边缘。
    #[must_use]
    pub fn view_to_content(&self, x: f32, y: f32) -> (i32, i32) {
        let cx = (f64::from(x) - f64::from(self.dst.x)) / self.scale;
        let cy = (f64::from(y) - f64::from(self.dst.y)) / self.scale;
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
    fn pillarbox_on_wide_screen() {
        let lb = Letterbox::fit(Size::new(800, 600), Size::new(2400, 1080)).expect("non-empty");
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
    }
}
