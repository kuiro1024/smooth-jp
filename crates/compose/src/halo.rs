//! The plate behind whatever the pointer is on along the top. It leans a little to the pointer, and slides on from one
//! thing to the next. The same movement is worked out here as well, for the bending glass that belongs to it.
use crate::gfx::Gfx;
use crate::glass::{go, put, ui_color};
use smooth_motion::{Animated, Spring};
use smooth_shapes::color::Color;
use smooth_shapes::{rect, Rect};
use std::cell::Cell;
use std::time::{Duration, Instant};
use windows::core::*;
use windows::UI::Composition::*;
use windows_numerics::Vector2;

/// How far it goes with the pointer at its end, how far up and down, and how much longer it gets on that side.
const ALONG: f32 = 3.0;
const ACROSS: f32 = 1.5;
const LONGER: f32 = 2.5;

pub struct Halo {
    pub visual: ShapeVisual,
    geo: CompositionRoundedRectangleGeometry,
    shape: CompositionSpriteShape,
    color: Cell<Option<Color>>,
    /// Left, top, width and height.
    parts: Cell<[Animated; 4]>,
    seen: Cell<Animated>,
    home: Cell<Option<Rect>>,
    pressed: Cell<bool>,
}

/// Where it is with the pointer at `p`, for something at `r`. `k`: pixels of a unit.
fn lean(r: Rect, p: (f32, f32), k: f32) -> Rect {
    let part = |p: f32, a: f32, s: f32| ((p - a - s / 2.0) / (s / 2.0).max(1.0)).clamp(-1.0, 1.0);
    let (tx, ty) = (part(p.0, r.x, r.w), part(p.1, r.y, r.h));
    let longer = LONGER * k * tx.abs();
    rect(r.x + ALONG * k * tx - if tx < 0.0 { longer } else { 0.0 }, r.y + ACROSS * k * ty, r.w + longer, r.h)
}

impl Halo {
    pub fn new(gfx: &Gfx, area: (f32, f32)) -> Result<Halo> {
        let c = &gfx.compositor;
        let visual = c.CreateShapeVisual()?;
        visual.SetSize(Vector2 { X: area.0, Y: area.1 })?;
        visual.SetOpacity(0.0)?;
        let geo = c.CreateRoundedRectangleGeometry()?;
        let shape = c.CreateSpriteShapeWithGeometry(&geo)?;
        visual.Shapes()?.Append(&shape)?;
        let zero = Animated::new(0.0);
        Ok(Halo { visual, geo, shape, color: Cell::new(None), parts: Cell::new([zero; 4]), seen: Cell::new(zero), home: Cell::new(None), pressed: Cell::new(false) })
    }
    pub fn color(&self, gfx: &Gfx, col: Color) -> Result<()> {
        if self.color.replace(Some(col)) != Some(col) {
            self.shape.SetFillBrush(&gfx.compositor.CreateColorBrushWithColor(ui_color(col))?)?;
        }
        Ok(())
    }
    /// The pointer is at `p` on something at `r`. `on` is how it moves, or nothing if it is to stay still, `into` how it appears.
    pub fn over(&self, r: Rect, p: (f32, f32), k: f32, on: Option<Spring>, into: Option<Spring>) -> Result<()> {
        let now = Instant::now();
        if self.home.replace(Some(r)) != Some(r) {
            let q = r.w.min(r.h) / 2.0;
            self.geo.SetCornerRadius(Vector2 { X: q, Y: q })?;
        }
        if self.seen.get().value(now) < 0.05 {
            self.pressed.set(false);
            // It comes up from a little smaller, where it belongs.
            let from = if on.is_some() { r.inset(3.0 * k, 1.5 * k) } else { r };
            self.shape_to(from, None, now)?;
        }
        let to = if on.is_some() { lean(r, p, k) } else { r };
        self.shape_to(if self.pressed.get() { to.inset(1.5 * k, 1.5 * k) } else { to }, on, now)?;
        self.fade_to(1.0, into, now)
    }
    /// It gives way under the finger until the next move after that.
    pub fn press(&self, down: bool) {
        self.pressed.set(down);
    }
    /// The pointer has gone.
    pub fn leave(&self, on: Option<Spring>, out: Option<Spring>) -> Result<()> {
        let Some(r) = self.home.take() else { return Ok(()) };
        let now = Instant::now();
        self.shape_to(r, on, now)?;
        self.fade_to(0.0, out, now)
    }
    fn shape_to(&self, r: Rect, on: Option<Spring>, now: Instant) -> Result<()> {
        let mut all = self.parts.get();
        let to = [(h!("Offset.X"), r.x), (h!("Offset.Y"), r.y), (h!("Size.X"), r.w), (h!("Size.Y"), r.h)];
        if on.is_none() {
            self.geo.SetOffset(Vector2 { X: r.x, Y: r.y })?;
            self.geo.SetSize(Vector2 { X: r.w, Y: r.h })?;
        }
        for (a, (name, v)) in all.iter_mut().zip(to) {
            if on.is_some() && (a.target() - v).abs() < 0.05 {
                continue;
            }
            a.go(now, v, on);
            match on {
                Some(_) => go(&self.geo, name, None, v, on, Duration::ZERO)?,
                None => put(&self.geo, name, v)?,
            }
        }
        self.parts.set(all);
        Ok(())
    }
    fn fade_to(&self, v: f32, on: Option<Spring>, now: Instant) -> Result<()> {
        let mut a = self.seen.get();
        if a.target() != v {
            a.go(now, v, on);
            self.seen.set(a);
            go(&self.visual, h!("Opacity"), None, v, on, Duration::ZERO)?;
        }
        Ok(())
    }
    /// Where it is at a time, and how much of it is there. `None` when there is nothing to see.
    pub fn seen(&self, at: Instant) -> Option<(Rect, f32)> {
        let v = self.seen.get().value(at).clamp(0.0, 1.0);
        let [x, y, w, h] = self.parts.get().map(|a| a.value(at));
        (self.home.get().is_some() || v > 0.004).then_some((rect(x, y, w.max(1.0), h.max(1.0)), v))
    }
    pub fn busy(&self, now: Instant) -> bool {
        !self.seen.get().settled(now) || self.parts.get().iter().any(|a| !a.settled(now))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn it_leans_to_the_pointer_but_only_a_little() {
        let r = rect(100.0, 4.0, 200.0, 36.0);
        assert_eq!(lean(r, (200.0, 22.0), 1.2), r);
        let right = lean(r, (300.0, 22.0), 1.2);
        assert!(right.right() - r.right() > 5.0 && right.right() - r.right() < 8.0 && right.x - r.x < 4.0);
        let left = lean(r, (100.0, 40.0), 1.2);
        assert!((r.x - left.x - (right.right() - r.right())).abs() < 0.001, "the same on both sides");
        assert!(left.y > r.y && left.y - r.y < 2.0);
        // However far away the pointer is.
        assert_eq!(lean(r, (9000.0, 22.0), 1.2), right);
    }
}
