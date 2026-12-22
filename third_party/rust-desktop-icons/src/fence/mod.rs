mod actions;
mod fonts;
use fonts::{bar_font, label_font, title_font};
mod anim;
mod arrange;
mod browse;
mod cell;
mod columns;
mod desks;
mod detail;
mod drop;
mod edit;
mod field;
mod filter;
mod gaps;
mod ghost;
mod glassbar;
mod group;
mod guides;
mod header;
mod host;
mod icon;
mod items;
mod keys;
mod layout;
mod loader;
mod menu;
mod modes;
mod moveto;
mod native;
mod nav;
mod note;
mod owner;
mod pacer;
mod paint;
mod peek;
mod press;
mod proc;
mod select;
mod short;
mod slide;
mod snap;
mod system;
mod tabs;
mod target;
mod wallpaper;
mod window;

use crate::{
    app::{View, with},
    domain::{Fence, TABS, icons},
    win::*,
};
use modes::{metrics, shape};
use windows::{
    Win32::{
        Foundation::*,
        Graphics::Gdi::{ClientToScreen, ScreenToClient},
        UI::WindowsAndMessaging::*,
    },
    core::*,
};

pub use actions::evacuate;
pub use edit::key;
pub use items::{reload, reload_all, windows as hwnds};
pub use note::{edits as note_edits, open_new as edit_note, save_all as save_notes};

pub fn commit_edits() {
    items::windows().into_iter().for_each(|h| edit::finish(h, true));
}

pub fn writing(h: HWND) -> bool {
    note::editing(h) || filter::active(h)
}

pub(super) fn masked(h: HWND) -> bool {
    mask(h).is_some_and(|m| m.names)
}

pub(super) fn mask(h: HWND) -> Option<crate::domain::privacy::Mask> {
    with(|a| {
        let inside = a.view(h)?.inside;
        Some(a.cfg.privacy.mask(inside, crate::visibility::privacy::desktop_active(), crate::visibility::peeking()))
    })
    .flatten()
}

pub fn redraw_all() {
    for h in items::windows() {
        view(h, |v| v.frame = None);
        render(h);
    }
}
pub use owner::{ADOPT, adopt, bind as bind_owner};
pub use paint::render;
pub use proc::proc;
pub use tabs::bind;
pub use wallpaper::changed as wallpaper_changed;
use window::top;
pub use window::{create, footprints, raise};

pub const CLASS: PCWSTR = w!("RustDesktopIcons.Fence");
pub const WM_CHANGED: u32 = WM_APP + 10;
const TITLE: i32 = 34;
const GLASS_TITLE: i32 = 40;
const BORDER: i32 = 6;
const MK_CONTROL: usize = 0x0008;
const MK_SHIFT: usize = 0x0004;
const RELOAD: usize = 1;
const PEEK: usize = 2;
const PREPARE: usize = 5;
const CARET: usize = 6;

fn wake(h: HWND) {
    let ms = unsafe { windows::Win32::UI::WindowsAndMessaging::GetCaretBlinkTime() };
    if ms != u32::MAX {
        unsafe { SetTimer(Some(h), CARET, ms, None) };
    }
}
const MISSING: usize = 7;
const MISSING_MS: u32 = 10_000;
const POLL: usize = 10;
const POLL_MS: u32 = 30_000;

fn to_client(h: HWND, (x, y): (i32, i32)) -> (i32, i32) {
    let mut p = POINT { x, y };
    let _ = unsafe { ScreenToClient(h, &mut p) };
    (p.x, p.y)
}

fn cursor(h: HWND) -> (i32, i32) {
    to_client(h, cursor_pos())
}

fn to_screen(h: HWND, (x, y): (i32, i32)) -> (i32, i32) {
    let mut p = POINT { x, y };
    let _ = unsafe { ClientToScreen(h, &mut p) };
    (p.x, p.y)
}

fn keyboard_spot(h: HWND, item: Option<&std::path::PathBuf>) -> (i32, i32) {
    let label = item.and_then(|p| edit::label(h, p)).map(|(r, _)| (r.left, r.bottom));
    let g = layout::geo_now(h);
    to_screen(h, label.unwrap_or((g.rows().0 + scale(h, 12), g.rows().1 + scale(h, 12))))
}

fn view<R>(h: HWND, f: impl FnOnce(&mut View) -> R) -> Option<R> {
    with(|a| a.view(h).map(f)).flatten()
}

fn flagged(h: HWND, flag: fn(&mut View) -> &mut bool, f: impl FnOnce()) {
    view(h, |v| *flag(v) = true);
    f();
    view(h, |v| *flag(v) = false);
}

fn read<R>(h: HWND, f: impl FnOnce(&Fence) -> R) -> Option<R> {
    with(|a| a.fence_of(h).map(|x| f(x))).flatten()
}

fn fence_of(h: HWND) -> Option<Fence> {
    with(|a| a.fence_of(h).cloned()).flatten()
}

fn update(h: HWND, f: impl FnOnce(&mut Fence)) {
    crate::app::edit(|a| a.fence_of(h).map(f));
    layout::apply(h);
}

fn update_tab(h: HWND, tab: u64, f: impl FnOnce(&mut crate::domain::Tab)) {
    update(h, |x| {
        if let Some(t) = x.tabs.iter_mut().find(|t| t.id == tab) {
            f(t)
        }
    });
}

pub fn window(fence: u64) -> Option<HWND> {
    with(|a| a.views.iter().find(|v| v.id == fence).map(|v| v.hwnd)).flatten()
}

fn restyle(h: HWND) {
    layout::apply(h);
    anim::start(h);
}

pub fn register_classes() {
    guides::register_class();
    note::register_pick();
    host::register_class();
}

pub fn restyle_all() {
    items::windows().into_iter().for_each(restyle);
}

pub fn restyle_one(id: Option<u64>) {
    match id {
        Some(id) => window(id).into_iter().for_each(restyle),
        None => restyle_all(),
    }
}
