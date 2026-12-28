//! The buttons of a notification. Only Windows can tell a program that one was pressed, so the same button is
//! pressed in the banner of Windows, which is there for a few seconds even when nobody sees it.
use crate::notify::Note;
use crate::util::{hwnd, process_path};
use smooth_core::toast::Does;
use std::sync::Mutex;
use std::time::{Duration, Instant};
use windows::core::*;
use windows::Win32::Foundation::HWND;
use windows::Win32::System::Com::{CoCreateInstance, CLSCTX_INPROC_SERVER};
use windows::Win32::UI::Accessibility::*;
use windows::Win32::UI::Shell::*;
use windows::Win32::UI::WindowsAndMessaging::*;

/// Banners come one after the other, so this one may still wait for its turn.
const PATIENCE: Duration = Duration::from_secs(8);
/// While it comes in, a banner lets a press go by. One that has been heard is gone well before this.
const HEARD: Duration = Duration::from_millis(1000);
const PRESSES: u32 = 4;
/// So long after the last banner there will be no other: Windows leaves them out over a video, for one.
const NOTHING: Duration = Duration::from_millis(1200);
/// Nobody writes longer than this.
const WRITING: Duration = Duration::from_secs(600);
static SHOWN: Mutex<Option<Instant>> = Mutex::new(None);

/// Whether the banner has just been brought up on purpose, to write in it.
pub(crate) fn wanted() -> bool {
    SHOWN.lock().is_ok_and(|s| s.is_some_and(|t| t.elapsed() < Duration::from_secs(2)))
}

/// Whether Windows leaves the banners out now, as it does over a video, a game or a presentation. Then there is nothing to
/// press the buttons in.
pub fn left_out() -> bool {
    unsafe { SHQueryUserNotificationState() }.is_ok_and(|s| matches!(s, QUNS_BUSY | QUNS_RUNNING_D3D_FULL_SCREEN | QUNS_PRESENTATION_MODE))
}

/// Do what a button does, or bring up the banner with its field. Takes its time. `false` when the banner is gone.
pub fn press(n: &Note, button: usize) -> bool {
    let front = || unsafe { GetForegroundWindow() };
    let before = front();
    let done = press_it(n, button);
    if done {
        // The banner has the keyboard for a moment, or until the answer is written, and leaves it to nobody. A program that
        // has come to the front keeps it.
        let start = Instant::now();
        let ours = unsafe { windows_of_banners() };
        while ours.contains(&(front().0 as isize)) && start.elapsed() < WRITING {
            std::thread::sleep(Duration::from_millis(100));
        }
        std::thread::sleep(Duration::from_millis(200));
        if (front().is_invalid() || is_nobody(front())) && unsafe { IsWindow(Some(before)) }.as_bool() {
            crate::util::foreground(before);
        }
    }
    done
}
/// What Windows puts in front when nothing is.
fn is_nobody(h: HWND) -> bool {
    let mut b = [0u16; 64];
    let n = unsafe { GetClassNameW(h, &mut b) } as usize;
    String::from_utf16_lossy(&b[..n]) == "ApplicationManager_DesktopShellWindow"
}
fn press_it(n: &Note, button: usize) -> bool {
    let Some(b) = n.buttons.get(button) else { return false };
    let start = Instant::now();
    let mut busy = start;
    let mut pressed = 0;
    unsafe {
        let Ok(ui) = CoCreateInstance::<_, IUIAutomation>(&CUIAutomation, None, CLSCTX_INPROC_SERVER) else { return false };
        while start.elapsed() < PATIENCE && busy.elapsed() < NOTHING {
            let mut again = false;
            for h in windows_of_banners() {
                let t = match find(&ui, h, n) {
                    Ok((Some(t), _)) => t,
                    Ok((None, others)) => {
                        if others {
                            busy = Instant::now();
                        }
                        continue;
                    }
                    Err(_) => continue,
                };
                match b.does {
                    Does::Reply => return write(&ui, h, &t),
                    Does::Press(i) if pressed < PRESSES => match invoke(&ui, &t, i, n, &b.label) {
                        Ok(true) => pressed += 1,
                        // On its way out.
                        Err(_) if pressed > 0 => return true,
                        _ => return false,
                    },
                    _ => return false,
                }
                std::thread::sleep(HEARD);
                (again, busy) = (true, Instant::now());
            }
            if pressed > 0 && !again {
                return true;
            }
            std::thread::sleep(Duration::from_millis(150));
        }
    }
    // Banners that go on and on: it was pressed all the same.
    pressed > 0
}

