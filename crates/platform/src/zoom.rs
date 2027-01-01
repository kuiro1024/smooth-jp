//! The screen below the pointer made larger around it: Win and the wheel, or Win and the middle button to go back.
//!
//! A pane over that screen does it, drawn by the helper of our glass inside the compositor, so what is on the screen stays live. The mouse is listened to only while Win is down, by a thread that does nothing else, so it is never held up.
use crate::keys;
use crate::refract::{self, Pane};
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, Ordering::*};
use std::time::{Duration, Instant};
use windows::core::BOOL;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Gdi::{GetMonitorInfoW, HMONITOR, MONITORINFO};
use windows::Win32::System::Threading::GetCurrentThreadId;
use windows::Win32::UI::WindowsAndMessaging::*;

#[link(name = "magnification", kind = "raw-dylib")]
unsafe extern "system" {
    fn MagInitialize() -> BOOL;
    fn MagUninitialize() -> BOOL;
    fn MagSetFullscreenTransform(level: f32, x: i32, y: i32) -> BOOL;
}

static ON: AtomicBool = AtomicBool::new(false);
/// The helper may do it, for one screen at a time. Otherwise Windows does it.
static GLASS: AtomicBool = AtomicBool::new(false);
static HELD: AtomicBool = AtomicBool::new(false);
/// What the wheel has turned since somebody looked; a notch is 120.
static TURNED: AtomicI32 = AtomicI32::new(0);
static BACK: AtomicBool = AtomicBool::new(false);
/// The press of the middle button was ours, so its release is, too.
static MIDDLE: AtomicBool = AtomicBool::new(false);
static LISTENER: AtomicU32 = AtomicU32::new(0);
static MOVER: AtomicU32 = AtomicU32::new(0);
/// It is larger than usual right now.
static LARGER: AtomicBool = AtomicBool::new(false);

const LOOK: u32 = WM_APP + 1;
const MOST: f32 = 12.0;
/// Four notches double it.
const NOTCH: f32 = 0.25;

fn tell(thread: &AtomicU32) {
    let t = thread.load(Acquire);
    if t != 0 {
        unsafe {
            let _ = PostThreadMessageW(t, LOOK, WPARAM(0), LPARAM(0));
        }
    }
}

/// The size wanted after the wheel has turned this far. Close to the usual one means exactly that.
fn turned(want: f32, by: i32) -> f32 {
    let to = (want * (by as f32 / 120.0 * NOTCH).exp2()).clamp(1.0, MOST);
    if to < 1.02 { 1.0 } else { to }
}
/// The corner of what is shown, such that what lies below the pointer stays there. All of the desktop can be reached that way.
fn corner(pointer: (f32, f32), size: f32) -> (i32, i32) {
    let part = 1.0 - 1.0 / size;
    ((pointer.0 * part).round() as i32, (pointer.1 * part).round() as i32)
}
/// How much of the way is gone after `dt`, for something that has gone two thirds of it after `slow`.
fn eased(dt: f32, slow: f32) -> f32 {
    1.0 - (-dt / slow).exp()
}

