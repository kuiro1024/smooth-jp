//! What the hand does with the mouse while the pointer cannot go any further, and clicks anywhere on the desktop.
//! Windows is only asked for either while it is needed; otherwise this costs nothing.
use crate::Post;
use std::cell::RefCell;
use std::sync::atomic::{AtomicI32, AtomicU32, AtomicU8, Ordering::*};
use windows::core::w;
use windows::Win32::Foundation::*;
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::System::Threading::GetCurrentThreadId;
use windows::Win32::UI::Input::*;
use windows::Win32::UI::WindowsAndMessaging::*;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Hand {
    /// It moved; how far is waiting in `taken`.
    Moved,
    /// By something that knows only places on the screen, such as a pen or some remote desktops.
    Placed,
    /// A button went down.
    Pressed,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum Watch {
    Nothing,
    Moves,
    Presses,
}

const SET: u32 = WM_APP + 1;
static THREAD: AtomicU32 = AtomicU32::new(0);
static WATCH: AtomicU8 = AtomicU8::new(Watch::Nothing as u8);
/// How far down it has moved since somebody asked.
static DOWN: AtomicI32 = AtomicI32::new(0);
thread_local!(static POST: RefCell<Option<Post<Hand>>> = const { RefCell::new(None) });

/// How far down the hand has moved since the last time, in steps of the mouse.
pub fn taken() -> i32 {
    DOWN.swap(0, Relaxed)
}
/// How many pixels the pointer goes for a step of the mouse, not counting that it goes further when moved fast.
pub fn pace() -> f32 {
    let mut n = 10i32;
    unsafe {
        let _ = SystemParametersInfoW(SPI_GETMOUSESPEED, 0, Some(&mut n as *mut _ as _), Default::default());
    }
    pixels(n)
}
/// The slider in the settings of Windows goes from 1 to 20.
fn pixels(n: i32) -> f32 {
    match n {
        ..=1 => 1.0 / 32.0,
        2 => 1.0 / 16.0,
        3..=10 => (n - 2) as f32 / 8.0,
        _ => 1.0 + (n.min(20) - 10) as f32 / 4.0,
    }
}

/// What one report of a mouse comes to. The buttons are the odd ones of the first ten bits.
fn sort(watch: u8, flags: u16, buttons: u16, dy: i32) -> Option<(Hand, i32)> {
    const PRESSES: u16 = 0x0001 | 0x0004 | 0x0010 | 0x0040 | 0x0100;
    if watch == Watch::Presses as u8 {
        (buttons & PRESSES != 0).then_some((Hand::Pressed, 0))
    } else if watch == Watch::Moves as u8 {
        if flags & 1 != 0 {
            Some((Hand::Placed, 0))
        } else {
            (dy != 0).then_some((Hand::Moved, dy))
        }
    } else {
        None
    }
}

unsafe extern "system" fn proc(h: HWND, m: u32, w: WPARAM, l: LPARAM) -> LRESULT {
    unsafe {
        if m == WM_INPUT {
            let mut r = RAWINPUT::default();
            let mut n = size_of::<RAWINPUT>() as u32;
            let got = GetRawInputData(HRAWINPUT(l.0 as _), RID_INPUT, Some(&mut r as *mut _ as _), &mut n, size_of::<RAWINPUTHEADER>() as u32);
            if got != u32::MAX && r.header.dwType == RIM_TYPEMOUSE.0 {
                let mouse = r.data.mouse;
                if let Some((what, dy)) = sort(WATCH.load(Relaxed), mouse.usFlags.0, mouse.Anonymous.Anonymous.usButtonFlags, mouse.lLastY) {
                    // Nobody has taken the last ones yet, so they know already.
                    let known = what == Hand::Moved && DOWN.fetch_add(dy, Relaxed) != 0;
                    if !known {
                        POST.with_borrow(|p| {
                            if let Some(p) = p {
                                p(what)
                            }
                        });
                    }
                }
            }
        }
        DefWindowProcW(h, m, w, l)
    }
}

/// Listen for this from now on.
pub fn watch(what: Watch) {
    if WATCH.swap(what as u8, Relaxed) == what as u8 {
        return;
    }
    DOWN.store(0, Relaxed);
    unsafe {
        let _ = PostThreadMessageW(THREAD.load(Relaxed), SET, WPARAM(0), LPARAM(0));
    }
}

/// Everything is reported to `post`, once `watch` asks for it.
pub fn start(post: Post<Hand>) {
    crate::util::thread("push", move || unsafe {
        POST.set(Some(post));
        let Ok(hi) = GetModuleHandleW(None) else { return };
        let class = WNDCLASSW { lpfnWndProc: Some(proc), hInstance: hi.into(), lpszClassName: w!("SmoothHand"), ..Default::default() };
        RegisterClassW(&class);
        let Ok(h) = CreateWindowExW(Default::default(), class.lpszClassName, w!(""), Default::default(), 0, 0, 0, 0, Some(HWND_MESSAGE), None, Some(hi.into()), None) else { return };
        THREAD.store(GetCurrentThreadId(), Relaxed);
        let mut on = false;
        let mut set = || {
            let want = WATCH.load(Relaxed) != Watch::Nothing as u8;
            if std::mem::replace(&mut on, want) != want {
                // A mouse, on the page of things on a desk.
                let d = RAWINPUTDEVICE { usUsagePage: 1, usUsage: 2, dwFlags: if want { RIDEV_INPUTSINK } else { RIDEV_REMOVE }, hwndTarget: if want { h } else { HWND::default() } };
                let _ = RegisterRawInputDevices(&[d], size_of::<RAWINPUTDEVICE>() as u32);
            }
        };
        set();
        let mut m = MSG::default();
        while GetMessageW(&mut m, None, 0, 0).as_bool() {
            if m.message == SET {
                set();
            } else {
                DispatchMessageW(&m);
            }
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_what_was_asked_for_is_reported() {
        let (moves, presses) = (Watch::Moves as u8, Watch::Presses as u8);
        assert_eq!(sort(moves, 0, 0, 7), Some((Hand::Moved, 7)));
        assert_eq!(sort(moves, 0, 1, 0), None, "a click is no push");
        assert_eq!(sort(moves, 1, 0, 40000), Some((Hand::Placed, 0)), "a place is no distance");
        assert_eq!(sort(presses, 0, 0, 7), None);
        for (down, up) in [(1, 2), (4, 8), (16, 32), (64, 128)] {
            assert_eq!(sort(presses, 0, down, 0), Some((Hand::Pressed, 0)));
            assert_eq!(sort(presses, 0, up, 0), None, "letting go is not");
        }
        assert_eq!(sort(Watch::Nothing as u8, 0, 1, 7), None);
    }
    #[test]
    fn the_pace_is_that_of_the_pointer() {
        assert_eq!((pixels(1), pixels(6), pixels(10), pixels(20)), (1.0 / 32.0, 0.5, 1.0, 3.5));
    }
}
