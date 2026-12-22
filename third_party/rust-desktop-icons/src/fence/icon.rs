use super::items;
use crate::{
    app::{change, with},
    shell,
};
use std::path::{Path, PathBuf};
use windows::Win32::Foundation::HWND;

fn start(p: &Path) -> Option<(PathBuf, i32)> {
    let own = with(|a| a.cfg.face(p).map(|f| (f.file.clone(), f.index))).flatten();
    own.or_else(|| Some((shell::located(p), 0)).filter(|(t, _)| t != p && !shell::remote(&t.to_string_lossy()) && t.is_file()))
}

pub(super) fn change_to(p: &Path, icon: Option<(PathBuf, i32)>) {
    change(|c| c.set_face(p, icon));
    items::reload_all();
}

pub(super) fn pick(h: HWND, p: &Path) {
    if let Some(icon) = shell::pick_icon(h, start(p)) {
        change_to(p, Some(icon));
    }
}

pub(super) fn restore(p: &Path) {
    change_to(p, None);
}