unsafe extern "system" fn mouse(code: i32, w: WPARAM, l: LPARAM) -> LRESULT {
    unsafe {
        if code == HC_ACTION as i32 {
            let ours = HELD.load(Relaxed) && ON.load(Relaxed);
            match w.0 as u32 {
                WM_MOUSEWHEEL if ours && keys::win_held() => {
                    let by = ((*(l.0 as *const MSLLHOOKSTRUCT)).mouseData >> 16) as i16;
                    TURNED.fetch_add(by as i32, Relaxed);
                    keys::used();
                    tell(&MOVER);
                    return LRESULT(1);
                }
                WM_MBUTTONDOWN if ours && keys::win_held() => {
                    MIDDLE.store(true, Relaxed);
                    BACK.store(true, Relaxed);
                    keys::used();
                    tell(&MOVER);
                    return LRESULT(1);
                }
                WM_MBUTTONUP if MIDDLE.swap(false, Relaxed) => {
                    tell(&LISTENER);
                    return LRESULT(1);
                }
                _ => {}
            }
        }
        CallNextHookEx(None, code, w, l)
    }
}
/// Has the hook only while Win is down.
fn listen(ready: std::sync::mpsc::Sender<()>) {
    unsafe {
        let mut m = MSG::default();
        let _ = PeekMessageW(&mut m, None, 0, 0, PM_NOREMOVE);
        LISTENER.store(GetCurrentThreadId(), Release);
        let _ = ready.send(());
        let mut hook: Option<HHOOK> = None;
        while GetMessageW(&mut m, None, 0, 0).as_bool() {
            let want = ON.load(Relaxed) && HELD.load(Relaxed) || MIDDLE.load(Relaxed);
            if want && hook.is_none() {
                hook = SetWindowsHookExW(WH_MOUSE_LL, Some(mouse), None, 0).ok();
            } else if !want {
                if let Some(h) = hook.take() {
                    let _ = UnhookWindowsHookEx(h);
                }
            }
        }
    }
}

/// Changes the size, frame by frame, and lets what is shown follow the pointer.
fn carry(ready: std::sync::mpsc::Sender<()>) {
    unsafe {
        let mut m = MSG::default();
        let _ = PeekMessageW(&mut m, None, 0, 0, PM_NOREMOVE);
        MOVER.store(GetCurrentThreadId(), Release);
        let _ = ready.send(());
        let mut begun = false;
        while GetMessageW(&mut m, None, 0, 0).as_bool() {
            if TURNED.load(Relaxed) <= 0 || !ON.load(Relaxed) {
                // There is nothing to go back from.
                TURNED.store(0, Relaxed);
                BACK.store(false, Relaxed);
                continue;
            }
            LARGER.store(true, Relaxed);
            if GLASS.load(Relaxed) && refract::ready() && see_through() {
                by_glass();
            } else {
                begun = begun || MagInitialize().as_bool();
                if begun {
                    by_windows();
                    let _ = MagSetFullscreenTransform(1.0, 0, 0);
                }
            }
            LARGER.store(false, Relaxed);
            TURNED.store(0, Relaxed);
        }
        if begun {
            let _ = MagUninitialize();
        }
    }
}
fn pointer() -> Option<(f32, f32)> {
    let mut p = POINT::default();
    unsafe { GetCursorPos(&mut p) }.ok().map(|_| (p.x as f32, p.y as f32))
}
/// The size on its way to the wanted one. It gets there, and does not just come closer.
fn nearer(size: f32, want: f32, dt: f32) -> f32 {
    let (from, to) = (size.ln(), want.ln());
    if (to - from).abs() < 0.002 { want } else { (from + (to - from) * eased(dt, 0.075)).exp() }
}
/// A little behind the pointer, which hides that it goes in whole pixels.
fn behind(at: (f32, f32), p: (f32, f32), dt: f32) -> (f32, f32) {
    let part = if (p.0 - at.0).abs() + (p.1 - at.1).abs() < 0.3 { 1.0 } else { eased(dt, 0.022) };
    (at.0 + (p.0 - at.0) * part, at.1 + (p.1 - at.1) * part)
}
/// The point of a screen that is nearest to the pointer, from its corner.
fn within(p: (f32, f32), on: refract::Place) -> (f32, f32) {
    ((p.0 - on.0 as f32).clamp(0.0, on.2 as f32 - 1.0), (p.1 - on.1 as f32).clamp(0.0, on.3 as f32 - 1.0))
}
/// False if the thread is to end.
fn pump() -> bool {
    unsafe {
        let mut m = MSG::default();
        while PeekMessageW(&mut m, None, 0, 0, PM_REMOVE).as_bool() {
            if m.message == WM_QUIT {
                return false;
            }
            DispatchMessageW(&m);
        }
    }
    true
}

