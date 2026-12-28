//! What gives way under the finger: a small thing that swells below the pointer, stretches when it is pulled and wobbles
//! back. The compositor runs the springs; the same numbers are known here, for glass that another window shows.
use crate::glass::drive;
use crate::Gfx;
use smooth_motion::{Animated, Spring};
use smooth_shapes::{rect, Rect};
use std::cell::RefCell;
use std::time::{Duration, Instant};
use windows::core::*;
use windows::UI::Composition::*;
use windows_numerics::{Vector2, Vector3};

/// How far something is from its place in pixels, and how much wider and higher than usual.
/// `s` leans it over: with it the longest way through can lie at any angle.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Bend {
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
    pub s: f32,
}
impl Bend {
    pub const REST: Bend = Bend { x: 0.0, y: 0.0, w: 1.0, h: 1.0, s: 0.0 };
    /// Larger or smaller by up to `by` pixels all in all, however long it is.
    pub fn grown(r: Rect, by: f32) -> Bend {
        let s = 1.0 + (by / r.w.max(r.h).max(1.0)).clamp(-0.12, 0.12);
        Bend { w: s, h: s, ..Self::REST }
    }
    /// Pulled by a finger that has gone `(dx, dy)`. The further, the harder it gets. `k`: pixels per unit.
    pub fn pulled(r: Rect, dx: f32, dy: f32, k: f32) -> Bend {
        let far = dx.hypot(dy);
        if far < 0.01 {
            return Self::REST;
        }
        let g = rubber(far, 90.0 * k);
        let (ux, uy) = (dx / far, dy / far);
        // Longer the way it is pulled, whatever that way is, and thinner across. The far end hardly moves.
        let through = (ux.abs() * r.w + uy.abs() * r.h).max(1.0);
        let along = 1.0 + (g / through).min(0.7);
        let across = 1.0 - g / (90.0 * k) * 0.2;
        let lean = along - across;
        let away = (along - 1.0) * through / 2.0 + g * 0.1;
        Bend { x: ux * away, y: uy * away, w: across + lean * ux * ux, h: across + lean * uy * uy, s: lean * ux * uy }
    }
    /// A slider pushed past its end by `over` pixels, negative at the start. The other end stays where it is.
    pub fn stretched(r: Rect, over: f32, k: f32) -> Bend {
        let g = rubber(over.abs(), 44.0 * k);
        Bend { x: g / 2.0 * over.signum(), y: 0.0, w: 1.0 + g / r.w.max(1.0), h: 1.0 - g / (44.0 * k) * 0.2, s: 0.0 }
    }
    /// Is it more than moved?
    pub fn bent(&self) -> bool {
        (self.w - 1.0).abs() + (self.h - 1.0).abs() + self.s.abs() > 1e-4
    }
    /// The box around what becomes of `r`.
    pub fn of(&self, r: Rect) -> Rect {
        let (w, h) = (r.w * self.w + r.h * self.s.abs(), r.h * self.h + r.w * self.s.abs());
        rect(r.cx() + self.x - w / 2.0, r.cy() + self.y - h / 2.0, w, h)
    }
}
/// Follows `far` at first and never gets to `limit`.
fn rubber(far: f32, limit: f32) -> f32 {
    limit * (1.0 - 1.0 / (far / limit + 1.0))
}

const NAMES: [&HSTRING; 5] = [h!("x"), h!("y"), h!("w"), h!("h"), h!("s")];

