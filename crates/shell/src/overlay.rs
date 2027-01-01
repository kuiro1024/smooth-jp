//! One screen: its two windows, the islands and whatever is open above them.
use crate::clips::Flight;
use crate::haze::Haze;
use crate::layout::{self, Notch};
use crate::state::*;
use crate::surface::{px, Cx, Place, Surface};
use crate::ui::{Ctx, Spot};
use crate::views::{self, topic};
use crate::win;
use smooth_compose::halo::Halo;
use smooth_compose::lens::Lens;
use smooth_compose::parts::Frame;
use smooth_compose::play::{Away, Carrier, Held};
use smooth_platform::refract::{Ground, Pane, Piece};
use smooth_compose::{Backdrop, Bitmap, Gfx, GlassStyle, Layer, Thumbs};
use smooth_core::config::{Behind, Edge, Island};
use smooth_core::{rect, Rect};
use smooth_motion::Motion;
use smooth_platform::taskbar::Strip;
use smooth_platform::util::Monitor;
use smooth_platform::wins::Landing;
use std::rc::Rc;
use std::time::{Duration, Instant};
use windows::core::*;
use windows::Win32::System::WinRT::Composition::ICompositorDesktopInterop;
use windows::UI::Composition::Desktop::DesktopWindowTarget;
use windows::UI::Composition::*;

/// Something open on a screen.
#[derive(Clone, Debug, PartialEq)]
pub struct Panel {
    pub what: What,
    pub monitor: isize,
    /// What it belongs to: an island, a button, the point of a click.
    pub from: Rect,
}

/// A window taken from the bar by its picture, on its way to another place.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Cargo {
    pub win: isize,
    /// The pointer, on the desktop, and where on the picture it holds it, in units of the interface.
    pub at: (i32, i32),
    pub grip: (f32, f32),
    /// The part of the desktop where letting go puts it back.
    pub home: Rect,
    /// Where it goes when it is let go now, if anywhere.
    pub to: Option<Landing>,
}

/// Which island a panel grows out of, if it does.
pub fn grows_from(st: &State, w: &What) -> Option<Island> {
    if st.cfg.bar.floats() {
        None
    } else {
        panel_owner(w)
    }
}

/// The island that normally expands, even when the panel is set to float.
pub fn panel_owner(w: &What) -> Option<Island> {
    match w {
        What::Home | What::Start | What::Code | What::Clips | What::Shot | What::Update => Some(Island::Pill),
        What::Quick(_) => Some(Island::Status),
        _ => None,
    }
}
pub fn in_the_middle(w: &What) -> bool {
    matches!(w, What::Settings(_) | What::Welcome(_) | What::Switcher)
}

/// Start opens in the middle of the screen. From the button in the bar along the top it stays by that.
fn central(st: &State, ctx: Ctx, p: &Panel) -> bool {
    p.what == What::Start && st.cfg.bar.split() && layout::low(st, ctx, p.from.cy())
}

/// What becomes of everything else while this is open.
pub fn hazes(st: &State, p: Option<&Panel>) -> Behind {
    match p.map(|p| &p.what) {
        Some(What::Quick(_)) => st.cfg.look.behind_quick,
        Some(What::Start | What::Home | What::Clips | What::Widget(_) | What::Update) => st.cfg.look.behind_panels,
        _ => Behind::Unchanged,
    }
}
#[test]
fn only_what_was_opened_on_purpose_takes_the_rest_out_of_focus() {
    let look = smooth_platform::util::SystemLook { dark: true, transparency: true, animations: true, h24: true, language: "en", accent: None };
    let st = State::new(Default::default(), look);
    let of = |what| hazes(&st, Some(&Panel { what, monitor: 1, from: Rect::default() }));
    assert_eq!((of(What::Quick(Quick::Main)), of(What::Start), of(What::Shot), of(What::Switcher)), (Behind::Dimmed, Behind::Dimmed, Behind::Unchanged, Behind::Unchanged));
    assert_eq!(hazes(&st, None), Behind::Unchanged);
}

/// How much of the bar a screen shows.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Side {
    Here,
    /// The bar along the top without the dock.
    Top,
    /// Only the pill, because it has something to say.
    Pill,
    /// Nothing of it, but there is a panel in the middle of the screen.
    Panel,
    /// Nothing at all, and the window is gone too.
    Gone,
}

/// What decides about that.
#[derive(Clone, Copy, Debug, Default)]
pub struct Scene {
    /// The bar is not wanted right now.
    pub away: bool,
    /// The pointer called it back.
    pub revealed: bool,
    /// Something belonging to the bar is open.
    pub used: bool,
    pub middle: bool,
    pub news: bool,
    /// There is a bar along the top, and nothing covers it.
    pub top: bool,
}
impl Side {
    pub fn of(s: Scene) -> Side {
        match s {
            _ if !s.away || s.revealed || s.used => Side::Here,
            _ if s.top => Side::Top,
            _ if s.news => Side::Pill,
            _ if s.middle => Side::Panel,
            _ => Side::Gone,
        }
    }
    pub fn shows(self, i: Island) -> bool {
        match self {
            Side::Here => true,
            Side::Top => i != Island::Apps,
            Side::Pill => i == Island::Pill,
            Side::Panel | Side::Gone => false,
        }
    }
}

#[derive(Default, Clone)]
pub struct Shown {
    pub panel: Option<Panel>,
    pub menu: Option<Panel>,
    pub tip: Option<Panel>,
    /// The colour preview outlives hover and the bar itself.
    pub picker: Option<Panel>,
    /// An island under the pointer while it is being dragged, and the pointer's place.
    pub held: Option<(Island, f32)>,
    pub cargo: Option<Cargo>,
}

/// The layers of a screen, from the top.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Slot {
    Menu,
    Sheet,
    Pop,
    /// A notification at the top of the screen.
    Toast,
    Bar(Island),
}

pub struct Overlay {
    pub m: Monitor,
    pub scale: f32,
    pub ctx: Ctx,
    pub show: isize,
    pub input: isize,
    pub input_bounds: (i32, i32, i32, i32),
    gfx: Rc<Gfx>,
    _target: DesktopWindowTarget,
    /// The islands, and what opens above them.
    bars: ContainerVisual,
    panels: ContainerVisual,
    style: GlassStyle,
    wall: Option<Layer>,
    /// What bends the picture behind our glass, if something does.
    panes: Vec<(Slot, Pane)>,
    /// Below the panes. Made when it is needed first.
    haze: Option<Haze>,
    refracts: bool,
    /// What the pointer is on along the top has this behind it.
    halo: Halo,
    /// How much of the colour stays on bending glass with text, and whether that text is white.
    veil: (f32, Ground),
    /// Another screen continues below this one.
    beneath: bool,
    lens: Rc<Lens>,
    thumbs: Thumbs,
    thumbs_at: Option<Instant>,
    thumbs_for: Vec<(isize, Rect)>,
    strip: Option<Strip>,
    /// The one of the dock, next to that of the bar along the top.
    dock: Option<Strip>,
    strip_at: Option<Instant>,
    pub bar: Vec<(Island, Surface)>,
    /// What takes each of them over the edge and back.
    carriers: Vec<(Island, Carrier)>,
    pop: Option<Surface>,
    sheet: Option<Surface>,
    menu: Option<Surface>,
    toast: Option<Surface>,
    tip: Option<Surface>,
    /// The picture under the pointer, and the outline and the shade of the place the window goes to.
    cargo: Option<Surface>,
    target: Option<[Frame; 2]>,
    leaving: Vec<(Surface, Option<Carrier>, Option<Slot>)>,
    /// Drag previews fading out after a drop, and when to remove them.
    fading_drags: Vec<(ContainerVisual, Instant)>,
    /// Only one screenshot can own the pill. Fading clipboard drags are independent.
    shot_flight: Option<ContainerVisual>,
    /// What is being dragged out of the stash.
    held: Option<Held>,
    region: Vec<(i32, i32, i32, i32, i32)>,
    pub side: Side,
    /// The pill is out without the others, so it takes the middle of the screen.
    alone: bool,
    /// What was out of sight goes to its new place unseen.
    unseen: bool,
    /// Something is full screen here, and the edge belongs to it.
    kept_off: bool,
    /// The middle of the bar along the top has made way.
    parted: bool,
    hide_at: Option<Instant>,
}

/// The name of an icon in a dock is above the largest that gets.
const DOCK_NAME: f32 = 22.0;

