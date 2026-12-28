//! The whole screen out of focus while a panel wants all the attention.
//!
//! It has a window of its own, below the ones of the bending glass, so that the glass bends the blurred picture. The
//! compositor does the blurring, nothing is captured, and the window is only there while it can be seen.
use crate::win;
use smooth_compose::effect::Effect;
use smooth_compose::glass::{fade, ui_color};
use smooth_compose::Gfx;
use smooth_core::color::Color;
use smooth_core::config::Behind;
use smooth_platform::util::{hwnd, Monitor};
use std::time::{Duration, Instant};
use windows::core::*;
use windows::Graphics::Effects::IGraphicsEffectSource;
use windows::Win32::System::WinRT::Composition::ICompositorDesktopInterop;
use windows::UI::Composition::Desktop::DesktopWindowTarget;
use windows::UI::Composition::*;
use windows_numerics::Vector2;

/// How much darker the screen gets: out of focus, and when that is all that happens to it.
const DIM: (f32, f32) = (0.18, 0.32);

pub struct Haze {
    window: isize,
    _target: DesktopWindowTarget,
    blur: Option<SpriteVisual>,
    dark: SpriteVisual,
    state: Behind,
    gone_at: Option<Instant>,
}
impl Haze {
    /// `blurs`: otherwise it only gets darker.
    pub fn new(gfx: &Gfx, m: &Monitor, blurs: bool) -> Result<Haze> {
        let window = win::cover(m.x, m.y, m.w, m.h)?;
        Self::inside(gfx, m, blurs, window).inspect_err(|_| win::destroy(window))
    }
    fn inside(gfx: &Gfx, m: &Monitor, blurs: bool, window: isize) -> Result<Haze> {
        let c = &gfx.compositor;
        let target = unsafe { c.cast::<ICompositorDesktopInterop>()?.CreateDesktopWindowTarget(hwnd(window), false)? };
        let root = c.CreateContainerVisual()?;
        target.SetRoot(&root)?;
        let size = Vector2 { X: m.w as f32, Y: m.h as f32 };
        let sheet = |brush: &CompositionBrush| -> Result<SpriteVisual> {
            let v = c.CreateSpriteVisual()?;
            v.SetSize(size)?;
            v.SetBrush(brush)?;
            v.SetOpacity(0.0)?;
            root.Children()?.InsertAtTop(&v)?;
            Ok(v)
        };
        let blur = if blurs {
            let src = CompositionEffectSourceParameter::Create(h!("behind"))?;
            let brush = c.CreateEffectFactory(&Effect::saturation(src.cast::<IGraphicsEffectSource>()?, 1.25))?.CreateBrush()?;
            brush.SetSourceParameter(h!("behind"), &c.CreateHostBackdropBrush()?)?;
            Some(sheet(&brush.cast()?)?)
        } else {
            None
        };
        let dark = sheet(&c.CreateColorBrushWithColor(ui_color(Color::BLACK))?.cast()?)?;
        Ok(Haze { window, _target: target, blur, dark, state: Behind::Unchanged, gone_at: None })
    }
    pub fn blurs(&self) -> bool {
        self.blur.is_some()
    }
    pub fn turn(&mut self, to: Behind, time: Duration) -> Result<()> {
        if std::mem::replace(&mut self.state, to) == to {
            return Ok(());
        }
        let on = to != Behind::Unchanged;
        if on {
            win::visible(self.window, true);
        }
        self.gone_at = (!on).then(|| Instant::now() + time + Duration::from_millis(40));
        let (blur, dark) = match to {
            Behind::Blurred if self.blurs() => (1.0, DIM.0),
            Behind::Unchanged => (0.0, 0.0),
            _ => (0.0, DIM.1),
        };
        if let Some(b) = &self.blur {
            fade(b, None, blur, time, Duration::ZERO)?;
        }
        fade(&self.dark, None, dark, time, Duration::ZERO)
    }
    /// Is it on the screen, even if only for a moment longer?
    pub fn there(&self) -> bool {
        self.state != Behind::Unchanged || self.gone_at.is_some()
    }
    /// Lie right below the window `upper`.
    pub fn below(&self, upper: isize) {
        if self.there() {
            win::tuck(self.window, upper);
        }
    }
    /// Take the window away once nothing of it can be seen. Returns when to look again.
    pub fn tick(&mut self, now: Instant) -> Option<Instant> {
        if self.gone_at.is_some_and(|t| now >= t) {
            self.gone_at = None;
            win::visible(self.window, false);
        }
        self.gone_at
    }
}
impl Drop for Haze {
    fn drop(&mut self) {
        win::destroy(self.window);
    }
}
