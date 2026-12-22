use super::{act::choose, rows};
use crate::{
    app::{change, with},
    domain::{Look, short::Entry},
    i18n,
};
use windows::Win32::Foundation::HWND;

fn fence() -> Option<u64> {
    with(|a| rows::target(a).map(|f| f.id)).flatten()
}

pub(super) fn restyle(f: impl FnOnce(&mut Look)) {
    let fence = fence();
    change(|c| match fence {
        Some(id) => c.restyle(id, f),
        None => {
            f(&mut c.look);
            c.inherit();
        }
    });
    crate::fence::restyle_one(fence);
}

pub(super) fn look() -> Look {
    with(|a| rows::target(a).map_or(&a.cfg.look, |f| &f.look).clone()).unwrap_or_default()
}

pub(super) fn own(edit: impl FnOnce(&mut crate::domain::Config, u64)) {
    if let Some(id) = fence() {
        change(|c| edit(c, id));
        crate::fence::restyle_one(Some(id));
        crate::fence::window(id).into_iter().for_each(crate::fence::reload);
    }
}

pub(super) fn entries(h: HWND) {
    let Some(options) = with(|a| {
        let s = &a.cfg.short;
        Entry::ALL.iter().map(|e| (a.t(i18n::entry(*e)).to_string(), s.shows(*e, false))).collect()
    }) else {
        return;
    };
    if let Some(i) = choose(h, options) {
        change(|c| c.short.toggle(Entry::ALL[i]));
    }
}

pub(super) fn pins(h: HWND) {
    let options = with(|a| a.cfg.short.pins.iter().map(|p| (p.path.join(" ▸ "), true)).collect()).unwrap_or_default();
    if let Some(i) = choose(h, options) {
        change(|c| c.short.unpin(i));
    }
}
