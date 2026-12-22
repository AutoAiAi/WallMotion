use super::{arrange, browse, press};
use crate::{app::App, domain::order::Gap, i18n::T, layered::glyph as g, shell::menu::OWN, win::*};
use std::path::{Path, PathBuf};
use windows::Win32::{Foundation::HWND, UI::WindowsAndMessaging::HMENU};

const SPACE: usize = 232;
const LINE: usize = 233;
pub(super) const OWN_SPACE: usize = 0xFFC;
pub(super) const OWN_LINE: usize = 0xFFB;

pub(super) fn allowed(h: HWND) -> bool {
    !press::locked(h) && browse::current(h).is_none()
}

fn fill(a: &mut App, m: HMENU, (space, line): (usize, usize)) {
    let s = menu();
    item(s, space, a.t(T::Space), false);
    item(s, line, a.t(T::Separator), false);
    a.sub(m, T::Insert, s, g::ADD);
}

pub(super) fn entries(a: &mut App, m: HMENU) {
    a.entry(m, SPACE, T::Space, false, g::ADD);
    a.entry(m, LINE, T::Separator, false, g::ALIGN);
}

pub(super) fn own(a: &mut App) -> HMENU {
    let s = menu();
    item(s, OWN as usize + OWN_SPACE, a.t(T::Space), false);
    item(s, OWN as usize + OWN_LINE, a.t(T::Separator), false);
    s
}

pub(super) fn sub(a: &mut App, m: HMENU, ids: (usize, usize)) {
    fill(a, m, ids)
}

pub(super) fn handle(h: HWND, id: usize, before: Option<&Path>) -> bool {
    let kind = match id {
        SPACE => Gap::Space,
        LINE => Gap::Line,
        _ => return false,
    };
    insert(h, kind, before);
    true
}

pub(super) fn insert(h: HWND, kind: Gap, before: Option<&Path>) {
    if allowed(h) {
        arrange::add_gap(h, kind, before);
    }
}

pub(super) fn remove(h: HWND, gaps: &[PathBuf]) {
    if !press::locked(h) {
        arrange::drop_gaps(h, gaps);
    }
}

pub(super) fn menu_for(h: HWND, gaps: &[PathBuf]) {
    if press::locked(h) {
        return;
    }
    let Some((m, rtl)) = crate::app::with(|a| {
        let m = menu();
        a.entry(m, 1, T::RemoveGap, false, g::DELETE);
        (m, a.rtl())
    }) else {
        return;
    };
    if popup(super::host::for_menu(h), m, rtl) == 1 {
        remove(h, gaps);
    }
}
