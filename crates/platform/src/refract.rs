//! Glass that bends what is behind it.
//!
//! Windows has no such effect for programs. A helper inside the compositor (a cut-down OpenFluidGlass) draws it behind
//! every window that carries a mark. A `Pane` is such a window: empty, right below ours, in the shape of our glass.
//! Without the helper a pane shows nothing of use, so ask `ready` first.
use crate::util::{hwnd, id};
use std::sync::{Once, OnceLock};
use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Dwm::*;
use windows::Win32::Graphics::Gdi::*;
use windows::Win32::System::DataExchange::GlobalAddAtomW;
use windows::Win32::System::LibraryLoader::{GetModuleHandleW, GetProcAddress, LoadLibraryExW, LOAD_LIBRARY_SEARCH_SYSTEM32};
use windows::Win32::UI::WindowsAndMessaging::*;

// The helper has the same names in Common/SmoothGlass.hpp.
const READY: PCWSTR = w!("Smooth.Refraction.Ready");
const VERSION: usize = 11;
const RADIUS: PCWSTR = w!("Smooth.Refraction.Radius");
const ZOOM: PCWSTR = w!("Smooth.Refraction.Zoom");
const PIECES: PCWSTR = w!("Smooth.Refraction.Pieces");
/// As many as the helper takes.
const MOST: usize = 40;
const CLASS: PCWSTR = w!("SmoothRefraction");

/// Is the helper at work, and does it speak our language? It goes with the compositor when that restarts.
pub fn ready() -> bool {
    // To see where the panes go without touching the compositor. They are only blurred then.
    if cfg!(debug_assertions) && std::env::var_os("SMOOTH_PANES").is_some() {
        return true;
    }
    unsafe { FindWindowW(w!("DWM"), None).is_ok_and(|h| GetPropW(h, READY).0 as usize == VERSION) }
}
/// How long one frame lasts.
pub fn period() -> std::time::Duration {
    let mut t = DWM_TIMING_INFO { cbSize: size_of::<DWM_TIMING_INFO>() as u32, ..Default::default() };
    let hz = unsafe { DwmGetCompositionTimingInfo(HWND::default(), &mut t) }.ok().map_or(0.0, |_| {
        let r = t.rateRefresh;
        r.uiNumerator as f32 / (r.uiDenominator.max(1)) as f32
    });
    std::time::Duration::from_secs_f32(1.0 / if (20.0..=1000.0).contains(&hz) { hz } else { 60.0 })
}
/// Wait until the compositor has shown a frame.
///
/// The clock of the compositor comes with every frame. `DwmFlush` misses one now and then, which shows as a jerk.
/// The clock is not in Windows 10, so it is looked up.
pub fn frame() {
    type Clock = unsafe extern "system" fn(u32, *const HANDLE, u32) -> u32;
    static CLOCK: OnceLock<Option<Clock>> = OnceLock::new();
    let clock = CLOCK.get_or_init(|| unsafe {
        let dcomp = LoadLibraryExW(w!("dcomp.dll"), None, LOAD_LIBRARY_SEARCH_SYSTEM32).ok()?;
        GetProcAddress(dcomp, s!("DCompositionWaitForCompositorClock")).map(|f| std::mem::transmute::<unsafe extern "system" fn() -> isize, Clock>(f))
    });
    // 0: a frame has begun. Anything else may have come back at once, and must not make the loop spin.
    if clock.is_some_and(|wait| unsafe { wait(0, std::ptr::null(), 50) } == 0) {
        return;
    }
    let _ = unsafe { DwmFlush() };
}

unsafe extern "system" fn proc(h: HWND, m: u32, w: WPARAM, l: LPARAM) -> LRESULT {
    match m {
        WM_NCHITTEST => LRESULT(HTTRANSPARENT as isize),
        WM_MOUSEACTIVATE => LRESULT(MA_NOACTIVATE as isize),
        _ => unsafe { DefWindowProcW(h, m, w, l) },
    }
}

