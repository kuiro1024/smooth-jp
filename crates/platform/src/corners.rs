//! Round corners and some space for windows that fill the screen or a side of it.
//!
//! Windows makes those square and lets nobody change that, so each corner gets a tiny window of ours right above
//! the program, with the desktop picture on it and the round part left open. Clicks go through.
use crate::image::Pixels;
use crate::util::{hwnd, id, monitors, Monitor};
use crate::wallpaper;
use crate::wins;
use std::cell::{Cell, RefCell};
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering::Relaxed};
use std::sync::Mutex;
use std::time::{Duration, Instant};
use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Dwm::*;
use windows::Win32::Graphics::Gdi::*;
use windows::Win32::System::LibraryLoader::{GetModuleHandleW, GetProcAddress};
use windows::Win32::System::Threading::GetCurrentThreadId;
use windows::Win32::UI::Accessibility::*;
use windows::Win32::UI::WindowsAndMessaging::*;

/// In units of the interface; a little more than an ordinary window has.
const RADIUS: f32 = 10.0;
/// Half the space between two windows at the sides of the screen.
const SPACE: f32 = 5.0;
/// The edges of a maximised window that hang over those of the screen.
const FRAME: f32 = 8.0;
/// Right after a window went to a side, Windows offers others for the rest of the screen, but not if the window has
/// moved by then. The offer stands after 80 ms.
const OFFER: Duration = Duration::from_millis(110);
/// A program may insist on its own size. After so many attempts it gets its way.
const ATTEMPTS: u32 = 3;
/// After that long it is a new matter.
const AFRESH: Duration = Duration::from_secs(3);
/// A window that takes its place glides there; before that there is nothing to see of its line.
const GLIDE: Duration = Duration::from_millis(260);
/// The order of the windows has settled by then.
const SETTLE: Duration = Duration::from_millis(40);
/// The colours that go with the focus are there by then.
const FOCUS: Duration = Duration::from_millis(120);
/// Not more often than that, while something is in front, and less and less often: reading the screen holds up
/// everything that draws on it.
const COVERED: Duration = Duration::from_millis(500);
fn covered(looks: u32) -> Duration {
    COVERED * (1 << looks.min(6))
}
/// Just before it arrives. Earlier its corners would wait there for it.
const UNDERWAY: Duration = Duration::from_millis(210);
/// While a window glides to its place it is drawn in front of everything next to it. For that long its corners
/// are in front of everything as well.
const ARRIVAL: Duration = Duration::from_millis(300);
/// More windows than that on top of each other are not worth the trouble.
const MOST: usize = 10;
/// The picture is kept this much smaller.
const LESS: i32 = 4;

static ON: AtomicBool = AtomicBool::new(false);
static SPACED: AtomicBool = AtomicBool::new(false);
static CLEAR: AtomicBool = AtomicBool::new(false);
static THREAD: AtomicU32 = AtomicU32::new(0);
const AGAIN: u32 = WM_APP + 1;
const PICTURE: u32 = WM_APP + 2;

