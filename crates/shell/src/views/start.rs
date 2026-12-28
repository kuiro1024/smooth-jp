//! Start and search are one panel: typing turns the first into the second.
use crate::state::*;
use crate::ui::*;
use smooth_core::i18n::tr;
use smooth_core::{rect, Rect};

const PAD: f32 = 18.0;
const COLS: usize = 7;
const TILE: f32 = 92.0;
const SIZE: (f32, f32) = (740.0, 524.0);
/// The row with the search in it, and the one with the sorts of apps.
const TOP: f32 = 58.0;
const SORTS: f32 = 46.0;
pub const ROWS: usize = 7;
const ROW: f32 = 50.0;
/// The card next to the results: its picture, names and button, and a line for everything else that can be done.
const CARD: f32 = 198.0;
const LINE: f32 = 34.0;

/// What is pinned in Start: the user's choice, or else the taskbar's pins.
pub fn pinned(st: &State) -> Vec<String> {
    match &st.cfg.bar.start_pins {
        Some(p) => p.clone(),
        None => st.pins().to_vec(),
    }
}
/// The apps listed below the pins.
fn listed(st: &State) -> &[smooth_platform::apps::App] {
    if st.cfg.search.all_apps {
        &st.apps
    } else {
        &[]
    }
}
fn searching(st: &State) -> bool {
    !st.draft(Field::Search).trim().is_empty()
}

/// What gives away what an app is for. The first that fits counts.
const SORTS_OF_APPS: [(AppSort, &[&str]); 5] = [
    (AppSort::Social, &["discord", "slack", "telegram", "whatsapp", "messenger", "skype", "teams", "zoom", "signal", "wechat", "kakaotalk", "instagram", "facebook", "twitter", "tiktok", "mastodon", "bluesky", "vrchat", "naver.line"]),
    (AppSort::Games, &["steam:", "steam", "epicgames", "epic games", "xbox", "gamingapp", "minecraft", "roblox", "riot", "battle.net", "ubisoft", "ea app", "gog galaxy", "playnite", "solitaire", "game"]),
    (AppSort::Creative, &["adobe", "photoshop", "illustrator", "after effects", "premiere", "lightroom", "substance", "blender", "unity", "unreal", "davinci", "resolve", "figma", "affinity", "gimp", "krita", "inkscape", "clip studio", "clipstudio", "paint", "audacity", "reaper", "ableton", "fl studio", "cubase", "obs", "capcut", "clipchamp", "zbrush", "maya", "houdini", "cinema 4d", "fusion", "vroid", "aseprite", "photos", "spotify", "music", "vlc", "media player", "camera"]),
    (AppSort::Work, &["word", "excel", "powerpoint", "outlook", "onenote", "onedrive", "access", "office", "libreoffice", "notion", "obsidian", "evernote", "todo", "to do", "calendar", "mail", "thunderbird", "acrobat", "pdf", "drive", "dropbox", "claude", "chatgpt", "codex", "gemini", "copilot", "visual studio", "code", "cursor", "jetbrains", "rider", "pycharm", "intellij", "github", "git", "docker", "chrome", "firefox", "edge", "zen", "brave", "vivaldi", "opera"]),
    (AppSort::Tools, &["settings", "control", "terminal", "powershell", "command prompt", "cmd.exe", "explorer", "notepad", "calculator", "clock", "alarms", "task manager", "registry", "regedit", "event viewer", "disk", "cleanup", "7-zip", "winrar", "everything", "powertoys", "snipping", "screensketch", "magnify", "narrator", "keyboard", "security", "nvidia", "amd", "realtek", "driver", "monitor", "tool", "utility", "config", "setup", "uninstall", "update", "remote", "vpn", "backup", "autohotkey", "ahk", "administrative", "device"]),
];
/// Whether a word begins with `what` somewhere in `all`, so that "obs" is not in "jobs".
fn mentions(all: &str, what: &str) -> bool {
    all.match_indices(what).any(|(i, _)| !all[..i].chars().next_back().is_some_and(char::is_alphanumeric))
}
fn sort_by(name: &str, id: &str, target: &str) -> AppSort {
    // Of a path only the file says something.
    let file = target.rsplit(['\\', '/']).next().unwrap_or("");
    let find = |s: &str| SORTS_OF_APPS.iter().find(|(_, words)| words.iter().any(|w| mentions(s, w))).map(|s| s.0);
    let id = if id.contains(['\\', '/']) && !id.starts_with("steam:") { "" } else { id };
    find(&name.to_lowercase()).or_else(|| find(&id.to_lowercase())).or_else(|| find(&file.to_lowercase())).unwrap_or(AppSort::Other)
}
fn sort_of(a: &smooth_platform::apps::App) -> AppSort {
    thread_local!(static KNOWN: std::cell::RefCell<std::collections::HashMap<String, AppSort>> = Default::default());
    KNOWN.with_borrow_mut(|k| match k.get(&a.id) {
        Some(s) => *s,
        None => *k.entry(a.id.clone()).or_insert(sort_by(&a.name, &a.id, &a.target)),
    })
}
fn sort_name(s: AppSort) -> &'static str {
    match s {
        AppSort::Social => tr("Social"),
        AppSort::Creative => tr("Creativity"),
        AppSort::Work => tr("Work"),
        AppSort::Games => tr("Games"),
        AppSort::Tools => tr("Utilities"),
        AppSort::Other => tr("Other"),
    }
}
/// The sorts there are any apps of.
fn sorts(st: &State) -> Vec<AppSort> {
    use AppSort::*;
    [Social, Creative, Work, Games, Tools, Other].into_iter().filter(|s| listed(st).iter().any(|a| sort_of(a) == *s)).collect()
}
/// The apps under the last heading.
fn chosen(st: &State) -> Vec<&smooth_platform::apps::App> {
    listed(st).iter().filter(|a| st.sort_of_app.is_none_or(|s| sort_of(a) == s)).collect()
}

