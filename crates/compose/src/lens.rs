//! What is near the pointer grows, and in a dock the rest moves aside for it.
//!
//! A dock works as if its space were stretched around the pointer: what is `d` away from it grows by
//! `m · (1 + cos πd/r) / 2`, and lies as much further out as all that is between grew, which is the integral of that.
//! So whatever is under the pointer stays there, and places on the dock can be looked up as if nothing had moved.
use crate::gfx::Gfx;
use crate::glass::{drive, put};
use smooth_motion::{Animated, Spring};
use std::cell::{Cell, RefCell};
use std::f32::consts::PI;
use std::time::Instant;
use windows::core::*;
use windows::UI::Composition::*;

/// How large icons of a dock get at the pointer.
pub const PEAK: f32 = 1.7;

/// One per screen.
pub struct Lens {
    props: CompositionPropertySet,
    x: RefCell<Animated>,
    /// How wide the dock is while nothing is magnified.
    w: Cell<f32>,
    /// How far it reaches in a dock.
    r: Cell<f32>,
    k: RefCell<Animated>,
}

/// How far something moves aside that is `d` away from the pointer.
fn shove(d: f32, r: f32) -> f32 {
    let t = (d / r).clamp(-1.0, 1.0);
    (PEAK - 1.0) * r / 2.0 * (t + (t * PI).sin() / PI)
}
/// The same as a formula, for `t` as one.
fn aside(t: &str) -> String {
    format!("(l.k * {} * l.r * ({t} + Sin({t} * {PI}) / {PI}))", (PEAK - 1.0) / 2.0)
}