impl Overlay {
    pub fn new(gfx: &Rc<Gfx>, st: &State, m: &Monitor) -> Result<Overlay> {
        let (show, input) = win::pair(m.x, m.y, m.w, m.h)?;
        Self::inside(gfx, st, m, show, input).inspect_err(|_| {
            win::destroy(input);
            win::destroy(show);
        })
    }
    fn inside(gfx: &Rc<Gfx>, st: &State, m: &Monitor, show: isize, input: isize) -> Result<Overlay> {
        let scale = m.scale * st.cfg.general.size.factor() * if st.cfg.bar.split() { layout::SMALLER } else { 1.0 };
        let notch = Notch::of(m.w, m.h, scale).filter(|_| st.cfg.bar.split());
        let ctx = Ctx { apps: 0, monitor: m.id, w: m.w as f32 / scale, h: m.h as f32 / scale, notch, band: layout::band(&st.cfg.bar, notch.is_some(), scale), k: scale };
        let c = &gfx.compositor;
        // Not the topmost layer: live pictures of windows go above it.
        let target = unsafe { c.cast::<ICompositorDesktopInterop>()?.CreateDesktopWindowTarget(smooth_platform::util::hwnd(show), false)? };
        let root = c.CreateContainerVisual()?;
        target.SetRoot(&root)?;
        let (bars, panels) = (c.CreateContainerVisual()?, c.CreateContainerVisual()?);
        root.Children()?.InsertAtTop(&bars)?;
        root.Children()?.InsertAtTop(&panels)?;
        let halo = Halo::new(gfx, (m.w as f32, (ctx.band + 16.0) * scale))?;
        bars.Children()?.InsertAtBottom(&halo.visual)?;
        let o = Overlay {
            halo,
            ctx,
            m: m.clone(),
            scale,
            show,
            input,
            input_bounds: (0, 0, 1, 1),
            gfx: gfx.clone(),
            _target: target,
            bars,
            panels,
            style: GlassStyle::new(gfx, Backdrop::Solid, scale, Self::shadow(st), false)?,
            wall: None,
            panes: vec![],
            haze: None,
            refracts: false,
            veil: (0.5, Ground::default()),
            beneath: smooth_platform::util::monitors().iter().any(|o| o.y >= m.y + m.h && o.x < m.x + m.w && o.x + o.w > m.x),
            lens: Rc::new(Lens::new(gfx, 160.0)?),
            thumbs: Thumbs::new(show),
            thumbs_at: None,
            thumbs_for: vec![],
            strip: None,
            dock: None,
            strip_at: None,
            bar: vec![],
            carriers: vec![],
            pop: None,
            sheet: None,
            menu: None,
            toast: None,
            tip: None,
            cargo: None,
            target: None,
            leaving: vec![],
            fading_drags: vec![],
            shot_flight: None,
            held: None,
            region: vec![],
            side: Side::Here,
            alone: false,
            unseen: false,
            kept_off: false,
            parted: false,
            hide_at: None,
        };
        win::visible(show, true);
        win::visible(input, true);
        Ok(o)
    }
    fn shadow(st: &State) -> f32 {
        if st.pal.dark {
            1.0
        } else {
            0.55
        }
    }
    /// Pixels of the window as units of the interface.
    pub fn point(&self, x: i32, y: i32) -> (f32, f32) {
        (x as f32 / self.scale, y as f32 / self.scale)
    }
    /// Pixels of the desktop as units of the interface on this screen.
    pub fn desktop_point(&self, sx: i32, sy: i32) -> (f32, f32) {
        self.point(sx - self.m.x, sy - self.m.y)
    }

    /// Glass made of a blurred picture of the wallpaper; `None` for live blur or a plain colour.
    pub fn restyle(&mut self, st: &State, motion: Motion, solid: bool, wall: Option<&Rc<Bitmap>>, refract: bool) -> Result<()> {
        let backdrop = match wall {
            _ if solid => Backdrop::Solid,
            Some(b) => {
                let l = self.gfx.layer()?;
                l.paint(b.w as f32, b.h as f32, 1.0, |p| p.image(b, p.area(), 0.0, 1.0))?;
                l.stretch()?;
                let brush = l.brush().cast()?;
                self.wall = Some(l);
                Backdrop::Wallpaper(brush)
            }
            None => Backdrop::Live,
        };
        self.style = GlassStyle::new(&self.gfx, backdrop, self.scale, Self::shadow(st), refract)?;
        self.refracts = refract;
        self.veil = veil(st.cfg.look.tint, st.pal.dark);
        let cx = Cx { gfx: &self.gfx, st, motion, ctx: self.ctx, scale: self.scale, lens: &self.lens };
        for s in self.bar.iter_mut().map(|b| &mut b.1).chain([&mut self.pop, &mut self.sheet, &mut self.menu, &mut self.toast, &mut self.tip, &mut self.cargo].into_iter().flatten()) {
            s.redo(&cx, &self.style)?;
        }
        self.target = None;
        Ok(())
    }

    /// The bar along the top is to have another height.
    pub fn measure(&mut self, st: &State) -> Result<()> {
        self.ctx.band = layout::band(&st.cfg.bar, self.ctx.notch.is_some(), self.scale);
        self.halo.visual.SetSize(windows_numerics::Vector2 { X: self.m.w as f32, Y: (self.ctx.band + 16.0) * self.scale })
    }

    /// Keep maximised windows off the bar, and off the part of it along the top.
    pub fn reserve(&mut self, st: &State, on: bool, top: bool) {
        let (split, k) = (st.cfg.bar.split(), self.scale);
        let height = |h: f32| (h * k).round() as i32;
        // A window can only reserve one edge.
        let (one, other) = if split { (top, on) } else { (on, false) };
        if one {
            let (up, h) = if split { (true, height(self.ctx.band)) } else { (st.cfg.bar.edge == Edge::Top, height(layout::STRIP)) };
            self.strip.get_or_insert_with(|| Strip::new(self.show, win::STRIP)).set(&self.m, up, h);
        } else {
            self.strip = None;
        }
        if other {
            self.dock.get_or_insert_with(|| Strip::new(self.input, win::STRIP)).set(&self.m, false, height(layout::DOCK_STRIP));
        } else {
            self.dock = None;
        }
        self.strip_at = (one || other).then(Instant::now);
    }
    /// Re-apply the reserved strips if Explorer dropped one from this screen's work area.
    pub fn check_strip(&mut self, st: &State) {
        let (one, other) = (self.strip.is_some(), self.dock.is_some());
        if !one && !other || self.strip_at.is_some_and(|t| t.elapsed() < Duration::from_secs(1)) {
            return;
        }
        let Some(work) = smooth_platform::taskbar::work_area(self.m.id) else { return };
        let split = st.cfg.bar.split();
        let open = |top: bool, h: f32| smooth_platform::taskbar::strip_uncovered(work, &self.m, top, (h * self.scale).round() as i32);
        let lost = if split { one && open(true, self.ctx.band) || other && open(false, layout::DOCK_STRIP) } else { open(st.cfg.bar.edge == Edge::Top, layout::STRIP) };
        if lost {
            self.reserve(st, if split { other } else { one }, one);
        }
    }
    /// The part of the monitor the bar needs, down to the edge: `left, top, right, bottom`. The bar along the
    /// top is not in anyone's way.
    pub fn area(&self, st: &State) -> (i32, i32, i32, i32) {
        let need = if st.cfg.bar.split() { layout::DOCK_STRIP } else { layout::STRIP } + 4.0 - layout::MARGIN;
        let (m, h) = (&self.m, (need * self.scale).round() as i32);
        match st.cfg.bar.edge {
            Edge::Bottom | Edge::Both => (m.x, m.y + m.h - h, m.x + m.w, m.y + m.h),
            Edge::Top => (m.x, m.y, m.x + m.w, m.y + h),
        }
    }
    pub fn forget_strip(&mut self) {
        self.strip = None;
        self.dock = None;
        self.strip_at = None;
    }

