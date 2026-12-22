use super::{change, with};
use crate::{
    domain::{
        Config,
        system::{HIDDEN, Sys},
    },
    shell::system::{hide_key, set_visibility, visibility},
};

fn apply(s: Sys, value: Option<u32>) {
    if !set_visibility(s, value) {
        crate::report::alert(crate::i18n::T::ErrSave, &hide_key());
    }
}

pub fn hide(s: Sys) {
    if with(|a| a.cfg.desk_icons.iter().any(|(x, _)| *x == s)) == Some(false) {
        let prev = s.original(visibility(s));
        change(|c| {
            c.remember(s, prev);
        });
    }
    apply(s, Some(HIDDEN));
}

fn forget(s: Sys) -> Option<Option<u32>> {
    let mut out = None;
    change(|c| out = c.forget(s));
    out
}

pub fn restore(s: Sys) {
    apply(s, forget(s).flatten());
}

pub fn show(s: Sys) {
    forget(s);
    apply(s, Some(0));
}

pub fn hide_placed() {
    with(|a| a.cfg.placed()).unwrap_or_default().into_iter().for_each(hide);
}

pub fn restore_all(cfg: &Config) {
    cfg.hidden().into_iter().for_each(|s| {
        set_visibility(s, cfg.original(s));
    });
}