unsafe fn windows_of_banners() -> Vec<isize> {
    let (mut out, mut last) = (vec![], HWND::default());
    unsafe {
        while let Ok(h) = FindWindowExW(None, Some(last), w!("Windows.UI.Core.CoreWindow"), None) {
            last = h;
            let mut pid = 0;
            GetWindowThreadProcessId(h, Some(&mut pid));
            if process_path(pid).is_some_and(|p| p.to_lowercase().ends_with("\\shellexperiencehost.exe")) {
                out.push(h.0 as isize);
            }
        }
    }
    out
}
unsafe fn all(ui: &IUIAutomation, of: &IUIAutomationElement, kind: UIA_CONTROLTYPE_ID) -> Result<Vec<IUIAutomationElement>> {
    unsafe {
        let v = of.FindAll(TreeScope_Descendants, &ui.CreatePropertyCondition(UIA_ControlTypePropertyId, &kind.0.into())?)?;
        (0..v.Length()?).map(|i| v.GetElement(i)).collect()
    }
}
/// The one that is meant, and whether there is any.
unsafe fn find(ui: &IUIAutomation, h: isize, n: &Note) -> Result<(Option<IUIAutomationElement>, bool)> {
    let mut any = false;
    unsafe {
        for t in all(ui, &ui.ElementFromHandle(hwnd(h))?, UIA_WindowControlTypeId)? {
            any = true;
            let mut words = t.CurrentName()?.to_string();
            for x in all(ui, &t, UIA_TextControlTypeId)? {
                words.push_str(&x.CurrentName()?.to_string());
            }
            if says(&words, n) {
                return Ok((Some(t), true));
            }
        }
    }
    Ok((None, any))
}
/// Whether these are the words of that notification: a button must not be pressed in another one.
fn says(words: &str, n: &Note) -> bool {
    let bare = |s: &str| s.chars().filter(|c| !c.is_whitespace()).collect::<String>();
    let words = bare(words);
    // Very long ones may be cut off.
    let has = |s: &str| words.contains(&bare(s).chars().take(80).collect::<String>());
    !n.title.is_empty() && has(&n.title) && n.body.lines().next().is_none_or(has)
}
unsafe fn invoke(ui: &IUIAutomation, t: &IUIAutomationElement, i: usize, n: &Note, label: &str) -> Result<bool> {
    unsafe {
        let mut v = vec![];
        for b in all(ui, t, UIA_ButtonControlTypeId)? {
            if b.CurrentAutomationId()? == "VerbButton" {
                v.push(b);
            }
        }
        let own = n.buttons.iter().filter(|b| b.does != Does::Reply).count();
        let Some(b) = v.get(i).filter(|_| v.len() == own) else { return Ok(false) };
        if !label.is_empty() && b.CurrentName()?.to_string().trim() != label {
            return Ok(false);
        }
        let p: IUIAutomationInvokePattern = b.GetCurrentPatternAs(UIA_InvokePatternId)?;
        // The banner may be gone before it answers, but then it was pressed.
        let _ = p.Invoke();
        Ok(true)
    }
}
/// It has the keyboard to itself and stays for as long as somebody writes.
unsafe fn write(ui: &IUIAutomation, h: isize, t: &IUIAutomationElement) -> bool {
    unsafe {
        if let Ok(mut s) = SHOWN.lock() {
            *s = Some(Instant::now());
        }
        let _ = ShowWindowAsync(hwnd(h), SW_SHOWNA);
        let Some(e) = all(ui, t, UIA_EditControlTypeId).ok().and_then(|v| v.into_iter().next()) else { return true };
        let _ = e.SetFocus();
        if GetForegroundWindow() != hwnd(h) {
            // Writing in it brings the keyboard there too.
            if let Ok(p) = e.GetCurrentPatternAs::<IUIAutomationValuePattern>(UIA_ValuePatternId) {
                let _ = p.SetValue(&BSTR::from(" "));
                let _ = p.SetValue(&BSTR::new());
            }
        }
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn knows_its_banner() {
        let n = |title: &str, body: &str| Note { id: 1, app: String::new(), aumid: String::new(), title: title.into(), body: body.into(), at: 0, face: None, link: None, buttons: vec![], stays: false };
        let words = "Mail, Ola, See you  at 5 からの新しい通知があります。";
        assert!(says(words, &n("Ola", "See you at 5\nexample.com")) && says(words, &n("Ola", "")));
        assert!(!says(words, &n("Ola", "See you at 6")) && !says(words, &n("Jan", "See you at 5")) && !says(words, &n("", "")));
    }
}
