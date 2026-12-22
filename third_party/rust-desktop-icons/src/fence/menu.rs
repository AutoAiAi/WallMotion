use super::{
    TABS, actions, arrange, columns, cursor, desks, edit, fence_of, filter, gaps, group, host, items, layout, peek, system, tabs, update,
};
use crate::{
    app::{App, with},
    domain::{Fence, system::Sys},
    i18n::T,
    keep,
    layered::glyph as g,
    settings, shell, store,
    win::*,
};
use windows::Win32::{Foundation::HWND, UI::WindowsAndMessaging::HMENU};

const SYS: usize = 90;
const SYS_END: usize = SYS + Sys::ALL.len() - 1;
const _: () = assert!(SYS_END < 100);
const EDIT_NOTE: usize = 218;
const NEW_NOTE: usize = 219;
const LOCK_ITEMS: usize = 230;
const CUSTOMIZE: usize = 231;
const TAB_BACK: usize = 234;
const TAB_ON: usize = 235;

fn add(a: &mut App, f: &Fence, note: bool, gap_ok: bool) -> Option<HMENU> {
    let m = menu();
    if f.tabs.len() < TABS {
        a.entry(m, 60, T::NewTab, false, g::TAB);
        a.entry(m, 61, T::NewPortal, false, g::PORTAL);
        a.entry(m, NEW_NOTE, T::NewNoteTab, false, g::NOTE);
    }
    if !note {
        separator(m);
        if gap_ok {
            gaps::entries(a, m);
        }
        let sys = menu();
        for (k, s) in Sys::ALL.iter().enumerate() {
            item(sys, SYS + k, &shell::system::name(*s), f.active().system.contains(s));
        }
        a.sub(m, T::SystemIcons, sys, g::PC);
    }
    let empty = entries(m).iter().all(|e| e.sep);
    if empty {
        let _ = unsafe { windows::Win32::UI::WindowsAndMessaging::DestroyMenu(m) };
    }
    (!empty).then_some(m)
}

fn build(a: &mut App, f: &Fence, gap_ok: bool, across: bool) -> HMENU {
    let (m, note) = (menu(), f.active().note.is_some());
    if crate::undo::available() {
        a.entry(m, 57, T::Undo, false, g::UNDO);
        separator(m);
    }
    if note {
        a.entry(m, EDIT_NOTE, T::EditNote, false, g::NOTE);
    }
    a.entry(m, 10, T::Rename, false, g::RENAME);
    if !note {
        a.entry(m, 212, T::FilterFence, false, g::SEARCH);
        arrange::submenus(a, m, (f.active(), f.look.list));
    }
    if let Some(more) = add(a, f, note, gap_ok) {
        a.sub(m, T::Add, more, g::ADD);
    }
    if !note {
        a.entry(m, 13, T::OpenFolder, false, g::FOLDER);
        a.entry(m, 58, T::FilterFiles, !f.active().filter.is_empty(), g::FILTER);
    }
    separator(m);
    a.entry(m, CUSTOMIZE, T::Customize, false, g::SETTINGS);
    a.entry(m, 12, T::Roll, f.rolled, g::ROLL);
    a.entry(m, 19, T::Lock, f.locked, g::LOCK);
    if f.holds_items() {
        a.entry(m, LOCK_ITEMS, T::LockItems, f.lock_items, g::LOCK);
    }
    let place = menu();
    a.entry(place, 64, T::Vertical, f.vertical, g::TAB);
    separator(place);
    group::submenu(a, place, f.id);
    desks::submenu(a, place, f.desktop.as_deref());
    a.sub(m, T::Arrangement, place, g::LAYERS);
    separator(m);
    a.entry(m, 59, T::Duplicate, false, g::COPY);
    if f.tabs.len() > 1 {
        let moves = match across {
            true => [(TAB_BACK, -1, T::MoveTabUp, g::UP), (TAB_ON, 1, T::MoveTabDown, g::DOWN)],
            false => [(TAB_BACK, -1, T::MoveTabLeft, g::CHEVRON_LEFT), (TAB_ON, 1, T::MoveTabRight, g::CHEVRON_RIGHT)],
        };
        for (id, _, t, glyph) in moves.into_iter().filter(|m| f.can_move_tab(m.1)) {
            a.entry(m, id, t, false, glyph);
        }
        a.entry(m, 62, T::DeleteTab, false, g::CLOSE);
    }
    a.entry(m, 14, T::DeleteFence, false, g::DELETE);
    separator(m);
    a.entry(m, 15, T::NewFence, false, g::ADD);
    a.entry(m, 17, T::Settings, false, g::SETTINGS);
    m
}

pub(super) fn context(h: HWND, keyboard: bool) {
    let p = cursor(h);
    if !keyboard && columns::context(h, p) {
        return;
    }
    if let Some(i) = tabs::at(h, p).filter(|_| !keyboard) {
        tabs::select(h, i);
    }
    if let Some(t) = items::item_at(h, p).filter(|_| !keyboard) {
        return super::short::on_item(h, &t);
    }
    let Some(f) = fence_of(h) else { return };
    let (gap_ok, across) = (gaps::allowed(h), layout::geo_now(h).side.vertical());
    let Some((m, rtl)) = with(|a| (build(a, &f, gap_ok, across), a.rtl())) else { return };
    let at = if keyboard { super::keyboard_spot(h, None) } else { cursor_pos() };
    let id = crate::layered::menu::track(host::for_menu(h), m, at, rtl);
    if arrange::handle(h, id) || group::handle(h, id) || desks::handle(h, id) || gaps::handle(h, id, None) {
        return;
    }
    match id {
        10 => edit::title(h),
        EDIT_NOTE => super::note::begin(h),
        NEW_NOTE => tabs::new_note(h),
        12 => peek::toggle(h),
        13 if let Some(dir) = super::browse::current(h) => shell::open(&dir),
        13 if keep::on() && f.active().portal.is_none() => shell::desktop().iter().for_each(|d| shell::open(d)),
        13 => shell::open(&store::tab_dir(f.active())),
        14 => actions::delete(h),
        15 => crate::app::new_fence(),
        59 => crate::app::duplicate(f.id),
        17 => settings::open(),
        CUSTOMIZE => settings::customize(f.id),
        212 => filter::toggle(h),
        19 => update(h, |f| f.locked ^= true),
        LOCK_ITEMS => update(h, |f| f.lock_items ^= true),
        60 => tabs::new_tab(h),
        61 => tabs::new_portal(h),
        58 => tabs::filter(h),
        57 => crate::undo::undo(),
        62 => tabs::remove(h),
        TAB_BACK => tabs::shift(h, -1),
        TAB_ON => tabs::shift(h, 1),
        k @ SYS..=SYS_END => system::toggle(h, Sys::ALL[k - SYS]),
        64 => {
            crate::app::edit(|a| a.fence_of(h).map(|f| f.vertical ^= true));
            if let Some(f) = fence_of(h) {
                layout::reorient(h, &f);
            }
            layout::apply(h);
        }
        _ => {}
    }
}