pub fn size(st: &State, ctx: Ctx) -> (f32, f32) {
    let mut h = SIZE.1;
    if searching(st) {
        let list = (st.results.len().min(ROWS) as f32 * ROW).max(CARD + 3.0 * LINE);
        // Enough for any of them, so that it stays as it is while going through the list.
        let list = st.results.iter().take(ROWS).map(|h| CARD + h.more.len() as f32 * LINE).fold(list, f32::max);
        h = h.max(TOP + 12.0 + list + 12.0 + 20.0 + PAD);
    }
    (SIZE.0.min(ctx.w - 24.0), h.min(ctx.h - 24.0))
}

pub fn draw(ui: &mut Ui) {
    let (st, c) = (ui.st, ui.c);
    let mut a = ui.p.area().inset(PAD, 0.0);
    let mut top = a.cut_top(TOP);
    let dark = c.dark;
    let theme = Act::Set(std::rc::Rc::new(move |c| c.look.theme = if dark { smooth_core::config::Theme::Light } else { smooth_core::config::Theme::Dark }));
    for (gl, l, act) in [
        // Behind a menu, so that no single click turns the computer off.
        (g::POWER, tr("Power"), Act::Open(What::Menu(Menu::Power))),
        (g::LOCK, tr("Lock"), Act::Session(Session::Lock)),
        (g::SETTINGS, tr("Windows settings"), Act::Url("ms-settings:".into())),
        (if dark { g::SUN } else { g::MOON }, if dark { tr("Light") } else { tr("Dark") }, theme),
    ] {
        let b = top.cut_right(38.0);
        ui.icon_button(b.center(34.0, 34.0), gl, l, act).tip = Some(l.into());
    }
    top.cut_right(10.0);
    let hint = tr("Search apps, files and the web");
    let s = ui.spot(top, hint, 14.0, Act::Field(Field::Search));
    s.role = Role::Field;
    s.glow = None;
    ui.p.icon(if searching(st) { g::SEARCH } else { g::APPS }, top.cut_left(30.0), 20.0, c.text);
    top.cut_left(8.0);
    ui.edit(top, Field::Search, hint, 19.0);
    let line = |ui: &mut Ui, a: &mut Rect| ui.p.fill(a.cut_top(1.0), 0.0, c.line);
    line(ui, &mut a);
    if searching(st) {
        a.cut_top(12.0);
        a.cut_bottom(PAD);
        return results(ui, a);
    }
    let sorts = sorts(st);
    if sorts.len() > 1 {
        let row = a.cut_top(SORTS).inset(0.0, 10.0);
        for (s, r) in sorts.iter().zip(row.columns(sorts.len(), 8.0)) {
            let on = st.sort_of_app == Some(*s);
            ui.p.fill(r, 8.0, if on { c.accent } else if c.dark { smooth_core::color::Color::WHITE.alpha(0.12) } else { smooth_core::color::Color::WHITE.alpha(0.5) });
            ui.center(sort_name(*s), r.inset(6.0, 0.0), 12.5, if on { 600 } else { 400 }, if on { c.on_accent } else { c.text });
            let p = ui.spot(r, sort_name(*s), 8.0, Act::Apps((!on).then_some(*s)));
            p.role = Role::Radio(on);
            p.soft = true;
        }
        line(ui, &mut a);
    }
    let all = |n: usize| n.div_ceil(COLS) as f32 * TILE;
    let list = match st.sort_of_app {
        Some(_) => 34.0 + all(chosen(st).len()),
        None => {
            8.0 + all(pinned(st).len().max(1))
                + if recent(st) > 0 { 8.0 + 34.0 + recent(st).div_ceil(3) as f32 * 48.0 } else { 0.0 }
                + if listed(st).is_empty() { 0.0 } else { 8.0 + 34.0 + all(listed(st).len()) }
        }
    };
    ui.out.body = Some((a, list + 12.0));
}
fn recent(st: &State) -> usize {
    if st.cfg.search.recent {
        st.recent.len().min(6)
    } else {
        0
    }
}