    /// Bring everything on this screen in line with the state.
    pub fn refresh(&mut self, st: &State, motion: Motion, shown: &Shown, dirty: u32) -> Result<()> {
        if dirty == topic::TIP && self.name(st, motion, shown)? {
            return Ok(());
        }
        let sh = self.gfx.shared.clone();
        let mine = |p: &Option<Panel>| p.clone().filter(|p| p.monitor == self.m.id);
        let (panel, menu, tip) = (mine(&shown.panel), mine(&shown.menu), mine(&shown.picker).or_else(|| mine(&shown.tip)));
        let grown = panel.as_ref().and_then(|p| Some((grows_from(st, &p.what)?, views::size(st, &sh, self.ctx, &p.what))));
        let mut places = layout::islands(st, &sh, &mut self.ctx, grown);
        // Adding a pin changes the width of the whole bar. Keep the switches under the pointer.
        if matches!(panel.as_ref().map(|p| &p.what), Some(What::Quick(Quick::Tray))) {
            let old = self.surface(Slot::Bar(Island::Status)).filter(|s| s.what == What::Quick(Quick::Tray));
            if let (Some(old), Some((_, new))) = (old, places.iter().find(|p| p.0 == Island::Status)) {
                let dx = old.rect.x - new.x;
                places.retain_mut(|(i, r)| {
                    r.x += dx;
                    *i == Island::Status || (r.x >= layout::MARGIN && r.right() <= self.ctx.w - layout::MARGIN)
                });
            }
        }
        // Behind the camera of a MacBook nothing could be seen of it.
        if self.alone && self.ctx.notch.is_none() {
            if let Some(p) = places.iter_mut().find(|p| p.0 == Island::Pill) {
                p.1.x = ((self.ctx.w - p.1.w) / 2.0).round();
            }
        }
        if let Some((i, x)) = shown.held {
            if let Some(p) = places.iter_mut().find(|p| p.0 == i) {
                p.1.x = x - p.1.w / 2.0;
            }
        }
        // The dock, if its icons move aside for each other.
        let dock = places.iter().find(|i| i.0 == Island::Apps && st.cfg.bar.split() && st.cfg.bar.magnify && !motion.reduced).map(|i| i.1);
        if dock.is_some() {
            self.lens.reach((views::bar::slot(st) * 2.7 * self.scale).round())?;
        }
        let ctx = self.ctx;
        let edge = move |low: bool| if low { (0.5, 1.0) } else { (0.5, 0.0) };
        let side_of = |p: &Option<Panel>| if p.as_ref().is_some_and(|p| central(st, ctx, p)) { (0.5, 0.5) } else { edge(p.as_ref().map_or(st.cfg.bar.edge != Edge::Top, |p| layout::low(st, ctx, p.from.cy()))) };
        let cx = Cx { gfx: &self.gfx, st, motion, ctx: self.ctx, scale: self.scale, lens: &self.lens };
        let size = (self.m.w as f32, self.m.h as f32);
        let first = self.bar.is_empty();
        let unseen = std::mem::take(&mut self.unseen);

        let mut old = std::mem::take(&mut self.bar);
        for (i, r) in &places {
            let what = panel.as_ref().map(|p| &p.what).filter(|_| grown.is_some_and(|(owner, _)| owner == *i)).cloned().unwrap_or(What::Island(*i));
            match old.iter().position(|b| b.0 == *i) {
                Some(k) => {
                    let (_, mut s) = old.remove(k);
                    let held = shown.held.is_some_and(|h| h.0 == *i);
                    let opens = matches!(s.what, What::Island(_)) && !matches!(what, What::Island(_));
                    // Growing swings a little, going back does not.
                    let spring = match panel {
                        _ if held || unseen => None,
                        None if r.w <= s.rect.w && r.h <= s.rect.h => motion.retreat(),
                        _ => motion.panel(),
                    };
                    s.update(&cx, &what, *r, dirty, spring)?;
                    if *i == Island::Apps && dock.is_some() {
                        s.glass.widen(&self.lens)?;
                    }
                    if opens || held {
                        s.glass.lift(0.0, motion.feedback())?;
                        // Panels lie above the other islands.
                        if let Some((_, c)) = self.carriers.iter().find(|c| c.0 == *i) {
                            self.bars.Children()?.Remove(&c.visual)?;
                            self.bars.Children()?.InsertAtTop(&c.visual)?;
                        }
                    }
                    self.bar.push((*i, s));
                }
                None => {
                    let s = Surface::new(&cx, &self.style, size, &what, *r, edge(layout::is_low(st, *i)))?;
                    if *i == Island::Apps && dock.is_some() {
                        s.glass.widen(&self.lens)?;
                    }
                    let c = Carrier::new(&self.gfx, &s.glass)?;
                    self.bars.Children()?.InsertAtTop(&c.visual)?;
                    if first || !self.side.shows(*i) {
                        c.stow()?;
                        s.glass.show()?;
                    } else {
                        s.glass.pop_in(px(*r, self.scale).center_point(), motion.popover())?;
                    }
                    self.carriers.push((*i, c));
                    self.bar.push((*i, s));
                }
            }
        }
        for (i, s) in old {
            s.glass.pop_out(motion.popover())?;
            let c = self.carriers.iter().position(|c| c.0 == i).map(|k| self.carriers.remove(k).1);
            self.leaving.push((s, c, None));
        }

        if first {
            self.carry(st, motion, None, |i| self.side.shows(i).then_some(true));
        }
        let cx = Cx { gfx: &self.gfx, st, motion, ctx: self.ctx, scale: self.scale, lens: &self.lens };

        // What floats: at most one popover, one sheet, one menu, one tooltip.
        let floating = |p: &Option<Panel>, sheet: bool| p.clone().filter(|p| grown.is_none() && in_the_middle(&p.what) == sheet);
        let apps = places.iter().find(|i| i.0 == Island::Apps && st.cfg.bar.magnify).map(|i| i.1);
        let rect_of = |p: &Panel| {
            let s = views::size(st, &sh, cx.ctx, &p.what);
            match &p.what {
                w if in_the_middle(w) || central(st, cx.ctx, p) => layout::middle(cx.ctx, s),
                What::Toast => layout::toast(st, cx.ctx, s),
                What::Menu(_) => layout::at(st, cx.ctx, p.from.x, p.from.y, s),
                // Magnified apps reach above the bar.
                What::Tip(_) if dock.is_some_and(|a| a.contains(p.from.cx(), p.from.cy())) => layout::above(st, cx.ctx, p.from, s, DOCK_NAME),
                What::Tip(_) => layout::above(st, cx.ctx, p.from, s, if apps.is_some_and(|a| a.contains(p.from.cx(), p.from.cy())) { 19.0 } else { 9.0 }),
                w if st.cfg.bar.floats() && panel_owner(w).is_some() => layout::popover(st, cx.ctx, p.from, s),
                _ => layout::above(st, cx.ctx, p.from, s, 10.0),
            }
        };
        let toast = st.toast_on(self.m.id).map(|_| Panel { what: What::Toast, monitor: self.m.id, from: Rect::default() });
        let slots = [(Some(Slot::Toast), &mut self.toast, toast, (0.5, 0.0)), (Some(Slot::Pop), &mut self.pop, floating(&panel, false), side_of(&panel)), (Some(Slot::Sheet), &mut self.sheet, floating(&panel, true), (0.5, 0.5)), (None, &mut self.menu, menu, (0.0, 0.0)), (None, &mut self.tip, tip.clone(), side_of(&tip))];
        // In a dock names are there at once, each above its icon wherever that goes.
        let named = st.cfg.bar.split().then_some(()).and(tip.as_ref()).filter(|p| places.iter().any(|i| i.0 == Island::Apps && i.1.contains(p.from.cx(), p.from.cy()))).map(|p| p.from.cx());
        for (kind, slot, want, anchor) in slots {
            if let (Some(What::Tip(_)), Some(_)) = (want.as_ref().map(|p| &p.what), named) {
                if let Some(s) = slot.take_if(|s| want.as_ref().is_some_and(|p| p.what != s.what)) {
                    s.glass.pop_out(Duration::ZERO)?;
                    self.leaving.push((s, None, None));
                }
            }
            match (slot.as_mut(), want) {
                (Some(s), Some(p)) => {
                    let r = rect_of(&p);
                    let jump = matches!(p.what, What::Menu(_)) && s.what != p.what;
                    // From one app to the next the pointer is waiting for the pictures.
                    let quick = s.what == p.what || matches!((&s.what, &p.what), (What::Windows(_), What::Windows(_)));
                    s.update(&cx, &p.what, r, dirty, if jump { None } else { motion.follow().filter(|_| quick).or(motion.panel()) })?;
                }
                (None, Some(p)) => {
                    let r = rect_of(&p);
                    let s = Surface::new(&cx, &self.style, size, &p.what, r, anchor)?;
                    self.panels.Children()?.InsertAtTop(&s.glass.root)?;
                    let at = match &p.what {
                        What::Menu(_) => (p.from.x, p.from.y),
                        What::Toast => (r.cx(), 0.0),
                        _ if anchor == (0.5, 0.5) => (r.cx(), r.cy()),
                        _ => (p.from.cx(), if anchor.1 == 1.0 { r.bottom() } else { r.y }),
                    };
                    let time = if named.is_some() && matches!(p.what, What::Tip(_)) {
                        Duration::ZERO
                    } else if p.what == What::Switcher { motion.popover().mul_f32(0.6) } else { motion.popover() };
                    s.glass.pop_in((at.0 * self.scale, at.1 * self.scale), time)?;
                    *slot = Some(s);
                }
                (Some(_), None) => {
                    let s = slot.take().unwrap();
                    // What is in pieces is nothing but motion already, and has to be out of the way at once.
                    s.glass.pop_out(motion.popover().mul_f32(if s.glass.cells() > 0 { 0.55 } else { 0.8 }))?;
                    self.leaving.push((s, None, kind));
                }
                (None, None) => {}
            }
        }
        if let (Some(s), Some(x), Some(d)) = (&self.tip, named, dock) {
            self.lens.at(&s.glass.root.cast()?, (x - d.x) * self.scale)?;
        }
        self.haul(st, motion, shown.cargo.as_ref(), dirty)?;
        if self.cargo.is_none() {
            self.pictures(motion);
        }
        self.mask(st);
        self.blur(st, motion, hazes(st, panel.as_ref()));
        Ok(())
    }
    /// From one icon of the dock to the next only the name above it changes. To go through everything for that takes
    /// longer than a frame, just while the icons are moving. `false`: it is not that simple.
    fn name(&mut self, st: &State, motion: Motion, shown: &Shown) -> Result<bool> {
        let docked = |p: &Panel, a: Rect| matches!(p.what, What::Tip(_)) && a.contains(p.from.cx(), p.from.cy());
        let mine = |p: &Option<Panel>| p.clone().filter(|p| p.monitor == self.m.id);
        let (picker, tip) = (mine(&shown.picker), mine(&shown.tip));
        if picker.is_none() && tip.is_none() && self.tip.is_none() {
            return Ok(true);
        }
        let Some(dock) = self.island(Island::Apps).filter(|_| st.cfg.bar.split() && st.cfg.bar.magnify && !motion.reduced) else { return Ok(false) };
        if picker.is_some() || tip.as_ref().is_some_and(|p| !docked(p, dock)) || self.tip.as_ref().is_some_and(|s| !matches!(s.what, What::Tip(_))) {
            return Ok(false);
        }
        if let Some(s) = self.tip.take() {
            s.glass.pop_out(if tip.is_some() { Duration::ZERO } else { motion.popover().mul_f32(0.8) })?;
            self.leaving.push((s, None, None));
        }
        let Some(p) = tip else { return Ok(true) };
        let sh = self.gfx.shared.clone();
        let cx = Cx { gfx: &self.gfx, st, motion, ctx: self.ctx, scale: self.scale, lens: &self.lens };
        let r = layout::above(st, self.ctx, p.from, views::size(st, &sh, self.ctx, &p.what), DOCK_NAME);
        let s = Surface::new(&cx, &self.style, (self.m.w as f32, self.m.h as f32), &p.what, r, (0.5, 1.0))?;
        self.panels.Children()?.InsertAtTop(&s.glass.root)?;
        s.glass.pop_in((p.from.cx() * self.scale, r.bottom() * self.scale), Duration::ZERO)?;
        self.lens.at(&s.glass.root.cast()?, (p.from.cx() - dock.x) * self.scale)?;
        self.tip = Some(s);
        Ok(true)
    }
    /// Take what is behind us out of focus, or bring it back.
    fn blur(&mut self, st: &State, motion: Motion, to: Behind) {
        let on = to != Behind::Unchanged;
        let blurs = st.look.transparency && smooth_platform::util::win11();
        if on && self.haze.as_ref().is_none_or(|h| h.blurs() != blurs) {
            self.haze = Haze::new(&self.gfx, &self.m, blurs).ok();
        }
        if let Some(h) = &mut self.haze {
            let _ = h.turn(to, motion.popover().mul_f32(if on { 1.1 } else { 0.8 }));
        }
    }