/// A screen that is larger than usual, by a pane of glass over it.
struct Screen {
    id: isize,
    on: refract::Place,
    pane: Pane,
    size: f32,
    want: f32,
    at: (f32, f32),
    shown: Option<(f32, (f32, f32))>,
    raised: Instant,
}
/// From the first turn of the wheel until everything has its usual size again. Each screen by itself, and what it costs
/// does not depend on the size: the glass is as large as the screen and looks at a smaller part of it.
fn by_glass() {
    let mut screens: Vec<Screen> = vec![];
    let mut last = Instant::now();
    let (mut clear, mut checked) = (true, Instant::now());
    while pump() {
        let (by, back) = (TURNED.swap(0, Relaxed), BACK.swap(false, Relaxed));
        let Some(p) = pointer() else { return };
        if by != 0 || back {
            let id = crate::util::monitor_at(p.0 as i32, p.1 as i32);
            if by > 0 && !screens.iter().any(|s| s.id == id) {
                if let (Some(on), Ok(pane)) = (place(id), Pane::over()) {
                    screens.push(Screen { id, on, pane, size: 1.0, want: 1.0, at: within(p, on), shown: None, raised: Instant::now() });
                }
            }
            if let Some(s) = screens.iter_mut().find(|s| s.id == id) {
                s.want = if back { 1.0 } else { turned(s.want, by) };
            }
        }
        if checked.elapsed() > Duration::from_millis(500) {
            (clear, checked) = (see_through(), Instant::now());
        }
        let on = ON.load(Relaxed) && refract::ready();
        if !clear {
            // Gone at once: nothing larger can be seen in it any more.
            return;
        }
        let dt = last.elapsed().as_secs_f32().min(0.05);
        last = Instant::now();
        screens.retain_mut(|s| {
            if !on {
                s.want = 1.0;
            }
            s.size = nearer(s.size, s.want, dt);
            s.at = behind(s.at, within(p, s.on), dt);
            if s.size == 1.0 && s.want == 1.0 {
                return false;
            }
            if s.shown != Some((s.size, s.at)) {
                s.pane.magnify(s.on, s.at, s.size);
                s.shown = Some((s.size, s.at));
                s.raised = last;
            } else if s.raised.elapsed() > Duration::from_millis(100) {
                s.raised = last;
                match place(s.id) {
                    // Something may have come above it, or the screen may have changed.
                    Some(now) if now == s.on => s.pane.raise(),
                    Some(now) => (s.on, s.shown) = (now, None),
                    None => return false,
                }
            }
            true
        });
        if screens.is_empty() {
            return;
        }
        refract::frame();
    }
}
fn place(monitor: isize) -> Option<refract::Place> {
    let mut i = MONITORINFO { cbSize: size_of::<MONITORINFO>() as u32, ..Default::default() };
    unsafe { GetMonitorInfoW(HMONITOR(monitor as _), &mut i) }.as_bool().then_some((i.rcMonitor.left, i.rcMonitor.top, i.rcMonitor.right - i.rcMonitor.left, i.rcMonitor.bottom - i.rcMonitor.top))
}
/// The same without the helper: Windows itself does it, but only for all screens together.
fn by_windows() {
    let Some(mut at) = pointer() else { return };
    let (mut size, mut want) = (1.0f32, 1.0f32);
    let (mut last, mut shown) = (Instant::now(), None);
    while pump() {
        want = turned(want, TURNED.swap(0, Relaxed));
        if BACK.swap(false, Relaxed) || !ON.load(Relaxed) {
            want = 1.0;
        }
        let dt = last.elapsed().as_secs_f32().min(0.05);
        last = Instant::now();
        size = nearer(size, want, dt);
        if let Some(p) = pointer() {
            at = behind(at, p, dt);
        }
        if size == 1.0 && want == 1.0 {
            return;
        }
        let now = (size, corner(at, size));
        if shown != Some(now) {
            if !unsafe { MagSetFullscreenTransform(size, now.1.0, now.1.1) }.as_bool() {
                // Something else has it, such as the Magnifier of Windows.
                return;
            }
            shown = Some(now);
        }
        refract::frame();
    }
}