fn tile(ui: &mut Ui, r: Rect, id: &str) {
    let name = ui.st.app_name(id);
    let q = r.inset(4.0, 3.0);
    let s = ui.spot(q, &name, 16.0, Act::Launch(id.into()));
    s.alt = Act::Open(What::Menu(Menu::StartApp(id.into())));
    s.soft = true;
    let key = ui.st.cfg.bar.icons.get(id).map_or(id, |s| s.as_str());
    ui.picture(&IconRef::App(key.into()), rect(q.cx() - 23.0, q.y + 7.0, 46.0, 46.0));
    ui.center(&name, rect(q.x + 5.0, q.bottom() - 27.0, q.w - 10.0, 20.0), 12.0, 400, ui.c.text);
}

pub fn body(ui: &mut Ui) {
    let (st, c) = (ui.st, ui.c);
    let mut a = ui.p.area();
    // Between two groups.
    let rule = |ui: &Ui, a: &mut Rect| ui.p.fill(rect(a.x, a.cut_top(8.0).y + 3.0, a.w, 1.0), 0.0, c.line);
    if let Some(s) = st.sort_of_app {
        ui.text(sort_name(s), a.cut_top(34.0).inset(6.0, 0.0), 13.0, 600, c.text);
        for row in chosen(st).chunks(COLS) {
            for (app, r) in row.iter().zip(a.cut_top(TILE).columns(COLS, 0.0)) {
                tile(ui, r, &app.id);
            }
        }
        return;
    }
    a.cut_top(8.0);
    let pins = pinned(st);
    if pins.is_empty() {
        ui.text(tr("Right-click an app to pin it here"), a.cut_top(TILE).inset(6.0, 0.0), 13.0, 400, c.faint);
    }
    for row in pins.chunks(COLS) {
        for (id, r) in row.iter().zip(a.cut_top(TILE).columns(COLS, 0.0)) {
            tile(ui, r, id);
        }
    }
    if recent(st) > 0 {
        rule(ui, &mut a);
        ui.text(tr("Recent"), a.cut_top(34.0).inset(6.0, 0.0), 13.0, 600, c.text);
        for row in st.recent[..recent(st)].chunks(3) {
            for ((name, path), mut r) in row.iter().zip(a.cut_top(48.0).columns(3, 6.0)) {
                r = r.inset(2.0, 2.0);
                let s = ui.spot(r, name, 12.0, Act::Url(path.clone()));
                s.alt = Act::Open(What::Menu(Menu::File(path.clone())));
                s.soft = true;
                r.cut_left(8.0);
                ui.picture(&IconRef::File(path.clone()), r.cut_left(28.0).center(26.0, 26.0));
                r.cut_left(10.0);
                ui.text(name, r, 12.5, 400, c.text);
            }
        }
    }
    // The list takes a moment after the start.
    if !listed(st).is_empty() {
        rule(ui, &mut a);
        ui.text(tr("All apps"), a.cut_top(34.0).inset(6.0, 0.0), 13.0, 600, c.text);
    }
    for row in listed(st).chunks(COLS) {
        for (app, r) in row.iter().zip(a.cut_top(TILE).columns(COLS, 0.0)) {
            tile(ui, r, &app.id);
        }
    }
}

