use super::{TABS, WM_CHANGED, bind, layout, read, to_client, view};
use crate::{
    domain::{Tab, system::Sys},
    shell,
};
use std::path::{Path, PathBuf};
use windows::Win32::Foundation::HWND;

pub(super) fn current(h: HWND) -> Option<PathBuf> {
    view(h, |v| v.browse.last().cloned()).flatten()
}

pub(super) fn tab(h: HWND, tab: Tab) -> Tab {
    let active = read(h, |f| f.active().id == tab.id) == Some(true);
    match current(h).filter(|_| active) {
        Some(dir) => tab.browsing(dir),
        None => tab,
    }
}

pub(super) fn open(h: HWND, p: &Path, ctrl: bool) {
    super::press::cancel(h);
    if super::loader::gap(p) {
        return;
    }
    match (!ctrl && read(h, |f| f.look.browse) == Some(true)).then(|| folder(p)).flatten() {
        Some(dir) => enter(h, &dir),
        None => {
            shell::open(p);
            super::select::clear(h);
        }
    }
}

pub(super) fn enter(h: HWND, p: &Path) {
    let tab = read(h, |f| f.active().id);
    view(h, |v| {
        super::filter::clear(v);
        if let Some(id) = tab.filter(|id| v.browse.is_empty() && v.shown == Some((*id, None))) {
            let own = super::loader::bare(v.all().to_vec());
            v.cache.retain(|(t, _)| *t != id);
            v.cache.push((id, own));
        }
        v.browse.push(p.to_path_buf())
    });
    bind(h);
}

pub(super) fn forget(h: HWND) {
    view(h, |v| v.browse.clear());
}

pub(super) fn away(h: HWND, to: HWND) -> bool {
    let mut pid = 0;
    unsafe { windows::Win32::UI::WindowsAndMessaging::GetWindowThreadProcessId(to, Some(&mut pid)) };
    pid != std::process::id() || (to != h && super::hwnds().contains(&to))
}

pub(super) fn left(h: HWND, to: HWND) {
    if away(h, to) && super::read(h, |f| f.look.home) == Some(true) {
        home(h);
    }
}

pub(super) fn home(h: HWND) {
    if view(h, |v| !std::mem::take(&mut v.browse).is_empty() && unfilter(v)) == Some(true) {
        bind(h);
    }
}

fn unfilter(v: &mut crate::app::View) -> bool {
    super::filter::clear(v);
    true
}

pub(super) fn folder(p: &Path) -> Option<PathBuf> {
    match p.is_dir() {
        true => Sys::of(p).is_none().then(|| p.to_path_buf()),
        false => shell::folder_target(p),
    }
}

pub(super) fn back(h: HWND) -> bool {
    let popped = view(h, |v| v.browse.pop().is_some() && unfilter(v)) == Some(true);
    if popped {
        bind(h);
    }
    popped
}

pub(super) fn watch(h: HWND, active: usize) -> Option<shell::Watch> {
    let dir = current(h).filter(|d| active < TABS && !shell::remote(&d.to_string_lossy()))?;
    shell::Watch::new(h, &dir, WM_CHANGED + active as u32)
}

pub(super) fn bar_click(h: HWND, screen: (i32, i32)) -> bool {
    let g = layout::geo_now(h);
    let along = g.along_bar(to_client(h, screen));
    let backed = current(h).is_some() && along.is_some_and(|a| a < g.length() / 3) && !super::tabs::dragged(h, screen) && back(h);
    view(h, |v| v.backed = backed);
    backed
}

pub(super) fn bar_double(h: HWND, screen: (i32, i32)) -> bool {
    let before = view(h, |v| std::mem::take(&mut v.backed)) == Some(true);
    bar_click(h, screen) || before
}