pub struct Jelly {
    props: CompositionPropertySet,
    values: RefCell<[Animated; 5]>,
}
impl Jelly {
    pub fn new(gfx: &Gfx) -> Result<Jelly> {
        let props = gfx.compositor.CreatePropertySet()?;
        for (n, v) in NAMES.iter().zip([0.0, 0.0, 1.0, 1.0, 0.0]) {
            props.InsertScalar(n, v)?;
        }
        Ok(Jelly { props, values: RefCell::new([0.0, 0.0, 1.0, 1.0, 0.0].map(Animated::new)) })
    }
    /// From now on `v`, which belongs at `r`, does all of this.
    pub fn tie(&self, v: &impl Interface, r: Rect) -> Result<()> {
        let v: Visual = v.cast()?;
        let c = v.Compositor()?;
        v.SetSize(Vector2 { X: r.w, Y: r.h })?;
        v.SetCenterPoint(Vector3::default())?;
        v.SetOffset(Vector3::default())?;
        // Around its middle, which then goes to its place.
        let (cx, cy, x, y) = (r.w / 2.0, r.h / 2.0, r.cx(), r.cy());
        let e = format!("Matrix4x4(j.w, j.s, 0, 0, j.s, j.h, 0, 0, 0, 0, 1, 0, {x} + j.x - {cx} * j.w - {cy} * j.s, {y} + j.y - {cx} * j.s - {cy} * j.h, 0, 1)");
        let x = c.CreateExpressionAnimationWithExpression(&HSTRING::from(e))?;
        x.SetReferenceParameter(h!("j"), &self.props)?;
        v.StartAnimation(h!("TransformMatrix"), &x)
    }
    pub fn to(&self, b: Bend, on: Option<Spring>) -> Result<()> {
        let now = Instant::now();
        let c = self.props.Compositor()?;
        for ((a, name), to) in self.values.borrow_mut().iter_mut().zip(NAMES).zip([b.x, b.y, b.w, b.h, b.s]) {
            if a.target() != to || on.is_none() {
                drive(&c, &self.props, name, a, to, on, now)?;
            }
        }
        Ok(())
    }
    pub fn at(&self, now: Instant) -> Bend {
        let [x, y, w, h, s] = self.values.borrow().map(|a| a.value(now));
        // A spring may shoot far past nothing at all.
        let (w, h) = (w.max(0.05), h.max(0.05));
        let most = (w * h).sqrt() * 0.9;
        Bend { x, y, w, h, s: s.clamp(-most, most) }
    }
    pub fn settled(&self, now: Instant) -> bool {
        self.values.borrow().iter().all(|a| a.settled(now))
    }
    /// How long until nobody can tell it from what is at rest.
    pub fn left(&self, now: Instant) -> Duration {
        self.values.borrow().iter().enumerate().map(|(i, a)| a.left(now, if i < 2 { 0.3 } else { 0.0015 })).max().unwrap_or_default()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const WIDE: Rect = Rect { x: 100.0, y: 50.0, w: 260.0, h: 93.0 };
    #[test]
    fn long_things_do_not_swell_more_than_short_ones() {
        let (a, b) = (Bend::grown(WIDE, 9.0).of(WIDE), Bend::grown(rect(0.0, 0.0, 120.0, 100.0), 9.0).of(rect(0.0, 0.0, 120.0, 100.0)));
        assert!((a.w - WIDE.w - 9.0).abs() < 0.01 && (b.w - 129.0).abs() < 0.01);
        assert!((a.cx() - WIDE.cx()).abs() < 0.01);
    }
    #[test]
    fn it_follows_the_finger_but_never_gets_away() {
        assert_eq!(Bend::pulled(WIDE, 0.0, 0.0, 1.5), Bend::REST);
        let mut last = 0.0;
        for far in [5.0, 40.0, 200.0, 5000.0] {
            let b = Bend::pulled(WIDE, far, 0.0, 1.5);
            assert!(b.x > last && b.x < 90.0 && b.w > 1.0 && b.h < 1.0 && b.h > 0.75 && b.y == 0.0 && b.s == 0.0, "{b:?}");
            last = b.x;
        }
        let up = Bend::pulled(WIDE, 0.0, -100.0, 1.5);
        assert!(up.y < 0.0 && up.h > 1.0 && up.w < 1.0);
        // The far end stays about where it was.
        assert!((up.of(WIDE).bottom() - WIDE.bottom()).abs() < 12.0);
    }
    #[test]
    fn pulled_askew_it_gets_longer_that_way_and_thinner_across() {
        for (dx, dy) in [(80.0f32, 80.0f32), (-60.0, 30.0), (20.0, -90.0)] {
            let b = Bend::pulled(WIDE, dx, dy, 1.5);
            let far = dx.hypot(dy);
            let (ux, uy) = (dx / far, dy / far);
            let long = |x: f32, y: f32| (b.w * x + b.s * y).hypot(b.s * x + b.h * y);
            assert!(long(ux, uy) > 1.05 && long(-uy, ux) < 0.99, "{b:?}");
            assert!(b.x * dx > 0.0 && b.y * dy > 0.0 && b.w * b.h > b.s * b.s);
        }
    }
    #[test]
    fn a_slider_holds_on_to_its_other_end() {
        for over in [30.0, -30.0, 900.0] {
            let r = Bend::stretched(WIDE, over, 1.5).of(WIDE);
            let held = if over > 0.0 { r.x - WIDE.x } else { r.right() - WIDE.right() };
            assert!(held.abs() < 0.01 && r.w > WIDE.w && r.h < WIDE.h, "{r:?}");
        }
        assert_eq!(Bend::stretched(WIDE, 0.0, 1.5).of(WIDE), WIDE);
    }
}
