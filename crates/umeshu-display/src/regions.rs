//! Bounded disjoint covers for compositor damage and output-slot copy debt.

use crate::damage::{PixelRect, TileGrid};

/// Maximum number of rectangles returned for a frame or a slot.
pub const MAX_DAMAGE_RECTS: usize = 8;

#[derive(Clone, Copy, Debug, Default)]
pub(crate) struct Regions {
    rects: [PixelRect; MAX_DAMAGE_RECTS],
    len: usize,
}

fn area(r: PixelRect) -> u64 {
    u64::from(r.width) * u64::from(r.height)
}

fn overlaps(a: PixelRect, b: PixelRect) -> bool {
    a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom()
}

impl Regions {
    pub const EMPTY: Self = Self {
        rects: [PixelRect::full(0, 0); MAX_DAMAGE_RECTS],
        len: 0,
    };
    pub fn as_slice(&self) -> &[PixelRect] {
        &self.rects[..self.len]
    }

    pub fn bounds(&self) -> PixelRect {
        self.as_slice()
            .iter()
            .copied()
            .fold(PixelRect::default(), PixelRect::union)
    }

    fn remove(&mut self, i: usize) -> PixelRect {
        self.len -= 1;
        self.rects.swap(i, self.len);
        self.rects[self.len]
    }

    // Slot debt may partially overlap an earlier frame. Add just the uncovered
    // strips, so an L-shaped union stays exact while there is spare capacity.
    pub fn include(&mut self, r: PixelRect) {
        let Some(&a) = self.as_slice().iter().find(|&&a| overlaps(a, r)) else {
            self.add(r);
            return;
        };
        if a.union(r) == a {
            return;
        }
        let top = a.y.max(r.y);
        let bottom = a.bottom().min(r.bottom());
        let pieces = [
            PixelRect::from_edges(r.x, r.y, r.right(), top),
            PixelRect::from_edges(r.x, bottom, r.right(), r.bottom()),
            PixelRect::from_edges(r.x, top, a.x.min(r.right()), bottom),
            PixelRect::from_edges(a.right().max(r.x), top, r.right(), bottom),
        ];
        for piece in pieces.into_iter().filter(|p| !p.is_empty()) {
            self.include(piece);
        }
    }

    pub fn add(&mut self, mut r: PixelRect) {
        if r.is_empty() {
            return;
        }
        loop {
            // Absorb intersections created by a bounding-box merge. Also join
            // edge neighbours when their union is already rectangular.
            if let Some(i) = self.as_slice().iter().position(|&a| {
                overlaps(a, r) || area(a.union(r)).saturating_sub(area(a)) == area(r)
            }) {
                r = r.union(self.remove(i));
                continue;
            }
            if self.len < MAX_DAMAGE_RECTS {
                self.rects[self.len] = r;
                self.len += 1;
                return;
            }
            // Compare all pairs, including the incoming rectangle. Disjoint
            // inputs make the extra area exactly bbox area minus both areas.
            let mut best = (u64::MAX, 0, self.len);
            for (i, &a) in self.as_slice().iter().enumerate() {
                for (j, &b) in self.as_slice().iter().chain([&r]).enumerate().skip(i + 1) {
                    best = best.min((area(a.union(b)) - area(a) - area(b), i, j));
                }
            }
            let (_, i, j) = best;
            if j == self.len {
                r = r.union(self.remove(i));
            } else {
                let merged = self.rects[i].union(self.rects[j]);
                self.rects[j] = r;
                self.remove(i);
                r = merged;
            }
        }
    }

    pub fn one(r: PixelRect) -> Self {
        let mut result = Self::default();
        result.add(r);
        result
    }
}

// Yield half-open horizontal runs, skipping uniform words even across
// unaligned row boundaries. Padding bits are outside the range.
fn runs(bits: &[u32], start: usize, width: u32, mut visit: impl FnMut(u32, u32)) {
    let mut x = 0;
    let mut left = 0;
    let mut in_run = false;
    while x < width {
        let bit = start + x as usize;
        let shift = bit % 32;
        let word = bits[bit / 32] >> shift;
        let set = word & 1 != 0;
        if set != in_run {
            if set {
                left = x;
            } else {
                visit(left, x);
            }
            in_run = set;
        }
        let span = if set {
            word.trailing_ones()
        } else {
            word.trailing_zeros()
        };
        x += span.min(32 - shift as u32).min(width - x);
    }
    if in_run {
        visit(left, width);
    }
}

pub(crate) struct BitmapDamage {
    pub dirty: u32,
    pub active: u32,
    pub input: PixelRect,
    pub expanded: Regions,
}

impl TileGrid {
    pub(crate) fn bitmap_damage(self, bits: &[u32], radius: u32) -> BitmapDamage {
        let mut result = BitmapDamage {
            dirty: 0,
            active: 0,
            input: PixelRect::default(),
            expanded: Regions::default(),
        };
        let mut expanded = vec![0u32; bits.len()];
        for y in 0..self.rows {
            runs(
                bits,
                y as usize * self.cols as usize,
                self.cols,
                |left, right| {
                    result.dirty += right - left;
                    result.input =
                        result
                            .input
                            .union(self.tile_bbox_to_pixel_rect(left, y, right - 1, y));
                    for row in y.saturating_sub(radius)..=(y + radius).min(self.rows - 1) {
                        let base = row as usize * self.cols as usize;
                        let mut bit = base + left.saturating_sub(radius) as usize;
                        let end = base + (right + radius).min(self.cols) as usize;
                        while bit < end {
                            let shift = bit % 32;
                            let count = (end - bit).min(32 - shift);
                            expanded[bit / 32] |= (u32::MAX >> (32 - count)) << shift;
                            bit += count;
                        }
                    }
                },
            );
        }
        let mut previous = Vec::<PixelRect>::new();
        let mut current = Vec::new();
        for y in 0..self.rows {
            let mut i = 0;
            runs(
                &expanded,
                y as usize * self.cols as usize,
                self.cols,
                |left, right| {
                    result.active += right - left;
                    let mut r = self.tile_bbox_to_pixel_rect(left, y, right - 1, y);
                    while i < previous.len() && previous[i].x < r.x {
                        result.expanded.add(previous[i]);
                        i += 1;
                    }
                    if i < previous.len() && previous[i].x == r.x && previous[i].width == r.width {
                        r = previous[i].union(r);
                        i += 1;
                    }
                    current.push(r);
                },
            );
            for &r in &previous[i..] {
                result.expanded.add(r);
            }
            previous.clear();
            std::mem::swap(&mut previous, &mut current);
        }
        for r in previous {
            result.expanded.add(r);
        }
        result
    }
}
