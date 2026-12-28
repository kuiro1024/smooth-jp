//! The Recycle Bin.
use crate::apps::{wait_loop, Source};
use crate::image::{self, Pixels};
use crate::Post;
use std::sync::Arc;
use std::time::Duration;
use windows::core::PCWSTR;
use windows::Win32::UI::Shell::*;
use windows::Win32::UI::WindowsAndMessaging::{DestroyIcon, HICON};

/// How many things are in it, on all drives.
pub fn count() -> u64 {
    let mut i = SHQUERYRBINFO { cbSize: size_of::<SHQUERYRBINFO>() as u32, ..Default::default() };
    unsafe { SHQueryRecycleBinW(PCWSTR::null(), &mut i).map_or(0, |_| i.i64NumItems.max(0) as u64) }
}

pub fn icon(full: bool, px: i32) -> Option<Pixels> {
    unsafe {
        let mut i = SHSTOCKICONINFO { cbSize: size_of::<SHSTOCKICONINFO>() as u32, ..Default::default() };
        SHGetStockIconInfo(if full { SIID_RECYCLERFULL } else { SIID_RECYCLER }, SHGSI_ICONLOCATION, &mut i).ok()?;
        let mut h = HICON::default();
        SHDefExtractIconW(PCWSTR(i.szPath.as_ptr()), i.iIcon, 0, Some(&mut h), None, px as u32).ok().ok()?;
        let p = image::from_hicon(h);
        let _ = DestroyIcon(h);
        p.map(image::trim)
    }
}

pub fn open() -> bool {
    crate::util::open("shell:RecycleBinFolder")
}

/// Everything in it is gone for good. Whoever calls this has asked.
pub fn empty() -> bool {
    unsafe { SHEmptyRecycleBinW(None, PCWSTR::null(), SHERB_NOCONFIRMATION).is_ok() }
}

/// Reports how much is in it, now and after every change; sleeps in between.
pub fn watch(post: Post<u64>) {
    crate::util::thread("bin-watch", move || {
        post(count());
        // Only the folder of whoever is signed in can be looked at; the others are refused.
        let folders = crate::stats::fixed().into_iter().filter_map(|d| std::fs::read_dir(format!("{d}:\\$Recycle.Bin")).ok()).flatten().flatten();
        let sources = folders.filter_map(|f| Source::dir(&f.path(), false)).take(24).collect();
        let changed: Post<()> = Arc::new(move |()| {
            // Many files at once are one change.
            std::thread::sleep(Duration::from_millis(300));
            post(count());
        });
        wait_loop(sources, None, changed);
    });
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn both_pictures_are_there() {
        let (a, b) = (icon(false, 64).unwrap(), icon(true, 64).unwrap());
        assert!(a.w > 16 && b.w > 16 && a.bgra != b.bgra);
    }
}