    /// The picture of a carried window, if any of it is on this screen.
    fn card(&self, c: &Cargo) -> Option<Rect> {
        let (x, y) = self.point(c.at.0 - self.m.x, c.at.1 - self.m.y);
        let (w, h) = views::widgets::PREVIEW;
        let r = rect(x - c.grip.0, y - c.grip.1, w, h);
        (r.right() > 0.0 && r.x < self.ctx.w && r.bottom() > 0.0 && r.y < self.ctx.h).then_some(r)
    }
    pub fn concerns(&self, c: &Cargo) -> bool {
        c.to.is_some_and(|l| l.monitor == self.m.id) || self.card(c).is_some()
    }
    /// The pointer moves with a window, or without one again. Screens next to each other each show
    /// their part of the picture.
    pub fn haul(&mut self, st: &State, motion: Motion, cargo: Option<&Cargo>, dirty: u32) -> Result<()> {
        if cargo.is_none() && self.cargo.is_none() && self.target.is_none() {
            return Ok(());
        }
        let cx = Cx { gfx: &self.gfx, st, motion, ctx: self.ctx, scale: self.scale, lens: &self.lens };
        let size = (self.m.w as f32, self.m.h as f32);
        let card = cargo.and_then(|c| Some((What::Carried(c.win), self.card(c)?)));
        match (self.cargo.as_mut(), &card) {
            (Some(s), Some((what, r))) => s.update(&cx, what, *r, dirty, None)?,
            (None, Some((what, r))) => {
                // At once: it takes the place of what the pointer was on.
                let s = Surface::new(&cx, &self.style, size, what, *r, (0.0, 0.0))?;
                self.panels.Children()?.InsertAtTop(&s.glass.root)?;
                s.glass.show()?;
                self.cargo = Some(s);
            }
            (Some(_), None) => {
                let s = self.cargo.take().unwrap();
                s.glass.pop_out(motion.popover())?;
                self.leaving.push((s, None, None));
                self.thumbs.clear();
                self.thumbs_for.clear();
            }
            (None, None) => {}
        }
        if self.cargo.is_some() {
            self.thumbs_at = None;
            self.thumbs_for.clear();
            let list = self.wanted_pictures();
            self.thumbs.show(&list, 9.0 * self.scale);
        }

        let k = self.scale;
        let to = cargo.and_then(|c| c.to).filter(|l| l.monitor == self.m.id).map(|l| l.seen.offset(-self.m.x as f32, -self.m.y as f32).inset(3.0 * k, 3.0 * k));
        match (to, &self.target) {
            (Some(to), t) => {
                if t.is_none() {
                    let accent = st.pal.accent;
                    let f = [Frame::new(&self.gfx, size, (2.0 * k).round(), accent)?, Frame::new(&self.gfx, size, 0.0, accent.alpha(0.12))?];
                    for f in &f {
                        self.panels.Children()?.InsertAtBottom(&f.visual)?;
                    }
                    self.target = Some(f);
                }
                for f in self.target.iter().flatten() {
                    // It opens out of the picture.
                    if let (None, Some((_, r))) = (f.at(), &card) {
                        f.go(px(*r, k), 15.0 * k, None, motion.popover())?;
                    }
                    f.go(to, 11.0 * k, motion.follow(), motion.popover())?;
                }
            }
            (None, Some(t)) => {
                for f in t {
                    f.hide(motion.popover())?;
                }
            }
            (None, None) => {}
        }
        Ok(())
    }
    /// The open popover and what is between it and the edge, on the desktop.
    pub fn nest(&self, st: &State) -> Option<Rect> {
        let r = self.pop.as_ref()?.rect;
        let r = if st.cfg.bar.edge != Edge::Top { rect(r.x, r.y, r.w, self.ctx.h - r.y) } else { rect(r.x, 0.0, r.w, r.bottom()) };
        Some(px(r, self.scale).offset(self.m.x as f32, self.m.y as f32))
    }
    /// Drop the thumbnail composition device after a display or graphics reset and refresh any open preview.
    pub fn recover_thumbs(&mut self) {
        self.thumbs.recover();
        self.thumbs_for.clear();
        let list = self.wanted_pictures();
        if list.is_empty() {
            self.thumbs_at = None;
        } else {
            self.thumbs_for = list;
            self.thumbs_at = Some(Instant::now());
        }
    }
    /// Rebuild thumbnails only when their composition device has been lost.
    pub fn check_thumbs(&mut self) {
        if !self.thumbs.healthy() {
            self.recover_thumbs();
        }
    }
    /// Live pictures of windows belong to the compositor, not to our glass, so they are placed by hand. They
    /// cannot travel with it: they go when it sets out, and come when it is there.
    fn pictures(&mut self, motion: Motion) {
        let list = self.wanted_pictures();
        let now = Instant::now();
        let there = self.pop.as_ref().map_or(Duration::ZERO, |s| s.glass.left(now));
        let delay = if self.sheet.is_some() { motion.content_out() / 2 } else { motion.popover().max(there) };
        match plan_thumbs(&list, self.thumbs.shows(&list), self.thumbs_at, &self.thumbs_for, now, delay) {
            ThumbPlan::Clear => {
                self.thumbs.clear();
                self.thumbs_at = None;
                self.thumbs_for.clear();
            }
            ThumbPlan::Shown => {
                self.thumbs_at = None;
                self.thumbs_for.clear();
            }
            ThumbPlan::Keep => {}
            ThumbPlan::Wait(at) => {
                if !self.thumbs.any(&list) {
                    // The windows of another app, whose panel this was a moment ago.
                    self.thumbs.clear();
                }
                self.thumbs_for = list;
                self.thumbs_at = Some(at);
            }
        }
    }
    fn wanted_pictures(&self) -> Vec<(isize, Rect)> {
        let k = self.scale;
        [&self.sheet, &self.pop, &self.cargo].into_iter().flatten().flat_map(|s| s.page.out.thumbs.iter().map(move |(h, r)| (*h, px(r.offset(s.rect.x, s.rect.y), k)))).collect()
    }