impl Lens {
    pub fn new(gfx: &Gfx, reach: f32) -> Result<Lens> {
        let props = gfx.compositor.CreatePropertySet()?;
        for (n, v) in [(h!("x"), 0.0), (h!("k"), 0.0), (h!("w"), 0.0), (h!("r"), reach)] {
            props.InsertScalar(n, v)?;
        }
        Ok(Lens { props, x: RefCell::new(Animated::new(0.0)), w: Cell::new(0.0), r: Cell::new(reach), k: RefCell::new(Animated::new(0.0)) })
    }
    fn formula(&self, v: &impl Interface, name: &HSTRING, e: &str, of: Option<&CompositionObject>) -> Result<()> {
        let v: CompositionObject = v.cast()?;
        let e = v.Compositor()?.CreateExpressionAnimationWithExpression(&HSTRING::from(e))?;
        e.SetReferenceParameter(h!("l"), &self.props)?;
        if let Some(o) = of {
            e.SetReferenceParameter(h!("o"), o)?;
        }
        v.StartAnimation(name, &e)
    }
    /// Let a visual grow up to `max` times where it stands.
    pub fn attach(&self, v: &Visual, reach: f32, max: f32) -> Result<()> {
        let near = format!("Max(0, 1 - Abs(this.Target.Offset.X + this.Target.Size.X / 2 - l.x) / {reach})");
        let s = format!("(1 + l.k * {} * {near} * {near} * (3 - 2 * {near}))", max - 1.0);
        self.formula(v, h!("Scale"), &format!("Vector3({s}, {s}, 1)"), None)
    }
    /// Let the picture `inner` in `holder` grow and move aside like in a dock.
    pub fn dock(&self, holder: &Visual, inner: &Visual) -> Result<()> {
        let t = |o: &str| format!("Clamp(({o}.Offset.X + {o}.Size.X / 2 - l.x) / l.r, -1, 1)");
        let s = |o: &str| format!("(1 + l.k * {} * (1 + Cos({} * {PI})))", (PEAK - 1.0) / 2.0, t(o));
        let own = s("this.Target");
        self.formula(holder, h!("Scale"), &format!("Vector3({own}, {own}, 1)"), None)?;
        // Within something that is larger, a step is, too.
        self.formula(inner, h!("Offset.X"), &format!("{} / {}", aside(&t("o")), s("o")), Some(&holder.cast()?))
    }
    /// Only move aside, together with whatever is at `o`, which has an offset and a size.
    pub fn along(&self, v: &Visual, o: &CompositionObject) -> Result<()> {
        self.formula(v, h!("Offset.X"), &aside("Clamp((o.Offset.X + o.Size.X / 2 - l.x) / l.r, -1, 1)"), Some(o))
    }
    /// The same for something that belongs to a place `x` on the dock.
    pub fn at(&self, v: &Visual, x: f32) -> Result<()> {
        self.formula(v, h!("Offset.X"), &aside(&format!("Clamp(({x} - l.x) / l.r, -1, 1)")), None)
    }
    /// What the glass of the dock needs more, on the left as `el` and on the right as `er`.
    pub(crate) fn widen(&self, glass: &CompositionPropertySet) -> Result<()> {
        self.formula(glass, h!("el"), &aside("Clamp(l.x / l.r, 0, 1)"), None)?;
        self.formula(glass, h!("er"), &aside("Clamp((l.w - l.x) / l.r, 0, 1)"), None)
    }
    pub(crate) fn sides(&self, now: Instant) -> (f32, f32) {
        let k = self.k.borrow().value(now);
        let (x, r) = (self.x.borrow().value(now), self.r.get());
        (k * shove(x.max(0.0), r), k * shove((self.w.get() - x).max(0.0), r))
    }
    /// The most there can be on one side.
    pub fn room(&self) -> f32 {
        shove(self.r.get(), self.r.get())
    }
    pub fn reach(&self, r: f32) -> Result<()> {
        if self.r.replace(r) != r {
            put(&self.props, h!("r"), r)?;
        }
        Ok(())
    }
    /// The pointer is at `x` on a dock `w` wide. Reports of the pointer do not come in step with the frames, and from a
    /// distance only now and then, so the lens glides to each. While nothing is magnified it is there at once.
    pub fn follow(&self, x: f32, w: f32, on: Option<Spring>) -> Result<()> {
        if self.w.replace(w) != w {
            put(&self.props, h!("w"), w)?;
        }
        if self.x.borrow().target() == x {
            return Ok(());
        }
        let now = Instant::now();
        let on = on.filter(|_| self.k.borrow().value(now) > 0.02);
        drive(&self.props.Compositor()?, &self.props, h!("x"), &mut self.x.borrow_mut(), x, on, now)
    }
    /// 1 while the pointer is over the bar, 0 otherwise.
    pub fn strength(&self, k: f32, on: Option<Spring>) -> Result<()> {
        if self.k.borrow().target() == k {
            return Ok(());
        }
        drive(&self.props.Compositor()?, &self.props, h!("k"), &mut self.k.borrow_mut(), k, on, Instant::now())
    }
    pub fn on(&self) -> bool {
        self.k.borrow().target() > 0.0
    }
    /// Does it change anything at the moment?
    pub fn busy(&self, now: Instant) -> bool {
        !self.k.borrow().settled(now) || self.on() && !self.x.borrow().settled(now)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn what_is_magnified_never_overlaps() {
        let (r, slot, icon) = (162.0, 60.0, 38.0);
        let size = |d: f32| icon * (1.0 + (PEAK - 1.0) / 2.0 * (1.0 + ((d / r).clamp(-1.0, 1.0) * PI).cos()));
        for x in 0..60 {
            let d = |i: i32| i as f32 * slot - x as f32;
            for i in -6..6 {
                let gap = d(i + 1) + shove(d(i + 1), r) - d(i) - shove(d(i), r) - (size(d(i)) + size(d(i + 1))) / 2.0;
                assert!(gap > slot - icon - 1.0, "{gap} between {i} and the next at {x}");
            }
        }
        assert_eq!(shove(0.0, r), 0.0, "what is under the pointer stays there");
        assert!((shove(500.0, r) - (PEAK - 1.0) * r / 2.0).abs() < 1e-3 && (shove(-50.0, r) + shove(50.0, r)).abs() < 1e-3);
    }
}
