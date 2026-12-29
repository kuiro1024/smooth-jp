//! The window buttons of a Mac on every window.
//!
//! Title bars of Windows itself get them from the helper in the compositor, as long as there is a window of our class.
//! The others get them from `native/dots.cpp`. That runs in a process of its own: it has a thread for every window, and
//! whatever happens to it, the shell goes on.
use smooth_platform::util;
use std::os::windows::process::CommandExt;
use std::process::{ChildStdin, Command, Stdio};
use std::sync::{Mutex, MutexGuard, PoisonError};
use std::time::Duration;
use windows::Win32::System::Threading::CREATE_NEW_PROCESS_GROUP;

/// After so many crashes in a row it stays away.
const ATTEMPTS: u32 = 3;

struct Side {
    wanted: bool,
    /// Somebody looks after the process already.
    watched: bool,
    /// The process runs until this is closed, which Windows does as well if we end in whatever way.
    line: Option<ChildStdin>,
}
static SIDE: Mutex<Side> = Mutex::new(Side { wanted: false, watched: false, line: None });
fn side() -> MutexGuard<'static, Side> {
    SIDE.lock().unwrap_or_else(PoisonError::into_inner)
}

pub fn set(on: bool) {
    let mut s = side();
    if s.wanted == on {
        return;
    }
    s.wanted = on;
    s.line = None;
    if on && !std::mem::replace(&mut s.watched, true) {
        util::thread("dots", watch);
    }
}
fn watch() {
    let mut failed = 0;
    loop {
        let child = {
            let mut s = side();
            let child = (s.wanted && failed < ATTEMPTS)
                .then(|| {
                    let exe = std::env::current_exe().ok()?;
                    let to = Command::new(exe).arg("--dots").stdin(Stdio::piped()).stdout(Stdio::null()).stderr(Stdio::null()).creation_flags(CREATE_NEW_PROCESS_GROUP.0).spawn();
                    to.ok()
                })
                .flatten();
            let Some(mut child) = child else {
                s.watched = false;
                return;
            };
            s.line = child.stdin.take();
            child
        };
        let mut child = child;
        if child.wait().is_ok_and(|e| e.success()) {
            failed = 0;
        } else {
            failed += 1;
            std::thread::sleep(Duration::from_secs(1));
        }
    }
}

unsafe extern "C" {
    fn smooth_dots(only: u32, log: bool) -> i32;
}
/// The process itself. For tests: the number of a process whose windows it keeps to, and `log`.
pub fn run(args: &[String]) {
    let only = args.first().and_then(|a| a.parse().ok()).unwrap_or(0);
    std::process::exit(unsafe { smooth_dots(only, args.iter().any(|a| a == "log")) });
}