/// Without transparency in Windows, and while it saves energy, the helper draws no glass. A pane over the whole screen
/// would then only be in the way.
fn see_through() -> bool {
    use windows::Win32::System::Power::{GetSystemPowerStatus, SYSTEM_POWER_STATUS};
    let mut s = SYSTEM_POWER_STATUS::default();
    let saving = unsafe { GetSystemPowerStatus(&mut s) }.is_ok() && s.SystemStatusFlag == 1;
    !saving && crate::util::system_look().transparency
}

/// Win went down or up.
pub(crate) fn held(down: bool) {
    if HELD.swap(down, Relaxed) != down && LISTENER.load(Relaxed) != 0 {
        tell(&LISTENER);
    }
}
/// Whether to answer to the wheel at all, and whether glass is to do it.
pub fn set(on: bool, glass: bool) {
    GLASS.store(glass, Relaxed);
    if ON.swap(on, Relaxed) == on || !on && LISTENER.load(Relaxed) == 0 {
        return;
    }
    if on && LISTENER.load(Relaxed) == 0 {
        let (tx, rx) = std::sync::mpsc::channel();
        let too = tx.clone();
        crate::util::thread("wheel", move || listen(tx));
        crate::util::thread("zoom", move || carry(too));
        for _ in 0..2 {
            let _ = rx.recv_timeout(Duration::from_secs(2));
        }
    }
    tell(&LISTENER);
    tell(&MOVER);
}
/// For the end of the program: everything has its usual size again after this.
pub fn stop() {
    set(false, false);
    for _ in 0..100 {
        if !LARGER.load(Relaxed) {
            break;
        }
        std::thread::sleep(Duration::from_millis(10));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn four_notches_double_it_and_as_many_bring_it_back() {
        let mut z = 1.0;
        for _ in 0..4 {
            z = turned(z, 120);
        }
        assert!((z - 2.0).abs() < 1e-4);
        for _ in 0..4 {
            z = turned(z, -120);
        }
        assert_eq!(z, 1.0, "exactly, or it would never end");
        assert_eq!(turned(1.0, -120), 1.0);
        assert_eq!(turned(10.0, 1200), MOST);
        // A touchpad turns it bit by bit.
        assert!((0..48).fold(1.5, |z, _| turned(z, 10)) > 2.9);
    }
    #[test]
    fn what_is_below_the_pointer_stays_there() {
        for p in [(0.0, 0.0), (3839.0, 2159.0), (1200.0, 700.0), (4700.0, -1200.0)] {
            for z in [1.0, 1.3, 2.0, 7.5] {
                let (x, y) = corner(p, z);
                let seen = ((p.0 - x as f32) * z, (p.1 - y as f32) * z);
                assert!((seen.0 - p.0).abs() <= z * 0.51 && (seen.1 - p.1).abs() <= z * 0.51, "{p:?} at {z} is seen at {seen:?}");
            }
        }
        // Nothing beyond the edges of a screen comes into sight.
        let (x, y) = corner((3840.0, 2160.0), 4.0);
        assert_eq!((x + 3840 / 4, y + 2160 / 4), (3840, 2160));
    }
    #[test]
    fn a_screen_is_looked_at_only_where_it_is() {
        let on = (3840, -1257, 2160, 3840);
        assert_eq!(within((4000.0, 0.0), on), (160.0, 1257.0));
        assert_eq!(within((100.0, 9000.0), on), (0.0, 3839.0), "it waits at the edge while the pointer is elsewhere");
    }
    #[test]
    fn it_arrives() {
        let mut z = 1.0;
        let n = (0..1000).take_while(|_| { z = nearer(z, 3.0, 1.0 / 160.0); z != 3.0 }).count();
        assert!((20..160).contains(&n), "{n} frames");
        assert_eq!((0..1000).fold(3.0, |z, _| nearer(z, 1.0, 1.0 / 60.0)), 1.0);
    }
    #[test]
    fn it_eases_the_same_at_any_rate() {
        let go = |hz: usize| (0..hz / 10).fold(0.0f32, |v, _| v + (1.0 - v) * eased(1.0 / hz as f32, 0.075));
        assert!((go(60) - go(160)).abs() < 0.01);
    }
}