#[repr(C)]
struct Accent {
    state: u32,
    flags: u32,
    color: u32,
    animation: u32,
}
#[repr(C)]
struct Attribute {
    which: u32,
    data: *const Accent,
    size: usize,
}
/// Blur behind, a shape of its own, and text colours by the mode of Windows. The last two are the helper's.
const MARK: Accent = Accent { state: 3, flags: 0x8000_0000 | 0x4000_0000, color: 0, animation: 0 };
fn mark(h: HWND) -> bool {
    type Set = unsafe extern "system" fn(HWND, *const Attribute) -> BOOL;
    unsafe {
        let Some(f) = GetModuleHandleW(w!("user32.dll")).ok().and_then(|m| GetProcAddress(m, s!("SetWindowCompositionAttribute"))) else { return false };
        let f: Set = std::mem::transmute(f);
        f(h, &Attribute { which: 19, data: &MARK, size: size_of::<Accent>() }).as_bool()
    }
}

/// Sixteenths of a pixel, and never 0: that would be no property at all. Above it, how much of the glass is missing, and
/// whether white text lies on it and whether it is frosted.
fn packed(radius: f32, seen: f32, on: Ground) -> usize {
    ((radius.clamp(0.0, 1000.0) * 16.0).round() as usize + 1) | (((1.0 - seen.clamp(0.0, 1.0)) * 255.0).round() as usize) << 16 | (on.text as usize) << 24 | (on.frost as usize) << 25 | (on.lens as usize) << 26 | (on.deep as usize) << 27 | (on.screen as usize) << 28
}

/// Quarters of a pixel, and the size in 1/1024. Never 0, as the size is at least 1.
fn magnified(around: (f32, f32), size: f32) -> usize {
    let part = |v: f32, at: u32| (v.round().clamp(0.0, 65535.0) as usize) << at;
    part(around.0 * 4.0, 0) | part(around.1 * 4.0, 16) | part(size.max(1.0) * 1024.0, 32)
}

/// What the glass has to be for what lies on it: `text`, white text, which needs what is bright behind held back;
/// `frost`, so much of it that only the colours behind may be left.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Ground {
    pub text: bool,
    pub frost: bool,
    /// Above what is written: clear, and its edge mirrors that.
    pub lens: bool,
    /// A dock: with nothing written on it, its edge may bend what is behind much further.
    pub deep: bool,
    /// Over a whole screen, which it magnifies (`Pane::magnify`).
    pub screen: bool,
}

/// One of several pieces of glass in the same pane, in pixels from its corner.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Piece {
    pub middle: (f32, f32),
    pub size: (f32, f32),
    pub radius: f32,
    /// `w`, `h` and `s` of the matrix `(w s; s h)` that bends it around its middle.
    pub bend: (f32, f32, f32),
}
impl Piece {
    /// All it covers, with its soft edge.
    fn bounds(&self) -> RECT {
        let ((x, y), (w, h), b) = (self.middle, self.size, self.bend);
        let (hw, hh) = ((w * b.0 + h * b.2.abs()) / 2.0 + 2.0, (h * b.1 + w * b.2.abs()) / 2.0 + 2.0);
        RECT { left: (x - hw).floor() as i32, top: (y - hh).floor() as i32, right: (x + hw).ceil() as i32, bottom: (y + hh).ceil() as i32 }
    }
    fn packed(&self) -> (usize, usize) {
        let part = |v: f32, at: u32| (v.round().clamp(0.0, 65535.0) as usize) << at;
        let ((x, y), (w, h), b) = (self.middle, self.size, self.bend);
        let place = part((x + 1024.0) * 8.0, 0) | part((y + 1024.0) * 8.0, 16) | part(w * 8.0, 32) | part(h * 8.0, 48);
        (place, part(b.0 * 8192.0, 0) | part(b.1 * 8192.0, 16) | part(b.2 * 16384.0 + 32768.0, 32) | part(self.radius.max(0.0) * 8.0 + 1.0, 48))
    }
}
/// The names of what says where a piece is and what it is like, as numbers: they are looked up every frame.
fn names(n: usize) -> (PCWSTR, PCWSTR) {
    static ATOMS: OnceLock<Vec<(u16, u16)>> = OnceLock::new();
    let all = ATOMS.get_or_init(|| {
        let atom = |s: &str, n: usize| unsafe { GlobalAddAtomW(&HSTRING::from(format!("Smooth.Refraction.{s}.{n}"))) };
        (0..MOST).map(|n| (atom("Place", n), atom("Shape", n))).collect()
    });
    let name = |a: u16| PCWSTR(a as usize as *const u16);
    (name(all[n].0), name(all[n].1))
}
fn tell(h: isize, name: PCWSTR, v: usize) {
    unsafe {
        let _ = SetPropW(hwnd(h), name, Some(HANDLE(v as _)));
    }
}