fn results(ui: &mut Ui, mut a: Rect) {
    let (st, c) = (ui.st, ui.c);
    let mut foot = a.cut_bottom(20.0);
    for (key, what) in [("Enter", tr("Open")), ("Ctrl + Enter", tr("As administrator")), ("↑ ↓", tr("Choose")), ("Esc", tr("Close"))] {
        let w = ui.p.measure(key, 11.0, 600) + 12.0;
        let k = foot.cut_left(w);
        ui.p.fill(k, 6.0, c.track);
        ui.center(key, k, 11.0, 600, c.dim);
        foot.cut_left(7.0);
        let w = ui.p.measure(what, 11.5, 400) + 18.0;
        ui.text(what, foot.cut_left(w), 11.5, 400, c.faint);
    }
    a.cut_bottom(12.0);
    let mut side = a.cut_right(a.w * 0.4);
    a.cut_right(14.0);
    if st.results.is_empty() {
        ui.empty(a, g::SEARCH, tr("Nothing found"), st.draft(Field::Search));
        return;
    }
    for (i, h) in st.results.iter().take(ROWS).enumerate() {
        let r = a.cut_top(ROW);
        let q = r.inset(0.0, 1.5);
        if i == st.selected {
            ui.out.ring = Some((q, 13.0));
        }
        let s = ui.spot(q, &format!("{}. {}", h.title, h.kind), 13.0, Act::Result(i));
        s.role = Role::Radio(i == st.selected);
        s.alt = match (&h.act, &h.icon) {
            (Act::Launch(id), _) => Act::Open(What::Menu(Menu::StartApp(id.clone()))),
            (_, IconRef::File(p)) => Act::Open(What::Menu(Menu::File(p.clone()))),
            _ => Act::None,
        };
        let mut r = q.inset(10.0, 0.0);
        ui.picture(&h.icon, r.cut_left(30.0).center(28.0, 28.0));
        r.cut_left(12.0);
        let w = ui.p.measure(h.kind, 11.5, 400) + 4.0;
        ui.right(h.kind, r.cut_right(w), 11.5, 400, c.faint);
        r.cut_right(8.0);
        if h.sub.is_empty() {
            ui.text(&h.title, r, 13.5, 600, c.text);
        } else {
            ui.text(&h.title, rect(r.x, r.y + 5.0, r.w, 20.0), 13.5, 600, c.text);
            ui.text(&h.sub, rect(r.x, r.y + 24.0, r.w, 17.0), 11.5, 400, c.dim);
        }
    }
    let Some(h) = st.results.get(st.selected) else { return };
    ui.card(side);
    side = side.inset(14.0, 16.0);
    let file = matches!(h.icon, IconRef::File(_));
    let pic = side.cut_top(if file { 76.0 } else { 62.0 });
    match &h.icon {
        IconRef::File(p) => ui.picture(&IconRef::File(format!("preview:{p}")), pic.center(110.0, 72.0)),
        i => ui.picture(i, pic.center(58.0, 58.0)),
    }
    side.cut_top(10.0);
    ui.center(&h.title, side.cut_top(24.0), 16.0, 600, c.text);
    ui.center(if h.sub.is_empty() { h.kind } else { &h.sub }, side.cut_top(20.0), 12.0, 400, c.dim);
    side.cut_top(12.0);
    ui.button(side.cut_top(36.0), None, tr("Open"), Kind::Primary, Act::Result(st.selected));
    for (gl, l, act) in &h.more {
        if side.h < LINE {
            break;
        }
        side.cut_top(2.0);
        let mut r = side.cut_top(32.0);
        let bad = *gl == g::DELETE;
        ui.spot(r, l, 10.0, act.clone());
        r.cut_left(10.0);
        ui.p.icon(*gl, r.cut_left(18.0), 14.0, if bad { c.bad } else { c.dim });
        r.cut_left(10.0);
        ui.text(l, r, 13.0, 400, if bad { c.bad } else { c.text });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn apps_are_sorted_by_what_they_are_for() {
        for (name, id, target, to) in [
            ("Discord", "com.squirrel.Discord", "", AppSort::Social),
            ("Blender 5.2", "x", "C:\\Apps\\blender-launcher.exe", AppSort::Creative),
            ("Adobe Substance 3D Painter", "x", "", AppSort::Creative),
            ("Some title", "steam://rungameid/1", "", AppSort::Games),
            ("Microsoft Word", "x", "WINWORD.EXE", AppSort::Work),
            ("7-Zip File Manager", "x", "7zFM.exe", AppSort::Tools),
            ("Print jobs", "x", "", AppSort::Other),
            ("ALCOM", "C:\\Program Files\\Setup\\alcom.exe", "", AppSort::Other),
        ] {
            assert_eq!(sort_by(name, id, target), to, "{name}");
        }
    }
}