/// Start or stop: round corners, space between the windows, and nothing maximised below a bar along the top.
pub fn set(round: bool, spaced: bool, clear: bool) {
    static STARTED: AtomicBool = AtomicBool::new(false);
    let same = ON.swap(round, Relaxed) == round;
    let same = SPACED.swap(spaced, Relaxed) == spaced && same;
    let same = CLEAR.swap(clear, Relaxed) == clear && same;
    if (round || spaced || clear) && !STARTED.swap(true, Relaxed) {
        crate::util::thread("corners", run);
    } else if !same {
        tell(AGAIN);
    }
}
/// A window with space around it: where Windows had put it, with its invisible edges, and where it is seen now.
struct Moved {
    window: isize,
    cell: RECT,
    seen: RECT,
}
static MOVED: Mutex<Vec<Moved>> = Mutex::new(vec![]);
fn seen(h: HWND) -> Option<RECT> {
    let mut r = RECT::default();
    unsafe { DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &mut r as *mut _ as _, size_of::<RECT>() as u32) }.ok().map(|_| r)
}
/// Longer than that a key must not wait, whatever the program does.
const PATIENCE: Duration = Duration::from_millis(80);
/// Win and an arrow are about to move the window in front. Windows goes by where it has put the window, so the
/// window goes back there first; the space follows again. It has to be there before Windows sees the key, or the
/// two get in each other's way.
pub fn rejoin() {
    let h = wins::foreground();
    let Some(c) = MOVED.try_lock().ok().and_then(|l| l.iter().find(|m| m.window == h).map(|m| (m.cell, m.seen))) else { return };
    let w = hwnd(h);
    if !arranged(w) || seen(w) != Some(c.1) || wins::hung(h) {
        return;
    }
    let (done, wait) = std::sync::mpsc::channel();
    let c = c.0;
    crate::util::thread("rejoin", move || {
        unsafe {
            let _ = SetWindowPos(hwnd(h), None, c.left, c.top, c.right - c.left, c.bottom - c.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        let _ = done.send(());
    });
    let _ = wait.recv_timeout(PATIENCE);
}
/// Where a window goes that Windows has put at `r`, with half the space `by` around it, and all of it towards the
/// edges of the screen. `None` if it is not where Windows puts them: it has moved already, or somebody gave it
/// another size since.
fn spaced(r: RECT, work: RECT, by: i32) -> Option<RECT> {
    let at = |a: i32, b: i32| (a - b).abs() <= 1;
    let edges = [at(r.left, work.left), at(r.top, work.top), at(r.right, work.right), at(r.bottom, work.bottom)];
    let [l, t, right, b] = edges.map(|e| if e { by * 2 } else { by });
    edges.contains(&true).then(|| RECT { left: r.left + l, top: r.top + t, right: r.right - right, bottom: r.bottom - b })
}
/// The desktop has another picture, or there are other screens.
pub fn repaint() {
    tell(PICTURE);
}
fn tell(what: u32) {
    let t = THREAD.load(Relaxed);
    if t != 0 {
        unsafe {
            let _ = PostThreadMessageW(t, what, WPARAM(0), LPARAM(0));
        }
    }
}

/// How much of a pixel of the corner lies outside the round part, on the line around the window, and on the faint
/// one within that. `x` and `y` count from the very corner.
fn parts(x: i32, y: i32, r: i32, line: Option<Line>) -> [f32; 3] {
    const FINE: i32 = 4;
    let (wide, all) = line.map_or((0, 0), |l| (l.wide, l.all));
    let mut n = [0; 3];
    for i in 0..FINE * FINE {
        let at = |v: i32, k: i32| r as f32 - (v as f32 + (k as f32 + 0.5) / FINE as f32);
        let deep = r as f32 - at(x, i % FINE).hypot(at(y, i / FINE));
        if deep < 0.0 {
            n[0] += 1;
        } else if deep < wide as f32 {
            n[1] += 1;
        } else if deep < all as f32 {
            n[2] += 1;
        }
    }
    n.map(|n| n as f32 / (FINE * FINE) as f32)
}
/// The line Windows draws around a window at the side of the screen. It stops where a corner covers it, so the
/// corner draws the rest.
#[derive(Clone, Copy, Debug, PartialEq)]
struct Line {
    colour: [u8; 3],
    /// In pixels: the line itself, and together with the faint one inside.
    wide: i32,
    all: i32,
}
/// The desktop shines through the faint one, with this much of the line's colour on it.
const FAINT: f32 = 0.25;
/// The line as seen on the screen, from a few places where it runs: the colours there from the edge inwards.
/// `None` if they do not agree, because something else is in front of it.
fn line_of(seen: &[Vec<[u8; 3]>]) -> Option<Option<Line>> {
    let same = |a: [u8; 3], b: [u8; 3]| (0..3).all(|i| a[i].abs_diff(b[i]) <= 12);
    let most = |n: usize| n * 8 >= seen.len() * 5;
    let colour = seen.iter().map(|s| s[0]).max_by_key(|c| seen.iter().filter(|s| same(s[0], *c)).count())?;
    if !most(seen.iter().filter(|s| same(s[0], colour)).count()) {
        return None;
    }
    let all = seen[0].len() - 1;
    let on = |deep: usize| most(seen.iter().filter(|s| same(s[deep], colour)).count());
    // Not a line if the window goes on like that.
    Some((!on(all)).then(|| Line { colour, wide: (0..all).take_while(|d| on(*d)).count() as i32, all: all as i32 }))
}
/// Look at the line around a window, next to its corners.
fn look_at(window: isize, r: RECT, size: i32) -> Option<Option<Line>> {
    let mut all = 0u32;
    unsafe {
        let _ = DwmGetWindowAttribute(hwnd(window), DWMWA_VISIBLE_FRAME_BORDER_THICKNESS, &mut all as *mut _ as _, 4);
    }
    if !(1..=8).contains(&all) {
        return Some(None);
    }
    let (n, far) = (all as i32 + 1, size + 3);
    // Where each place starts, and the way inwards.
    let mut places = vec![];
    for (x, dx) in [(r.left, 1), (r.right - 1, -1)] {
        for (y, dy) in [(r.top, 1), (r.bottom - 1, -1)] {
            places.push(((x + dx * far, y), (0, dy)));
            places.push(((x, y + dy * far), (dx, 0)));
        }
    }
    unsafe {
        let ours = |p: &((i32, i32), (i32, i32))| id(GetAncestor(WindowFromPoint(POINT { x: p.0 .0, y: p.0 .1 }), GA_ROOT)) == window;
        // The edge of the screen belongs to the bar, and a notification may hang over a corner: the others will do.
        places.retain(ours);
        if places.len() < 3 {
            return None;
        }
        let screen = GetDC(None);
        let dc = CreateCompatibleDC(Some(screen));
        let bitmap = CreateCompatibleBitmap(screen, n, n);
        let old = SelectObject(dc, bitmap.into());
        let seen: Vec<Vec<[u8; 3]>> = places
            .iter()
            .map(|&((x, y), (dx, dy))| {
                let (w, h) = (if dx != 0 { n } else { 1 }, if dy != 0 { n } else { 1 });
                let (left, top) = (if dx < 0 { x - n + 1 } else { x }, if dy < 0 { y - n + 1 } else { y });
                let _ = BitBlt(dc, 0, 0, w, h, Some(screen), left, top, SRCCOPY);
                (0..n)
                    .map(|i| {
                        let c = GetPixel(dc, x + dx * i - left, y + dy * i - top).0;
                        [(c >> 16) as u8, (c >> 8) as u8, c as u8]
                    })
                    .collect()
            })
            .collect();
        SelectObject(dc, old);
        let _ = DeleteObject(bitmap.into());
        let _ = DeleteDC(dc);
        ReleaseDC(None, screen);
        line_of(&seen)
    }
}
/// Between its pixels, at a place in pixels of the screen.
fn colour(p: &Pixels, x: f32, y: f32) -> [f32; 3] {
    let (x, y) = ((x / LESS as f32 - 0.5).clamp(0.0, p.w as f32 - 1.0), (y / LESS as f32 - 0.5).clamp(0.0, p.h as f32 - 1.0));
    let (x0, y0) = (x as u32, y as u32);
    let (x1, y1) = ((x0 + 1).min(p.w - 1), (y0 + 1).min(p.h - 1));
    let (fx, fy) = (x.fract(), y.fract());
    let at = |x: u32, y: u32, c: usize| p.bgra[((y * p.w + x) * 4) as usize + c] as f32;
    [0, 1, 2].map(|c| (at(x0, y0, c) * (1.0 - fx) + at(x1, y0, c) * fx) * (1.0 - fy) + (at(x0, y1, c) * (1.0 - fx) + at(x1, y1, c) * fx) * fy)
}
/// Where corner `n` of a window is: left or right, top or bottom.
fn place(r: RECT, n: usize, size: i32) -> (i32, i32) {
    (if n % 2 == 0 { r.left } else { r.right - size }, if n < 2 { r.top } else { r.bottom - size })
}

struct Screen {
    m: Monitor,
    picture: Pixels,
}
/// A window with round corners.
struct Round {
    window: isize,
    rect: RECT,
    size: i32,
    shown: bool,
    /// The window has only just started on its way: when to show them.
    ready: Instant,
    /// Until when they are in front of everything.
    over: Option<Instant>,
    /// How often they were put in place without being found there.
    tries: u32,
    line: Option<Line>,
    /// Its line may have another colour than before: when to look at it.
    look: Option<Instant>,
    /// How often that was in vain.
    looks: u32,
    front: bool,
    corners: [HWND; 4],
}
impl Drop for Round {
    fn drop(&mut self) {
        for c in self.corners {
            unsafe {
                let _ = DestroyWindow(c);
            }
        }
    }
}
impl Round {
    fn new(window: isize, rect: RECT, size: i32) -> Option<Round> {
        let ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        let mut corners = [HWND::default(); 4];
        for n in 0..4 {
            let made = unsafe { CreateWindowExW(ex, w!("STATIC"), None, WS_POPUP | WS_DISABLED, 0, 0, size, size, None, None, GetModuleHandleW(None).ok().map(|m| m.into()), None) };
            match made {
                Ok(h) => corners[n] = h,
                Err(_) => {
                    for c in &corners[..n] {
                        unsafe {
                            let _ = DestroyWindow(*c);
                        }
                    }
                    return None;
                }
            }
        }
        Some(Round { window, rect, size, shown: false, ready: Instant::now() + UNDERWAY, over: None, tries: 0, line: None, look: None, looks: 0, front: false, corners })
    }
    fn hide(&mut self) {
        if std::mem::take(&mut self.shown) {
            for c in self.corners {
                unsafe {
                    let _ = ShowWindow(c, SW_HIDE);
                }
            }
        }
    }
    /// In front of everything, or no longer.
    fn go_over(&self, on: bool) {
        for c in self.corners {
            unsafe {
                let _ = SetWindowPos(c, Some(if on { HWND_TOPMOST } else { HWND_NOTOPMOST }), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | if on { SWP_SHOWWINDOW } else { Default::default() });
            }
        }
    }
    fn paint(&self, s: &Screen) -> Result<()> {
        let size = self.size;
        unsafe {
            let dc = CreateCompatibleDC(None);
            let info = BITMAPINFO {
                bmiHeader: BITMAPINFOHEADER { biSize: size_of::<BITMAPINFOHEADER>() as u32, biWidth: size, biHeight: -size, biPlanes: 1, biBitCount: 32, biCompression: BI_RGB.0, ..Default::default() },
                ..Default::default()
            };
            let mut bits = std::ptr::null_mut();
            let bitmap = CreateDIBSection(Some(dc), &info, DIB_RGB_COLORS, &mut bits, None, 0).inspect_err(|_| {
                let _ = DeleteDC(dc);
            })?;
            let old = SelectObject(dc, bitmap.into());
            let mut done = Ok(());
            for (n, h) in self.corners.iter().enumerate() {
                let (left, top) = place(self.rect, n, size);
                let px = std::slice::from_raw_parts_mut(bits as *mut u8, (size * size * 4) as usize);
                for y in 0..size {
                    for x in 0..size {
                        let [out, line, faint] = parts(if n % 2 == 0 { x } else { size - 1 - x }, if n < 2 { y } else { size - 1 - y }, size, self.line);
                        // The desktop, and the colour of the line.
                        let (desk, own) = (out + faint * (1.0 - FAINT), line + faint * FAINT);
                        let paint = self.line.map_or([0; 3], |l| l.colour);
                        let c = colour(&s.picture, (left + x - s.m.x) as f32 + 0.5, (top + y - s.m.y) as f32 + 0.5);
                        let at = ((y * size + x) * 4) as usize;
                        for k in 0..3 {
                            px[at + k] = (c[k] * desk + paint[k] as f32 * own).round() as u8;
                        }
                        px[at + 3] = ((desk + own) * 255.0).round() as u8;
                    }
                }
                let _ = GdiFlush();
                let blend = BLENDFUNCTION { BlendOp: AC_SRC_OVER as u8, SourceConstantAlpha: 255, AlphaFormat: AC_SRC_ALPHA as u8, ..Default::default() };
                done = done.and(UpdateLayeredWindow(*h, None, Some(&POINT { x: left, y: top }), Some(&SIZE { cx: size, cy: size }), Some(dc), Some(&POINT::default()), COLORREF(0), Some(&blend), ULW_ALPHA));
            }
            SelectObject(dc, old);
            let _ = DeleteObject(bitmap.into());
            let _ = DeleteDC(dc);
            done
        }
    }
    /// Are they directly above their window, with nothing in between?
    fn in_place(&self) -> bool {
        let mut h = hwnd(self.window);
        (0..4).all(|_| {
            h = unsafe { GetWindow(h, GW_HWNDPREV) }.unwrap_or_default();
            self.corners.contains(&h)
        })
    }
    /// Returns whether to make sure of it a little later: while a window comes to the front, others may still move past us.
    fn raise(&mut self) -> bool {
        if self.shown && self.in_place() {
            self.tries = 0;
            return false;
        }
        unsafe {
            // Behind whatever is in front of the window.
            let mut above = GetWindow(hwnd(self.window), GW_HWNDPREV).unwrap_or_default();
            while self.corners.contains(&above) {
                above = GetWindow(above, GW_HWNDPREV).unwrap_or_default();
            }
            let topmost = |h: HWND| GetWindowLongW(h, GWL_EXSTYLE) as u32 & WS_EX_TOPMOST.0 != 0;
            let after = if above.is_invalid() || topmost(above) && !topmost(hwnd(self.window)) { HWND_TOP } else { above };
            for c in self.corners {
                let _ = SetWindowPos(c, Some(after), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
            }
        }
        self.shown = true;
        self.tries += 1;
        self.tries < 8
    }
}

type Arranged = unsafe extern "system" fn(HWND) -> BOOL;
/// Whether a window has been snapped to a side. Windows has no public name for it in the import library.
fn arranged(h: HWND) -> bool {
    thread_local!(static ASK: Option<Arranged> = unsafe {
        GetModuleHandleW(w!("user32.dll")).ok().and_then(|m| GetProcAddress(m, s!("IsWindowArranged"))).map(|f| std::mem::transmute::<unsafe extern "system" fn() -> isize, Arranged>(f))
    });
    ASK.with(|f| f.is_some_and(|f| unsafe { f(h).as_bool() }))
}
fn fills(h: HWND) -> bool {
    unsafe { IsZoomed(h).as_bool() || arranged(h) }
}
/// Whether it is as good as maximised, from the upper edge of the screen, without having told Windows. What covers
/// the whole screen is something else: a video or a game.
fn spans(h: HWND) -> bool {
    unsafe {
        let mut m = MONITORINFO { cbSize: size_of::<MONITORINFO>() as u32, ..Default::default() };
        let mut r = RECT::default();
        WINDOW_STYLE(GetWindowLongW(h, GWL_STYLE) as u32).contains(WS_THICKFRAME) && GetWindowRect(h, &mut r).is_ok() && GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mut m).as_bool() && is_spanning(r, m.rcMonitor)
    }
}
fn is_spanning(r: RECT, screen: RECT) -> bool {
    let most = (screen.bottom - screen.top) * 3 / 5;
    r.left == screen.left && r.right == screen.right && r.top == screen.top && r.bottom - r.top > most && r.bottom < screen.bottom
}
/// Some programs with a title bar of their own maximise from the upper edge of the screen and leave out the dock only.
/// Where such a window belongs, if part of it is below the bar. `frame`: so much hangs over the edges by right.
fn below_bar(r: RECT, screen: RECT, work: RECT, frame: i32) -> Option<RECT> {
    (r.top + frame + 2 < work.top && work.top < screen.bottom).then(|| {
        let over = (screen.top - r.top).clamp(0, frame);
        RECT { top: work.top - over, bottom: work.bottom + over, ..r }
    })
}

#[derive(Default)]
struct Corners {
    screens: Vec<Screen>,
    list: Vec<Round>,
    /// Windows that are to make space: from where, since when, and how often they were told.
    told: Vec<(isize, RECT, Instant, u32)>,
    /// Windows that were below the bar: where, when they were last told, and how often in a row.
    under: Vec<(isize, RECT, Instant, u32)>,
    /// One of them has to wait that long.
    later: Option<Duration>,
    /// The line seen last. Most windows have the same.
    line: Option<Line>,
}
impl Corners {
    /// Make space around a window that has just been put to a side. Returns where it is then.
    fn space(&mut self, h: isize, r: RECT, work: RECT, by: i32) -> RECT {
        let Some(to) = spaced(r, work, by) else {
            self.told.retain(|t| t.0 != h);
            return r;
        };
        let k = self.told.iter().position(|t| t.0 == h).unwrap_or_else(|| {
            self.told.push((h, r, Instant::now(), 0));
            self.told.len() - 1
        });
        let told = &mut self.told[k];
        if told.1 != r {
            (told.1, told.2, told.3) = (r, Instant::now(), 0);
        }
        let waited = told.2.elapsed();
        if waited < OFFER {
            let left = OFFER - waited;
            self.later = Some(self.later.map_or(left, |l| l.min(left)));
            return r;
        }
        told.3 += 1;
        if told.3 > ATTEMPTS {
            return r;
        }
        unsafe {
            let w = hwnd(h);
            let mut all = RECT::default();
            // Around what is seen of it there are invisible edges to be grabbed.
            let done = GetWindowRect(w, &mut all).is_ok() && {
                let (x, y) = (to.left - (r.left - all.left), to.top - (r.top - all.top));
                let (right, bottom) = (to.right + (all.right - r.right), to.bottom + (all.bottom - r.bottom));
                SetWindowPos(w, None, x, y, right - x, bottom - y, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS).is_ok()
            };
            if done {
                if let Ok(mut list) = MOVED.lock() {
                    list.retain(|m| m.window != h && wins::exists(m.window));
                    list.push(Moved { window: h, cell: all, seen: to });
                }
                to
            } else {
                told.3 = ATTEMPTS;
                r
            }
        }
    }
    /// Move a window that is below the bar out of there. Returns where it is seen then.
    fn clear(&mut self, h: isize, r: RECT, to: RECT) -> RECT {
        let now = Instant::now();
        let k = self.under.iter().position(|u| u.0 == h && u.1 == r).unwrap_or_else(|| {
            self.under.retain(|u| u.0 != h);
            self.under.push((h, r, now, 0));
            self.under.len() - 1
        });
        let u = &mut self.under[k];
        let waited = now - u.2;
        if u.3 > 0 && waited > AFRESH {
            u.3 = 0;
        }
        if waited < OFFER {
            let left = OFFER - waited;
            self.later = Some(self.later.map_or(left, |l| l.min(left)));
            return r;
        }
        if u.3 >= ATTEMPTS {
            return r;
        }
        (u.2, u.3) = (now, u.3 + 1);
        unsafe {
            let (w, mut all) = (hwnd(h), RECT::default());
            if GetWindowRect(w, &mut all).is_err() {
                return r;
            }
            let (x, y) = (all.left, all.top + to.top - r.top);
            let (cx, cy) = (all.right - all.left, all.bottom + to.bottom - r.bottom - y);
            if SetWindowPos(w, None, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS).is_ok() { to } else { r }
        }
    }
    fn load(&mut self) {
        let small = |m: &Monitor| wallpaper::pixels(&wallpaper::current(m.x + m.w / 2, m.y + m.h / 2), (m.w / LESS).max(1) as u32, (m.h / LESS).max(1) as u32);
        self.screens = monitors().into_iter().map(|m| Screen { picture: small(&m), m }).collect();
        self.list.clear();
    }
    /// The windows that want round corners, front to back, with their visible place.
    fn wanted(&mut self) -> Vec<(isize, RECT, i32)> {
        let (round, space) = (ON.load(Relaxed), SPACED.load(Relaxed));
        let clear = CLEAR.load(Relaxed);
        if !round && !space && !clear {
            return vec![];
        }
        let mut out = vec![];
        for h in wins::standing() {
            if out.len() == MOST {
                break;
            }
            let w = hwnd(h);
            let whole = fills(w);
            if !whole && !(clear && spans(w)) || wins::fullscreen(h).is_some() {
                continue;
            }
            let Some(mut r) = seen(w) else { continue };
            let monitor = unsafe { MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST).0 as isize };
            let Some((scale, screen)) = self.screens.iter().find(|s| s.m.id == monitor).map(|s| (s.m.scale, RECT { left: s.m.x, top: s.m.y, right: s.m.x + s.m.w, bottom: s.m.y + s.m.h })) else { continue };
            if let Some((left, top, right, bottom)) = crate::taskbar::work_area(monitor) {
                if clear && (!whole || unsafe { IsZoomed(w) }.as_bool()) {
                    if let Some(to) = below_bar(r, screen, RECT { left, top, right, bottom }, (FRAME * scale).ceil() as i32) {
                        r = self.clear(h, r, to);
                    }
                }
                if !whole {
                    continue;
                }
                if unsafe { IsZoomed(w).as_bool() } {
                    // It may hang over the edges.
                    r = RECT { left: r.left.max(left), top: r.top.max(top), right: r.right.min(right), bottom: r.bottom.min(bottom) };
                } else if space {
                    r = self.space(h, r, RECT { left, top, right, bottom }, (SPACE * scale).round() as i32);
                }
            }
            let size = (RADIUS * scale).round() as i32;
            if round && r.right - r.left > size * 4 && r.bottom - r.top > size * 4 {
                out.push((h, r, size));
            }
        }
        out
    }
    /// Bring the corners in line with the windows. Returns when to look again.
    fn sync(&mut self) -> Option<Duration> {
        self.later = None;
        let want = self.wanted();
        self.told.retain(|t| fills(hwnd(t.0)));
        self.under.retain(|u| wins::exists(u.0));
        self.list.retain(|r| want.iter().any(|w| w.0 == r.window && w.2 == r.size));
        let now = Instant::now();
        let mut next = self.later;
        let first = wins::standing().first().copied();
        for (h, rect, size) in want {
            let k = match self.list.iter().position(|r| r.window == h) {
                Some(k) => k,
                None => {
                    let Some(r) = Round::new(h, rect, size) else { continue };
                    self.list.push(r);
                    self.list.len() - 1
                }
            };
            let r = &mut self.list[k];
            // The corners are there at once, before the window has glided to its place, so it is never seen without.
            let moved = std::mem::replace(&mut r.rect, rect) != rect;
            let maximised = unsafe { IsZoomed(hwnd(h)) }.as_bool();
            if moved && self.told.iter().any(|t| t.0 == h && t.3 == 0) {
                // Off to another side.
                r.hide();
                r.ready = now + UNDERWAY;
            }
            if now < r.ready {
                next = Some(next.map_or(r.ready - now, |n| n.min(r.ready - now)));
                continue;
            }
            // The line may change its colour with the focus.
            let front = wins::foreground() == h;
            let mut fresh = !r.shown || moved;
            if maximised {
                // It has none.
                fresh |= r.line.take().is_some();
                r.look = None;
            } else if fresh || r.front != front {
                if !r.shown {
                    r.line = self.line;
                }
                (r.look, r.looks) = (Some(now + if fresh { GLIDE } else { FOCUS }), 0);
            }
            r.front = front;
            // Windows may be offering others for the rest of the screen, and has the focus then.
            if !r.shown && first == Some(h) {
                r.over = Some(r.ready + ARRIVAL);
            }
            if let Some(t) = r.look {
                if now < t {
                    next = Some(next.map_or(t - now, |n| n.min(t - now)));
                } else if let Some(line) = look_at(h, rect, size) {
                    fresh |= std::mem::replace(&mut r.line, line) != line;
                    r.look = None;
                    self.line = line.or(self.line);
                } else {
                    // Something covers it. That changes with the order of the windows, which brings us back here.
                    r.look = Some(now + covered(r.looks));
                    r.looks += 1;
                }
            }
            if fresh {
                let (x, y) = ((rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2);
                let on = |s: &&Screen| x >= s.m.x && x < s.m.x + s.m.w && y >= s.m.y && y < s.m.y + s.m.h;
                let Some(s) = self.screens.iter().find(on) else { continue };
                if r.paint(s).is_err() {
                    continue;
                }
            }
            if let Some(t) = r.over {
                if now < t {
                    // Again and again: Windows brings the window to the front on its way.
                    r.go_over(true);
                    r.shown = true;
                    let wait = (t - now).min(SETTLE);
                    next = Some(next.map_or(wait, |n| n.min(wait)));
                    continue;
                }
                r.go_over(false);
                r.over = None;
            }
            if r.raise() {
                next = Some(next.map_or(SETTLE, |n| n.min(SETTLE)));
            }
        }
        next
    }
}

thread_local! {
    static CORNERS: RefCell<Corners> = RefCell::default();
    static ASKED: Cell<bool> = const { Cell::new(false) };
    static FOLLOWED: RefCell<Vec<(u32, HWINEVENTHOOK)>> = const { RefCell::new(vec![]) };
}
/// The threads of the windows whose place matters: the one in front, which may fill the screen next, and all that do.
fn threads(of: impl Iterator<Item = isize>) -> Vec<u32> {
    let mut all: Vec<u32> = of.map(|h| unsafe { GetWindowThreadProcessId(hwnd(h), None) }).filter(|t| *t != 0).collect();
    all.sort_unstable();
    all.dedup();
    all
}

fn run() {
    unsafe extern "system" fn hook(_: HWINEVENTHOOK, ev: u32, h: HWND, obj: i32, child: i32, _: u32, _: u32) {
        // The order of the windows is reported by the desktop, everything else by the window.
        if ev != EVENT_OBJECT_REORDER && (obj != OBJID_WINDOW.0 || child != 0) || h.is_invalid() || ASKED.get() {
            return;
        }
        unsafe {
            let concerns = match ev {
                EVENT_OBJECT_REORDER => h == GetDesktopWindow(),
                // Gone already, so there is nothing to ask about it.
                EVENT_OBJECT_DESTROY | EVENT_OBJECT_HIDE => CORNERS.with(|c| c.try_borrow().is_ok_and(|c| c.list.iter().any(|r| r.window == id(h)))),
                EVENT_OBJECT_LOCATIONCHANGE => CORNERS.with(|c| c.try_borrow().is_ok_and(|c| c.list.iter().any(|r| r.window == id(h)))) || GetAncestor(h, GA_ROOT) == h && (fills(h) || CLEAR.load(Relaxed) && spans(h)),
                _ => GetAncestor(h, GA_ROOT) == h,
            };
            if concerns {
                ASKED.set(true);
                let _ = PostThreadMessageW(GetCurrentThreadId(), AGAIN, WPARAM(0), LPARAM(0));
            }
        }
    }
    unsafe {
        let mut m = MSG::default();
        // Now there is a queue for messages to go to.
        let _ = PeekMessageW(&mut m, None, 0, 0, PM_NOREMOVE);
        THREAD.store(GetCurrentThreadId(), Relaxed);
        for (a, b) in [
            (EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND),
            (EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND),
            (EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND),
            (EVENT_OBJECT_DESTROY, EVENT_OBJECT_REORDER),
            (EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED),
        ] {
            SetWinEventHook(a, b, None, Some(hook), 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        }
        // Places are reported for everything that moves, the pointer included, so listen to those threads only.
        let follow = |want: Vec<u32>| {
            FOLLOWED.with_borrow_mut(|all| {
                all.retain(|(t, h)| {
                    let keep = want.contains(t);
                    if !keep {
                        let _ = UnhookWinEvent(*h);
                    }
                    keep
                });
                for t in want {
                    if !all.iter().any(|a| a.0 == t) {
                        let e = EVENT_OBJECT_LOCATIONCHANGE;
                        let h = SetWinEventHook(e, e, None, Some(hook), 0, t, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
                        if !h.is_invalid() {
                            all.push((t, h));
                        }
                    }
                }
            })
        };
        let mut timer = 0;
        let mut look = |load: bool| {
            ASKED.set(false);
            // First, so that nothing is missed in between.
            let front = wins::foreground();
            follow(CORNERS.with_borrow(|c| threads(c.list.iter().map(|r| r.window).chain(c.told.iter().map(|t| t.0)).chain(c.under.iter().map(|u| u.0)).chain([front]))));
            let next = CORNERS.with_borrow_mut(|c| {
                if load {
                    c.load();
                }
                c.sync()
            });
            follow(CORNERS.with_borrow(|c| threads(c.list.iter().map(|r| r.window).chain(c.told.iter().map(|t| t.0)).chain(c.under.iter().map(|u| u.0)).chain([front]))));
            if timer != 0 {
                let _ = KillTimer(None, timer);
                timer = 0;
            }
            if let Some(d) = next {
                timer = SetTimer(None, 0, d.as_millis() as u32 + 1, None);
            }
        };
        look(true);
        while GetMessageW(&mut m, None, 0, 0).as_bool() {
            match m.message {
                AGAIN | WM_TIMER if m.hwnd.is_invalid() => look(false),
                PICTURE => look(true),
                _ => {
                    DispatchMessageW(&m);
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn a_covered_line_is_looked_at_less_and_less() {
        assert_eq!((covered(0), covered(1)), (COVERED, COVERED * 2));
        assert_eq!((covered(6), covered(u32::MAX)), (Duration::from_secs(32), Duration::from_secs(32)));
    }
    #[test]
    fn each_thread_is_followed_once() {
        unsafe {
            let w = || CreateWindowExW(WINDOW_EX_STYLE(0), w!("STATIC"), None, WS_POPUP, 0, 0, 1, 1, None, None, None, None).unwrap();
            let (a, b) = (w(), w());
            assert_eq!(threads([id(a), id(b), 0].into_iter()), [GetCurrentThreadId()]);
            let _ = (DestroyWindow(a), DestroyWindow(b));
        }
    }
    #[test]
    fn a_corner_is_covered_outside_the_round_part_only() {
        for r in [10, 15, 20] {
            let outside = |x, y| parts(x, y, r, None)[0];
            assert_eq!((outside(0, 0), outside(r - 1, r - 1)), (1.0, 0.0));
            assert!((0..r).all(|x| outside(x, 3) == outside(3, x)), "the same both ways");
            assert!((1..r).all(|x| outside(x, 0) <= outside(x - 1, 0)));
        }
    }
    #[test]
    fn the_line_goes_on_around_the_corner() {
        let line = Some(Line { colour: [117; 3], wide: 1, all: 2 });
        let r = 15;
        // Where the corner ends it meets the line of the window, on both sides.
        assert!(parts(r - 1, 0, r, line)[1] > 0.9 && parts(0, r - 1, r, line)[1] > 0.9);
        assert!(parts(r - 1, 1, r, line)[2] > 0.9 && parts(r - 1, 2, r, line) == [0.0; 3]);
        for x in 0..r {
            let sum: f32 = (0..r).map(|y| parts(x, y, r, line)[1]).sum();
            assert!(sum > 0.7, "no gap at {x}");
        }
    }
    #[test]
    fn a_line_is_told_from_the_window() {
        let (grey, dim, red) = ([117; 3], [40; 3], [60, 60, 230]);
        let line = Line { colour: grey, wide: 1, all: 2 };
        assert_eq!(line_of(&vec![vec![grey, dim, red]; 8]), Some(Some(line)));
        assert_eq!(line_of(&vec![vec![grey, grey, red]; 8]), Some(Some(Line { wide: 2, ..line })));
        assert_eq!(line_of(&vec![vec![red, red, red]; 8]), Some(None), "a window without one");
        let mut some = vec![vec![grey, dim, red]; 6];
        some.extend([vec![red, red, red], vec![dim, dim, dim]]);
        assert_eq!(line_of(&some), Some(Some(line)), "a part of it is covered");
        assert_eq!(line_of(&[[10; 3], [60; 3], [110; 3], [160; 3]].map(|c| vec![c, c, c])), None);
    }
    #[test]
    fn windows_at_the_sides_get_the_same_space_everywhere() {
        let r = |left, top, right, bottom| RECT { left, top, right, bottom };
        let work = r(0, 37, 3840, 2160);
        let (left, right) = (spaced(r(0, 37, 1920, 2160), work, 8).unwrap(), spaced(r(1920, 37, 3840, 2160), work, 8).unwrap());
        assert_eq!((left, right), (r(16, 53, 1912, 2144), r(1928, 53, 3824, 2144)));
        assert_eq!(right.left - left.right, left.left - work.left, "as much between them as around them");
        assert_eq!(spaced(r(1920, 1098, 3840, 2160), work, 8), Some(r(1928, 1106, 3824, 2144)));
        assert_eq!(spaced(left, work, 8), None, "only once");
        assert_eq!(spaced(r(16, 53, 2300, 2144), work, 8), None, "made wider by hand");
    }
    #[test]
    fn nothing_maximised_stays_below_the_bar() {
        let r = |left, top, right, bottom| RECT { left, top, right, bottom };
        let (screen, work) = (r(0, 0, 1920, 1080), r(0, 23, 1920, 1014));
        assert_eq!(below_bar(r(0, 0, 1920, 1014), screen, work, 8), Some(work));
        assert_eq!(below_bar(r(0, 0, 1920, 991), screen, work, 8), Some(work));
        assert_eq!(below_bar(r(-8, -8, 1928, 1022), screen, work, 8), Some(r(-8, 15, 1928, 1022)));
        assert_eq!(below_bar(work, screen, work, 8), None);
        assert_eq!(below_bar(r(-8, 15, 1928, 1022), screen, work, 8), None, "its edges hang over");
        assert_eq!(below_bar(r(0, 0, 1920, 1014), screen, screen, 8), None, "there is no bar");
        assert!(is_spanning(r(0, 0, 1920, 1014), screen));
        assert!(!is_spanning(screen, screen), "a video");
        assert!(!is_spanning(r(0, 0, 1920, 400), screen) && !is_spanning(r(0, 5, 1920, 1014), screen) && !is_spanning(r(0, 0, 960, 1014), screen));
    }
    #[test]
    fn corners_are_inside_their_window() {
        let r = RECT { left: 100, top: 50, right: 900, bottom: 650 };
        assert_eq!([0, 1, 2, 3].map(|n| place(r, n, 15)), [(100, 50), (885, 50), (100, 635), (885, 635)]);
    }
    #[test]
    fn the_picture_is_read_between_its_pixels() {
        let p = Pixels { w: 2, h: 1, bgra: vec![0, 0, 0, 255, 200, 100, 40, 255] };
        assert_eq!(colour(&p, 0.0, 0.0), [0.0; 3]);
        assert_eq!(colour(&p, 100.0, 9.0), [200.0, 100.0, 40.0]);
        assert_eq!(colour(&p, 4.0, 2.0), [100.0, 50.0, 20.0]);
    }
}