    /// Take clicks exactly where there is glass.
    fn mask(&mut self, st: &State) {
        let k = self.scale;
        let mut v: Vec<_> = vec![];
        if self.side != Side::Here && !self.kept_off {
            // A thread at the edge brings the bar back.
            let strip = (2.0 * k).round().max(2.0) as i32;
            let y = if st.cfg.bar.edge != Edge::Top { self.m.h - strip } else { 0 };
            v.push((0, y, self.m.w, y + strip, 0));
        }
        let resting: Vec<Rect> = self.bar.iter().filter(|b| self.side.shows(b.0) && matches!(b.1.what, What::Island(_))).map(|b| self.to_the_edge(st, b.0, b.1.rect)).collect();
        for r in resting {
            let r = px(r, k);
            v.push((r.x as i32, r.y as i32, r.right() as i32, r.bottom() as i32, 0));
        }
        for s in self.bar.iter().filter(|b| self.side.shows(b.0)).map(|b| &b.1).chain([&self.pop, &self.sheet, &self.menu, &self.toast].into_iter().flatten()) {
            let r = px(s.rect, k);
            v.push((r.x as i32, r.y as i32, r.right() as i32, r.bottom() as i32, (views::radius(&s.what, s.rect.h) * k) as i32));
        }
        if v != self.region {
            let bounds = smooth_core::layout::input_bounds(&v, self.m.w, self.m.h);
            if bounds != self.input_bounds {
                win::place(self.input, self.m.x + bounds.0, self.m.y + bounds.1, bounds.2, bounds.3);
                self.input_bounds = bounds;
            }
            win::region(self.input, (bounds.0, bounds.1), &v);
            self.region = v;
        }
    }

    /// The part between the middle of an island and the edge of the screen. It belongs to the island
    /// too: the edge is easy to hit, and the pointer is there when it has called the bar. The button for the
    /// desktop has all of its corner.
    fn to_the_edge(&self, st: &State, i: Island, r: Rect) -> Rect {
        if i == Island::Apps && st.cfg.bar.split() && self.lens.on() {
            // Large icons stick out of the dock, and still belong to it.
            let top = r.y - 24.0;
            return rect(r.x, top, r.w, self.ctx.h - top);
        }
        let corner = i == Island::ShowDesktop && r.right() > self.ctx.w - layout::MARGIN - 1.0;
        let r = if corner { rect(r.x, r.y, self.ctx.w - r.x, r.h) } else { r };
        if layout::is_low(st, i) {
            rect(r.x, r.cy(), r.w, self.ctx.h - r.cy())
        } else {
            rect(r.x, 0.0, r.w, r.cy())
        }
    }

    /// The places whose list changed under its chrome since anyone asked.
    pub fn swapped(&mut self) -> Vec<Slot> {
        let mut out = vec![];
        for (i, s) in &mut self.bar {
            if std::mem::take(&mut s.swapped) {
                out.push(Slot::Bar(*i));
            }
        }
        for (slot, s) in [(Slot::Pop, &mut self.pop), (Slot::Sheet, &mut self.sheet), (Slot::Menu, &mut self.menu), (Slot::Toast, &mut self.toast)] {
            if let Some(s) = s {
                if std::mem::take(&mut s.swapped) {
                    out.push(slot);
                }
            }
        }
        for s in [&mut self.tip, &mut self.cargo].into_iter().flatten() {
            s.swapped = false;
        }
        out
    }
    pub fn surface(&self, s: Slot) -> Option<&Surface> {
        match s {
            Slot::Menu => self.menu.as_ref(),
            Slot::Sheet => self.sheet.as_ref(),
            Slot::Pop => self.pop.as_ref(),
            Slot::Toast => self.toast.as_ref(),
            Slot::Bar(i) => self.bar.iter().find(|b| b.0 == i).map(|b| &b.1),
        }
    }
    /// Do something to a surface that may paint.
    pub fn with<R>(&mut self, st: &State, motion: Motion, s: Slot, f: impl FnOnce(&Cx, &mut Surface) -> R) -> Option<R> {
        let cx = Cx { gfx: &self.gfx, st, motion, ctx: self.ctx, scale: self.scale, lens: &self.lens };
        let surface = match s {
            Slot::Menu => self.menu.as_mut(),
            Slot::Sheet => self.sheet.as_mut(),
            Slot::Pop => self.pop.as_mut(),
            Slot::Toast => self.toast.as_mut(),
            Slot::Bar(i) => self.bar.iter_mut().find(|b| b.0 == i).map(|b| &mut b.1),
        }?;
        Some(f(&cx, surface))
    }
    /// What is at a point, from the top layer down.
    pub fn hit(&self, st: &State, x: f32, y: f32) -> Option<(Slot, Option<Place>)> {
        let mut slots = vec![Slot::Menu, Slot::Sheet, Slot::Pop, Slot::Toast];
        // An open panel covers its neighbours.
        let (open, rest): (Vec<_>, Vec<_>) = self.bar.iter().filter(|b| self.side.shows(b.0)).partition(|b| !matches!(b.1.what, What::Island(_)));
        slots.extend(open.into_iter().chain(rest).map(|b| Slot::Bar(b.0)));
        // The glass of the bar along the top is under everything on it.
        slots.sort_by_key(|s| *s == Slot::Bar(Island::Band));
        slots.into_iter().find_map(|s| {
            let f = self.surface(s)?;
            let below = || {
                let What::Island(i) = f.what else { return None };
                self.to_the_edge(st, i, f.rect).contains(x, y).then(|| ((x - f.rect.x).min(f.rect.w - 1.0), f.rect.h / 2.0))
            };
            let (lx, ly) = f.local(x, y).or_else(below)?;
            Some((s, f.page.hit(lx, ly)))
        })
    }
    /// The plate goes to what is at the pointer along the top, or away. `press`: a finger comes down on it, or is lifted.
    pub fn plate(&self, st: &State, motion: Motion, hit: Option<(Slot, Option<Place>)>, at: Option<(f32, f32)>, press: Option<bool>) {
        let k = self.scale;
        let on = hit.zip(at).and_then(|((slot, place), at)| {
            let Slot::Bar(i) = slot else { return None };
            let top = st.cfg.bar.split() && i != Island::Apps && matches!(self.surface(slot)?.what, What::Island(_));
            let (s, r) = self.spot(slot, place.filter(|_| top)?)?;
            s.glow.map(|_| (i, px(r, k), (at.0 * k, at.1 * k)))
        });
        let _ = match on {
            Some((i, r, p)) => {
                let c = st.colors(Some(i)).glow;
                if let Some(down) = press {
                    self.halo.press(down);
                }
                // Bending glass shows by itself where it is, and a colour of ours would not keep up with it exactly.
                let _ = self.halo.color(&self.gfx, if self.refracts { c.alpha(0.0) } else { c });
                self.halo.over(r, p, k, if press == Some(false) { motion.bounce() } else { motion.follow() }, motion.lens())
            }
            None => self.halo.leave(motion.follow(), motion.lens()),
        };
    }
    pub fn spot(&self, s: Slot, p: Place) -> Option<(&Spot, Rect)> {
        let f = self.surface(s)?;
        Some((f.page.spot(p)?, f.page.place(p)?.offset(f.rect.x, f.rect.y)))
    }
    pub fn island(&self, i: Island) -> Option<Rect> {
        self.bar.iter().find(|b| b.0 == i).map(|b| b.1.rect)
    }

    /// The pointer is over the apps, at `x` in units of the interface, or no longer there.
    pub fn magnify(&mut self, st: &State, x: Option<f32>, motion: Motion) {
        if let Some(x) = x {
            self.lens_to(x, motion);
        }
        let on = x.is_some() && st.cfg.bar.magnify && !motion.reduced;
        let _ = self.lens.strength(on as u8 as f32, motion.magnify());
        self.mask(st);
    }
    pub fn lens_to(&self, x: f32, motion: Motion) {
        let r = self.island(Island::Apps).unwrap_or_default();
        let _ = self.lens.follow((x - r.x) * self.scale, (r.w * self.scale).round(), motion.track());
    }

    pub fn levels(&self, v: &[f32; 5], time: Option<Duration>) {
        for (_, s) in &self.bar {
            s.page.levels(v, time);
        }
    }
    pub fn has_wave(&self) -> bool {
        self.bar.iter().any(|b| self.side.shows(b.0) && b.1.page.has_wave())
    }