/// `left, top, width, height` on the desktop.
pub type Place = (i32, i32, i32, i32);

pub struct Pane {
    window: isize,
    at: Option<Place>,
    look: usize,
    pieces: Vec<(usize, usize, RECT)>,
    /// Just came into sight.
    fresh: bool,
}
impl Pane {
    pub fn new() -> Result<Pane> {
        Self::made(Default::default())
    }
    /// One in front of everything that lets every click through. It has no picture of its own, which would be as large as it is.
    pub fn over() -> Result<Pane> {
        let pane = Self::made(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP)?;
        unsafe { SetLayeredWindowAttributes(hwnd(pane.window), COLORREF(0), 255, LWA_ALPHA)? };
        Ok(pane)
    }
    fn made(more: WINDOW_EX_STYLE) -> Result<Pane> {
        static CLASSES: Once = Once::new();
        unsafe {
            let hi = GetModuleHandleW(None)?;
            CLASSES.call_once(|| {
                // Black is what can be seen through.
                let wc = WNDCLASSW { lpfnWndProc: Some(proc), hInstance: hi.into(), lpszClassName: CLASS, hbrBackground: HBRUSH(GetStockObject(BLACK_BRUSH).0), ..Default::default() };
                RegisterClassW(&wc);
            });
            let h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST | more, CLASS, w!(""), WS_POPUP, 0, 0, 1, 1, None, None, Some(hi.into()), None)?;
            let pane = Pane { window: id(h), at: None, look: 0, pieces: vec![], fresh: false };
            let _ = SetPropW(h, w!("NonRudeHWND"), Some(HANDLE(1 as _)));
            let (on, square, none) = (BOOL(1), DWMWCP_DONOTROUND, DWMWA_COLOR_NONE);
            let _ = DwmSetWindowAttribute(h, DWMWA_EXCLUDED_FROM_PEEK, &on as *const _ as _, 4);
            // It is there at once and gone at once, like the glass it belongs to.
            let _ = DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &on as *const _ as _, 4);
            let _ = DwmSetWindowAttribute(h, DWMWA_WINDOW_CORNER_PREFERENCE, &square as *const _ as _, 4);
            let _ = DwmSetWindowAttribute(h, DWMWA_BORDER_COLOR, &none as *const _ as _, 4);
            if !mark(h) {
                return Err(Error::from(E_NOTIMPL));
            }
            Ok(pane)
        }
    }
    /// Be there, right below the window `under`. `seen` is less than 1 while the glass comes or goes. With `pieces` only
    /// those are glass. They can go anywhere in the pane without moving the window, which would cost far more.
    pub fn place(&mut self, at: Place, radius: f32, seen: f32, on: Ground, under: isize, pieces: &[Piece]) {
        let h = hwnd(self.window);
        let look = packed(radius, seen, on);
        unsafe {
            let mut all = std::mem::replace(&mut self.look, look) != look;
            if all {
                tell(self.window, RADIUS, look);
            }
            let pieces: Vec<_> = pieces.iter().take(MOST).map(|p| (p.packed(), p.bounds())).map(|((a, b), r)| (a, b, r)).collect();
            // Where glass was and where it is now. The rest of the pane stays as it is, which spares the compositor much.
            let mut spots: Vec<RECT> = vec![];
            for (n, p) in pieces.iter().enumerate() {
                let old = self.pieces.get(n);
                let (place, shape) = names(n);
                let (moved, bent) = (old.is_none_or(|o| o.0 != p.0), old.is_none_or(|o| o.1 != p.1));
                if moved {
                    tell(self.window, place, p.0);
                }
                if bent {
                    tell(self.window, shape, p.1);
                }
                if moved || bent {
                    spots.push(p.2);
                    spots.extend(old.map(|o| o.2));
                }
            }
            if pieces.len() != self.pieces.len() {
                tell(self.window, PIECES, pieces.len());
                all = true;
            }
            self.pieces = pieces;
            self.fresh = self.at.is_none();
            let above = GetWindow(h, GW_HWNDPREV).map(id).unwrap_or(0);
            if self.at.replace(at) != Some(at) || above != under {
                let (x, y, w, t) = at;
                let _ = SetWindowPos(h, Some(hwnd(under)), x, y, w, t, SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
            }
            // The compositor does not notice a property by itself.
            if all {
                let _ = RedrawWindow(Some(h), None, None, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
            } else if !spots.is_empty() {
                for r in &spots {
                    let _ = InvalidateRect(Some(h), Some(r), true);
                }
                let _ = UpdateWindow(h);
            }
        }
    }
    /// Magnify the screen `at`, around a point from its corner that stays where it is.
    pub fn magnify(&mut self, at: Place, around: (f32, f32), size: f32) {
        tell(self.window, ZOOM, magnified(around, size));
        tell(self.window, RADIUS, packed(0.0, 1.0, Ground { screen: true, ..Default::default() }));
        // The compositor draws it anew only if the window changes. So it goes to and fro by a pixel, which nobody sees:
        // it is wider than the screen, and the helper draws it nowhere else.
        self.look ^= 1;
        let by = (self.look & 1) as i32;
        unsafe {
            let _ = SetWindowPos(hwnd(self.window), Some(HWND_TOPMOST), at.0 - by, at.1, at.2 + 1, at.3, SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
        }
        self.at = Some(at);
    }
    /// In front of everything again.
    pub fn raise(&self) {
        unsafe {
            let _ = SetWindowPos(hwnd(self.window), Some(HWND_TOPMOST), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }
    pub fn hide(&mut self) {
        if self.at.take().is_some() {
            let _ = unsafe { ShowWindow(hwnd(self.window), SW_HIDE) };
        }
    }
    pub fn window(&self) -> isize {
        self.window
    }
    pub fn fresh(&self) -> bool {
        self.fresh
    }
    pub fn shown(&self) -> bool {
        self.at.is_some()
    }
}
impl Drop for Pane {
    fn drop(&mut self) {
        unsafe {
            let _ = RemovePropW(hwnd(self.window), RADIUS);
            let _ = RemovePropW(hwnd(self.window), PIECES);
            for n in 0..self.pieces.len() {
                let _ = RemovePropW(hwnd(self.window), names(n).0);
                let _ = RemovePropW(hwnd(self.window), names(n).1);
            }
            let _ = DestroyWindow(hwnd(self.window));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn a_radius_survives_the_way_to_the_helper() {
        for r in [0.0, 0.5, 21.12, 28.0, 999.0] {
            let back = (packed(r, 1.0, Ground::default()) - 1) as f32 / 16.0;
            assert!((back - r).abs() <= 1.0 / 32.0, "{r} became {back}");
        }
        assert_eq!(packed(0.0, 1.0, Ground::default()), 1);
        assert_eq!(packed(0.0, 1.0, Ground { lens: true, ..Default::default() }), 1 << 26 | 1);
        assert_eq!(packed(0.0, 1.0, Ground { deep: true, ..Default::default() }), 1 << 27 | 1);
        assert_eq!(packed(0.0, 0.0, Ground { screen: true, ..Default::default() }), 1 << 28 | 255 << 16 | 1);
        assert_eq!(packed(1000.0, 0.0, Ground { text: true, ..Default::default() }), 1 << 24 | 255 << 16 | 16001);
    }
    #[test]
    fn a_piece_survives_the_way_to_the_helper() {
        for (w, h, s) in [(1.0f32, 1.0f32, 0.0f32), (1.31, 0.87, -0.22), (0.55, 1.6, 0.4)] {
            let p = Piece { middle: (-20.25, 733.5), size: (267.0, 97.125), radius: 46.5, bend: (w, h, s) }.packed();
            let part = |v: usize, at: u32| (v >> at & 0xffff) as f32;
            assert_eq!((part(p.0, 0) / 8.0 - 1024.0, part(p.0, 16) / 8.0 - 1024.0, part(p.0, 32) / 8.0, part(p.0, 48) / 8.0), (-20.25, 733.5, 267.0, 97.125));
            assert!((part(p.1, 0) / 8192.0 - w).abs() < 2e-4 && (part(p.1, 16) / 8192.0 - h).abs() < 2e-4 && ((part(p.1, 32) - 32768.0) / 16384.0 - s).abs() < 2e-4);
            assert_eq!((part(p.1, 48) - 1.0) / 8.0, 46.5);
        }
    }
    #[test]
    fn a_piece_knows_all_it_covers() {
        let p = |bend| Piece { middle: (100.0, 50.0), size: (80.0, 40.0), radius: 20.0, bend }.bounds();
        assert_eq!(p((1.0, 1.0, 0.0)), RECT { left: 58, top: 28, right: 142, bottom: 72 });
        assert_eq!(p((1.0, 1.0, -0.5)), RECT { left: 48, top: 8, right: 152, bottom: 92 });
    }
    #[test]
    fn where_it_magnifies_fits_into_one_number() {
        assert_eq!(magnified((0.0, 0.0), 1.0), 1024 << 32);
        assert_eq!(magnified((10.5, 2159.75), 2.5), 2560 << 32 | 8639 << 16 | 42);
        assert_eq!(magnified((-5.0, 1e9), 0.0), 1024 << 32 | 65535 << 16);
    }
    #[test]
    fn a_pane_over_everything_is_no_obstacle() {
        let mut p = Pane::over().unwrap();
        p.magnify((-4000, -4000, 300, 60), (10.0, 10.0), 2.0);
        let rect = |p: &Pane| {
            let mut r = RECT::default();
            unsafe { GetWindowRect(hwnd(p.window), &mut r).unwrap() };
            r
        };
        let was = rect(&p);
        p.magnify((-4000, -4000, 300, 60), (10.0, 10.0), 2.0);
        assert_ne!(was, rect(&p), "or the compositor would not notice");
        assert!([was, rect(&p)].iter().all(|r| r.left <= -4000 && r.right >= -3700), "all of the screen is covered either way");
        let ex = WINDOW_EX_STYLE(unsafe { GetWindowLongW(hwnd(p.window), GWL_EXSTYLE) } as u32);
        assert!(ex.contains(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE), "what has both lets clicks through to other programs");
    }
    #[test]
    fn a_pane_goes_where_it_is_told_and_takes_no_clicks() {
        let mut p = Pane::new().unwrap();
        let h = hwnd(p.window);
        assert!(!p.shown());
        let one = Piece { middle: (50.0, 30.0), size: (80.0, 40.0), radius: 20.0, bend: (1.0, 1.0, 0.0) };
        p.place((-4000, -4000, 300, 60), 22.0, 1.0, Ground::default(), 0, &[one, one]);
        let mut r = RECT::default();
        unsafe {
            GetWindowRect(h, &mut r).unwrap();
            assert_eq!((r.left, r.top, r.right, r.bottom), (-4000, -4000, -3700, -3940));
            assert!(IsWindowVisible(h).as_bool());
            assert_eq!(GetPropW(h, RADIUS).0 as usize, 22 * 16 + 1);
            assert_eq!(SendMessageW(h, WM_NCHITTEST, None, None).0, HTTRANSPARENT as isize);
            assert_eq!(GetPropW(h, PIECES).0 as usize, 2);
            assert_eq!(GetPropW(h, w!("Smooth.Refraction.Shape.1")).0 as usize, one.packed().1);
            p.place((-4000, -4000, 300, 60), 22.0, 1.0, Ground::default(), 0, &[]);
            assert!(GetPropW(h, PIECES).is_invalid());
            p.hide();
            assert!(!IsWindowVisible(h).as_bool() && !p.shown());
            drop(p);
            assert!(!IsWindow(Some(h)).as_bool());
        }
    }
}
