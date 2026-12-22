use super::{cell, edit, label_font, modes, read, view};
use crate::{
    app::with,
    domain::{
        columns::Mode,
        press::{Press, Then},
    },
    layered, shell,
};
use std::{collections::HashSet, path::PathBuf};
use windows::Win32::Graphics::Gdi::{DT_CENTER, DT_EDITCONTROL, DT_WORDBREAK};
use windows::Win32::{
    Foundation::HWND,
    UI::{
        Input::KeyboardAndMouse::GetDoubleClickTime,
        WindowsAndMessaging::{KillTimer, SetTimer},
    },
};

pub(super) const RENAME: usize = 9;

pub(super) fn locked(h: HWND) -> bool {
    read(h, |f| f.lock_items) == Some(true)
}

fn single(h: HWND) -> bool {
    read(h, |f| f.look.click).is_some_and(|c| c.single(shell::single_click()))
}

pub(super) fn focused(h: HWND) {
    view(h, |v| v.fresh = true);
}

pub(super) fn begin(h: HWND) -> bool {
    cancel(h);
    view(h, |v| std::mem::take(&mut v.fresh)).unwrap_or(true)
}

fn on_name(h: HWND, path: &PathBuf, (x, y): (i32, i32)) -> bool {
    let mode = modes::mode(h);
    if mode == Mode::Icons && read(h, |f| f.look.labels) != Some(true) {
        return false;
    }
    let (Some((r, text)), Some(font)) = (edit::label(h, path), with(|a| label_font(a, h))) else { return false };
    let w: Vec<u16> = text.encode_utf16().collect();
    let width = r.right - r.left;
    let high =
        if mode == Mode::Icons { layered::measure(font, &w, width, DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL) } else { r.bottom - r.top };
    let n = cell::name_rect(r, mode, (layered::line_width(font, &w), high));
    x >= n.left && x < n.right && y >= n.top && y < n.bottom
}

pub(super) fn of(h: HWND, path: &PathBuf, p: (i32, i32), mods: bool, fresh: bool) -> Press {
    let alone = view(h, |v| v.selected.len() == 1 && v.selected.contains(path)) == Some(true);
    Press { single: single(h), locked: locked(h), mods, alone, label: !fresh && on_name(h, path, p), focused: !fresh }
}

pub(super) fn released(h: HWND, path: PathBuf, press: Press) {
    match press.then() {
        Then::Open => super::browse::open(h, &path, false),
        Then::Rename => {
            view(h, |v| v.rename = Some(path));
            unsafe { SetTimer(Some(h), RENAME, GetDoubleClickTime(), None) };
        }
        Then::Select => {}
    }
}

pub(super) fn cancel(h: HWND) {
    if view(h, |v| v.rename.take().is_some()) == Some(true) {
        let _ = unsafe { KillTimer(Some(h), RENAME) };
    }
}

pub(super) fn fire(h: HWND) {
    let _ = unsafe { KillTimer(Some(h), RENAME) };
    let Some(path) = view(h, |v| {
        let ready = v.edit.is_none() && v.note.is_none() && v.unroll >= 1. && v.tick.is_none();
        v.rename.take().filter(|p| ready && v.selected == HashSet::from([p.clone()]))
    })
    .flatten() else {
        return;
    };
    let (_, top, _, bottom) = super::layout::geo_now(h).rows();
    if edit::label(h, &path).is_some_and(|(r, _)| r.top >= top && r.top < bottom) {
        edit::item(h, &path);
    }
}

pub(super) fn double(h: HWND, mods: bool) -> bool {
    cancel(h);
    Press { single: single(h), mods, ..Press::default() }.double_opens()
}