    /// Send islands over the edge (`false`) or bring them back (`true`), in a wave that starts at
    /// `from`, a place along the bar, or ends there. Returns how long the last one is on its way.
    /// How far down the dock goes to be out of sight, with its shadow.
    fn sunk(&self, s: &Surface) -> f32 {
        (self.ctx.h - s.rect.y + 24.0) * self.scale
    }
    /// How far the dock has to come up, in pixels, until all of it is there. `None` if there is none.
    pub fn climb(&self, st: &State) -> Option<f32> {
        let dock = self.bar.iter().find(|b| b.0 == Island::Apps).filter(|_| st.cfg.bar.split())?;
        Some((self.ctx.h - dock.1.rect.y) * self.scale)
    }
    /// Whether the dock is above or below this place along the edge. A bar that is no dock takes all of it.
    pub fn spans(&self, st: &State, x: i32) -> bool {
        let dock = self.bar.iter().find(|b| b.0 == Island::Apps).filter(|_| st.cfg.bar.split());
        dock.is_none_or(|d| {
            let (r, x) = (d.1.rect, self.point(x - self.m.x, 0).0);
            x > r.x - 24.0 && x < r.right() + 24.0
        })
    }
    /// Hold the dock so many pixels above the edge, as far as it has been pulled; at 0 it goes back.
    pub fn pull_up(&self, motion: Motion, up: f32) {
        let dock = self.bar.iter().find(|b| b.0 == Island::Apps).zip(self.carriers.iter().find(|c| c.0 == Island::Apps));
        let Some(((_, s), (_, c))) = dock.filter(|_| self.side != Side::Here) else { return };
        let down = self.sunk(s);
        let _ = if up > 0.0 {
            c.lift(down, (self.ctx.h - s.rect.y) * self.scale - up, motion.pull())
        } else {
            c.lower(down, motion.lower(), motion.lowered())
        };
    }
    fn carry(&self, st: &State, motion: Motion, from: Option<f32>, which: impl Fn(Island) -> Option<bool>) -> Duration {
        let cx = Cx { gfx: &self.gfx, st, motion, ctx: self.ctx, scale: self.scale, lens: &self.lens };
        let x = from.unwrap_or(self.ctx.w / 2.0);
        let split = st.cfg.bar.split();
        let dy = if st.cfg.bar.edge != Edge::Top { 76.0 } else { -76.0 } * self.scale;
        // The pill alone comes out from below itself.
        let far = |r: Rect| if self.alone { 0.0 } else { (r.x - x).max(x - r.right()).max(0.0) };
        let list: Vec<_> = self.bar.iter().filter_map(|(i, s)| Some((*i, s, &self.carriers.iter().find(|c| c.0 == *i)?.1, which(*i)?))).collect();
        let (first, last) = list.iter().map(|l| far(l.1.rect)).fold((f32::MAX, 0.0f32), |a, f| (a.0.min(f), a.1.max(f)));
        let mut longest = Duration::ZERO;
        for (i, s, c, on) in list {
            if split && i == Island::Apps {
                // The dock is lifted as a whole, wherever the pointer is; its shadow goes with it.
                let down = self.sunk(s);
                let _ = if on { c.rise(down, motion.rise()) } else { c.lower(down, motion.lower(), motion.lowered()) };
                if !on {
                    longest = longest.max(motion.lowered());
                }
                continue;
            }
            if split {
                // The bar along the top comes and goes in one piece.
                let away = Away { x: 0.0, y: -(self.ctx.band + 4.0) * self.scale, scale: 1.0 };
                let _ = if on { c.enter(away, motion.retreat(), Duration::ZERO, motion.content_out()) } else { c.leave(away, motion.sink(), Duration::ZERO, motion.popover()) };
                continue;
            }
            let f = far(s.rect);
            // Gathered under the pointer, from where they spread out.
            let pull = if self.alone { 0.0 } else { ((x - s.rect.cx()) * 0.24).clamp(-150.0, 150.0) * self.scale };
            let _ = if on {
                let after = motion.wave(f - first);
                if i == Island::Apps {
                    let _ = s.page.emerge(&cx, x - s.rect.x, after);
                }
                // What grows from less swings further, so the place of the pointer stands out.
                let near = (1.0 - f / 600.0).max(0.0);
                c.enter(Away { x: pull, y: dy, scale: 0.66 - 0.36 * near }, motion.emerge(near), after, motion.content_out())
            } else {
                // The furthest go first, the last one is where the pointer was.
                let after = motion.wave((last - f) * 0.4);
                longest = longest.max(after);
                c.leave(Away { x: pull * 0.6, y: dy, scale: 0.72 }, motion.sink(), after, motion.popover())
            };
        }
        longest + motion.popover()
    }

    /// Windows shows something in the middle of the upper edge: what is there on the bar makes way for it.
    pub fn part(&mut self, st: &State, motion: Motion, on: bool) {
        if !st.cfg.bar.split() || std::mem::replace(&mut self.parted, on) == on {
            return;
        }
        let away = Away { x: 0.0, y: -(self.ctx.band + 4.0) * self.scale, scale: 1.0 };
        for (_, c) in self.carriers.iter().filter(|(i, _)| matches!(i, Island::Pill) && self.side.shows(*i)) {
            let _ = if on { c.leave(away, motion.sink(), Duration::ZERO, motion.popover()) } else { c.enter(away, motion.retreat(), Duration::ZERO, motion.content_out()) };
        }
    }
    /// Step aside, or come back. `from`: where along the bar the pointer is, if it is on this screen.
    pub fn step_aside(&mut self, st: &State, motion: Motion, side: Side, from: Option<f32>) {
        let was = std::mem::replace(&mut self.side, side);
        if was == side {
            return;
        }
        if side.shows(Island::Pill) {
            let alone = side == Side::Pill;
            self.unseen |= !was.shows(Island::Pill) && self.alone != alone;
            self.alone = alone;
        }
        let time = self.carry(st, motion, from, |i| Some(side.shows(i)).filter(|on| *on != was.shows(i)));
        if side == Side::Gone {
            // Gone from the screen altogether, so the system can hand it to the video or the game.
            self.hide_at = Some(Instant::now() + time + Duration::from_millis(60));
            if !self.kept_off {
                win::raise(self.input);
            }
        } else if was == Side::Gone {
            self.wake();
        }
        self.mask(st);
    }
    fn wake(&mut self) {
        self.hide_at = None;
        win::visible(self.show, true);
        win::raise(self.show);
        win::raise(self.input);
    }
    /// Leave the edge to what is full screen: neither the pointer nor clicks end up with us there.
    pub fn keep_off(&mut self, st: &State, on: bool) {
        if std::mem::replace(&mut self.kept_off, on) != on {
            self.mask(st);
        }
    }
    /// An island rises to meet the pointer.
    pub fn lift(&self, st: &State, i: Island, up: bool, motion: Motion) {
        let Some(s) = self.surface(Slot::Bar(i)).filter(|s| i != Island::Apps && !st.cfg.bar.split() && (!up || matches!(s.what, What::Island(_)))) else { return };
        let dy = if st.cfg.bar.edge != Edge::Top { -3.0 } else { 3.0 } * self.scale;
        let _ = s.glass.lift(if up && !motion.reduced { dy.round() } else { 0.0 }, motion.follow());
    }
    /// Would something of this size show here, with the pointer there on the desktop?
    pub fn touches(&self, (w, h): (f32, f32), at: (i32, i32)) -> bool {
        // As it leans, it takes a little more.
        let (x, y, r) = (at.0 - self.m.x, at.1 - self.m.y, (w.max(h) * self.scale) as i32 + 40);
        x > -r && x < self.m.w + r && y > -r && y < self.m.h + r
    }
    /// Something of the stash hangs on the pointer. Screens next to each other show their part of it.
    pub fn hold(&mut self, motion: Motion, b: &Bitmap, size: (f32, f32), at: (i32, i32), lean: f32) -> Result<()> {
        let k = self.scale;
        if self.held.is_none() {
            if !self.touches(size, at) {
                return Ok(());
            }
            let (w, h) = ((size.0 * k).round(), (size.1 * k).round());
            // By its lower part, so that the place it goes to can be seen.
            let v = Held::new(&self.gfx, b, (w, h), (w / 2.0, h * 0.86), k, motion.follow())?;
            self.panels.Children()?.InsertAtTop(&v.root)?;
            self.held = Some(v);
            // Over windows that stay on top as well.
            self.raise();
        }
        let v = self.held.as_ref().unwrap();
        v.at((at.0 - self.m.x) as f32, (at.1 - self.m.y) as f32)?;
        v.lean(lean, motion.swing())
    }
    /// The button is up. What was held goes into the program below, or is gone at once.
    pub fn let_go(&mut self, motion: Motion, gently: bool) {
        let Some(v) = self.held.take() else { return };
        let time = if gently { motion.popover() } else { Duration::ZERO };
        if !time.is_zero() {
            let _ = v.leave(motion.retreat(), time);
        }
        self.fading_drags.push((v.root, Instant::now() + time));
    }
    pub fn end_flight(&mut self) -> bool {
        let Some(v) = self.shot_flight.take() else { return false };
        let _ = self.panels.Children().and_then(|c| c.Remove(&v));
        true
    }
    /// The picture of a screenshot flies from the pointer into the pill. Says when it is there; `None`
    /// if it cannot go.
    pub fn fly(&mut self, st: &State, motion: Motion, f: &Flight) -> Option<Duration> {
        if st.pill() != Pill::Shot {
            return None;
        }
        let (b, at) = (&f.picture, f.at);
        let time = motion.flight();
        let k = self.scale;
        let pill = self.surface(Slot::Bar(Island::Pill)).filter(|s| !time.is_zero() && self.side.shows(Island::Pill) && matches!(s.what, What::Island(_)))?.rect;
        let to = px(views::bar::shot_place(st)?.offset(pill.x, pill.y), k);
        // As large as the pointer can hold, and all of it on the screen.
        let w = (f.width * k).min(self.m.w as f32 / 3.0);
        let h = w * to.h / to.w;
        let on = |at: i32, size: f32, all: i32| (at as f32 - size / 2.0).clamp(12.0 * k, (all as f32 - size - 12.0 * k).max(12.0 * k));
        let from = rect(on(at.0 - self.m.x, w, self.m.w), on(at.1 - self.m.y, h, self.m.h), w, h);
        let v = smooth_compose::play::fly(&self.gfx, b, k, from, to, views::bar::SHOT_ROUND * k, f.fresh, time).ok()?;
        self.panels.Children().and_then(|c| c.InsertAtTop(&v)).ok()?;
        self.shot_flight = Some(v);
        Some(time)
    }
    /// Something has landed in an island: it gives way for a moment.
    pub fn land(&self, i: Island, motion: Motion) {
        if let Some(s) = self.surface(Slot::Bar(i)).filter(|_| !motion.reduced && self.side.shows(i)) {
            let _ = s.glass.press(true, None).and_then(|_| s.glass.press(false, motion.bounce()));
        }
    }
    /// For games: not even the thread at the edge stays.
    pub fn vanish(&self, gone: bool) {
        win::visible(self.input, !gone);
    }

    /// Finish what was scheduled. Returns when to look again.
    pub fn tick(&mut self, now: Instant) -> Option<Instant> {
        let mut next: Option<Instant> = None;
        let mut soon = |t: Option<Instant>| {
            if let Some(t) = t {
                next = Some(next.map_or(t, |n| n.min(t)));
            }
        };
        for s in self.bar.iter_mut().map(|b| &mut b.1).chain([&mut self.pop, &mut self.sheet, &mut self.menu, &mut self.toast, &mut self.tip, &mut self.cargo].into_iter().flatten()) {
            soon(s.tick(now));
        }
        self.leaving.retain_mut(|(s, c, _)| {
            let t = s.tick(now);
            soon(t);
            // A surface on its way out lives until its glass is hidden.
            let keep = s.glass.leaving();
            if !keep {
                let _ = match c {
                    Some(c) => self.bars.Children().and_then(|k| k.Remove(&c.visual)),
                    None => self.panels.Children().and_then(|k| k.Remove(&s.glass.root)),
                };
            }
            keep
        });
        if self.thumbs_at.is_some_and(|t| now >= t) {
            self.thumbs_at = None;
            self.thumbs_for.clear();
            let list = self.wanted_pictures();
            self.thumbs.show(&list, 9.0 * self.scale);
        }
        soon(self.thumbs_at);
        let panels = &self.panels;
        self.fading_drags.retain(|(v, t)| {
            if now >= *t {
                let _ = panels.Children().and_then(|c| c.Remove(v));
            }
            now < *t
        });
        soon(self.fading_drags.iter().map(|f| f.1).min());
        if self.hide_at.is_some_and(|t| now >= t) {
            self.hide_at = None;
            win::visible(self.show, false);
        }
        soon(self.hide_at);
        soon(self.haze.as_mut().and_then(|h| h.tick(now)));
        next
    }
    /// Keep the bending glass exactly behind ours. `ahead`: how long until what is done now can be seen.
    /// Says whether something moves, and otherwise when to look again.
    pub fn follow(&mut self, now: Instant, ahead: Duration) -> (bool, Option<Instant>) {
        let (mut moves, mut next) = (false, None::<Instant>);
        let mut panes = std::mem::take(&mut self.panes);
        let mut kept = vec![];
        let split = self.bar.iter().any(|b| b.0 == Island::Band);
        let bar = self.bar.iter().filter(|(i, _)| !split || *i == Island::Apps).map(|(i, s)| (Slot::Bar(*i), s, self.carriers.iter().find(|c| c.0 == *i).map(|c| &c.1)));
        let rest = [(Slot::Pop, &self.pop), (Slot::Sheet, &self.sheet), (Slot::Toast, &self.toast)].into_iter().filter_map(|(k, s)| Some((k, s.as_ref()?, None)));
        let mut under = self.show;
        let band = self.carriers.iter().find(|c| c.0 == Island::Band).filter(|_| split && self.refracts);
        if let Some((r, seen)) = band.and_then(|b| b.1.below(now)).and(self.halo.seen(now + ahead)) {
            let key = Slot::Bar(Island::Band);
            let old = panes.iter().position(|p| p.0 == key).map(|n| panes.swap_remove(n).1);
            let strip = rect(0.0, 0.0, self.m.w as f32, ((self.ctx.band + 8.0) * self.scale).round());
            if let (Some(mut mine), Some(at)) = (old.or_else(|| Pane::new().ok()), pane_at(strip, &self.m, false)) {
                let piece = Piece { middle: (r.cx(), r.cy()), size: (r.w, r.h), radius: r.h.min(r.w) / 2.0, bend: (1.0, 1.0, 0.0) };
                // It lies above the writing, so that this shows in its edge.
                mine.place(at, 0.0, seen, Ground { lens: true, ..Default::default() }, self.input, &[piece]);
                kept.push((key, mine));
            }
            moves |= self.halo.busy(now);
        }
        for (slot, s, carrier) in bar.chain(rest) {
            let at = now + ahead;
            // `None`: it is not there, or fades, and stays ordinary glass for that long.
            let down = carrier.map_or(Some((0.0, false)), |c| c.below(now).map(|d| (c.below(at).map_or(d.0, |a| a.0), d.1)));
            let there = self.refracts && s.glass.visible();
            let Some((dy, sinks)) = down.filter(|_| there) else {
                if self.refracts && s.glass.visible() {
                    let soon = carrier.and_then(|c| c.busy_until(now));
                    next = [next, soon].into_iter().flatten().min();
                }
                let _ = s.glass.clear(false, 1.0, Duration::ZERO);
                continue;
            };
            let old = panes.iter().position(|p| p.0 == slot).map(|n| panes.swap_remove(n).1);
            let Some(mut mine) = old.or_else(|| Pane::new().ok()) else {
                let _ = s.glass.clear(false, 1.0, Duration::ZERO);
                continue;
            };
            let passing = s.glass.passing(now);
            moves |= s.glass.room().is_some() && self.lens.busy(now);
            moves |= sinks || passing || s.glass.wobbles(now) || !s.glass.settled(now);
            // The dock holds nothing but icons, and needs no help to be read.
            let (tint, on) = if split && slot == Slot::Bar(Island::Apps) { (0.0, Ground { deep: true, ..Default::default() }) } else { self.ground(&s.what) };
            under = behind(&mut mine, s, at, dy, on, &self.m, self.beneath, under);
            // What fades in as a whole has its glass from the start.
            let _ = s.glass.clear(true, tint, Duration::from_millis(if mine.fresh() && !passing { 120 } else { 0 }));
            kept.push((slot, mine));
        }
        // What closes takes its glass along, unless something else is there in its place already.
        for (s, _, slot) in &self.leaving {
            match slot.filter(|k| panes.iter().any(|p| p.0 == *k) && self.refracts && s.glass.leaving() && s.glass.cleared()) {
                Some(slot) => {
                    if let Some(i) = panes.iter().position(|p| p.0 == slot) {
                        let (key, mut p) = panes.swap_remove(i);
                        under = behind(&mut p, s, now + ahead, 0.0, self.ground(&s.what).1, &self.m, self.beneath, under);
                        kept.push((key, p));
                    }
                    moves = true;
                }
                None => {
                    let _ = s.glass.clear(false, 1.0, Duration::ZERO);
                }
            }
        }
        // The others are needed again and again.
        if self.refracts {
            for (slot, mut p) in panes {
                p.hide();
                kept.push((slot, p));
            }
        }
        self.panes = kept;
        if let Some(h) = &self.haze {
            h.below(under);
        }
        (moves, next)
    }
    /// How much of its colour the glass of this keeps, and what it has to be like.
    fn ground(&self, w: &What) -> (f32, Ground) {
        let (tint, on) = self.veil;
        match w {
            // Full of small print: frosted glass with a colour of its own.
            What::Start => (if on.text { tint.max(0.46) } else { 0.8 }, Ground { frost: true, ..on }),
            _ => (tint, on),
        }
    }
    /// Buttons that have come to rest go back into their pages. Returns when to look again.
    pub fn mend(&mut self, st: &State, motion: Motion, now: Instant) -> Option<Instant> {
        let cx = Cx { gfx: &self.gfx, st, motion, ctx: self.ctx, scale: self.scale, lens: &self.lens };
        let all = self.bar.iter_mut().map(|b| &mut b.1).chain([&mut self.pop, &mut self.sheet, &mut self.menu, &mut self.toast].into_iter().flatten());
        all.filter_map(|s| s.page.mend(&cx, &s.what, now)).min()
    }
    pub fn raise(&self) {
        if self.side != Side::Gone {
            win::raise(self.show);
            win::raise(self.input);
        } else if !self.kept_off {
            win::raise(self.input);
        }
    }
}

/// How much of the colour of the glass stays when it bends what is behind, and whether white text lies on it. The helper
/// holds back what is too bright for that text, so little colour is needed. The setting still goes all the way up.
fn veil(strength: f32, dark: bool) -> (f32, Ground) {
    if !dark {
        return (0.5, Ground::default());
    }
    let up = ((strength - 0.3) / 0.65).clamp(0.0, 1.0);
    ((0.6 * up.powi(3) / strength.max(0.3)).min(1.0), Ground { text: true, ..Default::default() })
}
#[test]
fn little_colour_unless_asked_for() {
    let alpha = |s: f32| s * veil(s, true).0;
    assert!(alpha(0.3) < 0.01 && (0.05..0.09).contains(&alpha(0.62)) && alpha(0.95) > 0.55);
    assert_eq!(veil(0.62, false), (0.5, Ground::default()));
}

/// Put a pane behind a surface, or piece `n` of it, as it is at a time, `dy` below its place. Says what the next pane goes under.
#[allow(clippy::too_many_arguments)]
#[allow(clippy::too_many_arguments)]
fn behind(p: &mut Pane, s: &Surface, at: Instant, dy: f32, on: Ground, m: &Monitor, beneath: bool, under: isize) -> isize {
    let (seen, shape) = s.glass.seen(at);
    let cells = s.glass.cells();
    // Glass in pieces has room around it for all they do, so that the window can stay where it is.
    let area = match s.glass.room() {
        _ if cells > 0 => roomy(s.glass.target().rect, m),
        // The same goes for a dock, which gets wider and narrower with every move of the pointer.
        Some(more) => {
            let t = s.glass.target().rect;
            rect(t.x - more - 4.0, t.y - 4.0, t.w + 2.0 * more + 8.0, t.h + 8.0)
        }
        None => shape.rect.offset(0.0, dy),
    };
    let Some(r) = pane_at(area, m, beneath) else {
        p.hide();
        return under;
    };
    let (x, y) = ((r.0 - m.x) as f32, (r.1 - m.y) as f32 - dy);
    let whole = s.glass.room().filter(|_| cells == 0).map(|_| Piece { middle: (shape.rect.cx() - x, shape.rect.cy() - y), size: (shape.rect.w, shape.rect.h), radius: shape.radius.min(shape.rect.h / 2.0), bend: (1.0, 1.0, 0.0) });
    let pieces: Vec<Piece> = (0..cells)
        .filter_map(|n| s.glass.seen_cell(at, n))
        .map(|(_, c, b)| Piece { middle: (c.rect.cx() - x, c.rect.cy() - y), size: (c.rect.w, c.rect.h), radius: c.radius, bend: (b.w, b.h, b.s) })
        .chain(whole)
        .collect();
    p.place(r, shape.radius.min(shape.rect.h / 2.0), seen, on, under, &pieces);
    p.window()
}
/// As far as something can be pulled, but not off the screen.
fn roomy(r: Rect, m: &Monitor) -> Rect {
    const ROOM: f32 = 200.0;
    let (x, y) = ((r.x - ROOM).max(0.0), (r.y - ROOM).max(0.0));
    rect(x, y, (r.right() + ROOM).min(m.w as f32) - x, (r.bottom() + ROOM).min(m.h as f32) - y)
}

/// Where on the desktop a pane goes, or nowhere if nothing of it is on this screen.
fn pane_at(r: Rect, m: &Monitor, beneath: bool) -> Option<smooth_platform::refract::Place> {
    let (l, t) = (r.x.round() as i32, r.y.round() as i32);
    let (right, mut bottom) = (r.right().round() as i32, r.bottom().round() as i32);
    if beneath {
        bottom = bottom.min(m.h);
    }
    (t < m.h && right > l && bottom > t).then_some((m.x + l, m.y + t, right - l, bottom - t))
}

impl Drop for Overlay {
    fn drop(&mut self) {
        self.panes.clear();
        self.haze = None;
        self.thumbs.clear();
        self.forget_strip();
        crate::uia::forget(self.input);
        crate::drop::refuse(self.input);
        win::destroy(self.input);
        win::destroy(self.show);
    }
}

#[derive(Debug, PartialEq)]
enum ThumbPlan {
    Clear,
    Shown,
    Keep,
    Wait(Instant),
}

/// Decide whether live window previews need a new reveal timer. Repeated refreshes while a popover
/// is still opening must keep the first deadline instead of pushing it forward indefinitely.
fn plan_thumbs(list: &[(isize, Rect)], shown: bool, pending_at: Option<Instant>, pending_for: &[(isize, Rect)], now: Instant, delay: Duration) -> ThumbPlan {
    if list.is_empty() {
        return ThumbPlan::Clear;
    }
    if shown {
        return ThumbPlan::Shown;
    }
    if pending_at.is_some() && pending_for == list {
        return ThumbPlan::Keep;
    }
    ThumbPlan::Wait(now + delay)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn refreshes_do_not_starve_pending_window_previews() {
        let t0 = Instant::now();
        let delay = Duration::from_millis(180);
        let a = [(1, rect(10.0, 20.0, 160.0, 90.0))];
        let b = [(2, rect(10.0, 20.0, 160.0, 90.0))];

        assert_eq!(plan_thumbs(&a, false, None, &[], t0, delay), ThumbPlan::Wait(t0 + delay));
        // Another refresh arrives before the reveal deadline: keep the original deadline.
        assert_eq!(plan_thumbs(&a, false, Some(t0 + delay), &a, t0 + Duration::from_millis(80), delay), ThumbPlan::Keep);
        // Once shown on a healthy device, no extra timer is armed.
        assert_eq!(plan_thumbs(&a, true, None, &[], t0 + delay, delay), ThumbPlan::Shown);
        // Switching to another app reschedules for the new target.
        assert_eq!(plan_thumbs(&b, false, Some(t0 + delay), &a, t0 + Duration::from_millis(100), delay), ThumbPlan::Wait(t0 + Duration::from_millis(100) + delay));
        // If the preview device is lost (`shown == false`), a refresh schedules recovery immediately.
        assert_eq!(plan_thumbs(&a, false, None, &[], t0 + Duration::from_secs(5), delay), ThumbPlan::Wait(t0 + Duration::from_secs(5) + delay));
        assert_eq!(plan_thumbs(&[], false, Some(t0 + delay), &a, t0, delay), ThumbPlan::Clear);
    }
    #[test]
    fn floating_panels_leave_their_islands_in_place() {
        let look = smooth_platform::util::SystemLook { dark: true, transparency: true, animations: true, h24: true, language: "en", accent: None };
        let mut st = State::new(Default::default(), look);
        for floating in [false, true, false] {
            st.cfg.bar.floating_panels = floating;
            for what in [What::Start, What::Home, What::Clips, What::Code, What::Shot, What::Update] {
                assert_eq!(grows_from(&st, &what), (!floating).then_some(Island::Pill));
            }
            assert_eq!(grows_from(&st, &What::Quick(Quick::Main)), (!floating).then_some(Island::Status));
            assert_eq!(grows_from(&st, &What::Widget(Island::Ai)), None);
        }
    }
    #[test]
    fn the_bar_leaves_only_when_nobody_needs_it() {
        let away = Scene { away: true, ..Default::default() };
        assert_eq!(Side::of(Scene { news: true, middle: true, ..Default::default() }), Side::Here);
        assert_eq!(Side::of(away), Side::Gone);
        assert_eq!(Side::of(Scene { revealed: true, ..away }), Side::Here);
        assert_eq!(Side::of(Scene { used: true, news: true, ..away }), Side::Here);
        assert_eq!(Side::of(Scene { news: true, middle: true, ..away }), Side::Pill);
        assert_eq!(Side::of(Scene { middle: true, ..away }), Side::Panel);
        assert!(Side::Pill.shows(Island::Pill) && !Side::Pill.shows(Island::Apps));
        // The bar along the top stays when the dock leaves.
        assert_eq!(Side::of(Scene { top: true, middle: true, news: true, ..away }), Side::Top);
        assert_eq!(Side::of(Scene { top: true, revealed: true, ..away }), Side::Here);
        assert!(Side::Top.shows(Island::Status) && Side::Top.shows(Island::Band) && !Side::Top.shows(Island::Apps));
    }
}
