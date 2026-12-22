use super::{edit, gaps, host, icon, moveto, view};
use crate::{
    app::{change, with},
    domain::{
        order::Gap,
        press::{locked_verb, may_move_files},
    },
    i18n::T,
    shell::menu::{self, Pick},
    win::key_down,
};
use std::{cell::Cell, path::PathBuf};
use windows::Win32::{
    Foundation::{HWND, LPARAM, LRESULT, WPARAM},
    UI::{
        Input::KeyboardAndMouse::VK_SHIFT,
        WindowsAndMessaging::{DestroyMenu, GetMessageTime, HMENU, TPM_RECURSE, TPM_RETURNCMD, TPM_RIGHTBUTTON, TrackPopupMenuEx},
    },
};

const HERE: usize = 0xFFF;
const ICON: usize = 0xFFE;
const UNFACE: usize = 0xFFD;

thread_local! {
    static ROOT: Cell<isize> = const { Cell::new(0) };
}

pub(super) fn show(h: HWND, paths: &[PathBuf], at: (i32, i32), more: bool) {
    let start = crate::win::now_ms();
    let Some(native) = menu::build(paths, key_down(VK_SHIFT)) else {
        return crate::report::log(&format!(
            "no shell menu for {}",
            paths.iter().map(|p| crate::store::name(p)).collect::<Vec<_>>().join(", ")
        ));
    };
    let locked = super::press::locked(h);
    if locked {
        native.drop_verbs(locked_verb);
    }
    let (sub, mut targets) = moveto::submenu(h);
    if let Some(label) = with(|a| a.t(T::MoveTo)).filter(|_| !locked) {
        native.prepend(label, sub.keep());
    }
    let folder = paths.first().filter(|_| paths.len() == 1).and_then(|p| super::browse::folder(p));
    if let Some(label) = with(|a| a.t(T::OpenInFence)).filter(|_| folder.is_some()) {
        native.prepend_item(label, HERE);
    }
    let one = paths.first().filter(|p| paths.len() == 1 && crate::domain::system::Sys::of(p).is_none());
    let face = one.is_some_and(|p| with(|a| a.cfg.face(p).is_some()) == Some(true));
    let gap_ok = one.is_some() && gaps::allowed(h);
    let pinning = more || with(|a| a.cfg.short.on) == Some(true);
    with(|a| {
        if one.is_some() {
            native.insert_own(a.t(T::ChangeIcon), ICON, None);
        }
        if face {
            native.insert_own(a.t(T::RestoreIcon), UNFACE, None);
        }
        if gap_ok {
            let s = gaps::own(a);
            native.insert_own(a.t(T::Insert), 0, Some(s));
        }
        if pinning {
            native.note(a.t(T::PinHint));
        }
    });
    view(h, |v| v.native = Some(native.cm.clone()));
    ROOT.set(if pinning { native.root().0 as isize } else { 0 });
    if crate::perf::on() {
        let names: Vec<String> = paths.iter().map(|p| crate::store::name(p)).collect();
        crate::perf::mark(&format!("menu.ready [{}]", names.join("|")), h.0 as isize, crate::win::now_ms() - start);
    }
    let since = unsafe { windows::Win32::System::SystemInformation::GetTickCount() as i64 - GetMessageTime() as i64 };
    crate::perf::mark("menu.since_click", h.0 as isize, since as f64);
    crate::perf::flush();
    let pick = native.track(host::for_menu(h), at, !pinning);
    ROOT.set(0);
    view(h, |v| v.native = None);
    match pick {
        Pick::Own(HERE) => folder.iter().for_each(|p| super::browse::enter(h, p)),
        Pick::Own(ICON) => one.iter().for_each(|p| icon::pick(h, p)),
        Pick::Own(UNFACE) => one.iter().for_each(|p| icon::restore(p)),
        Pick::Own(gaps::OWN_SPACE) => gaps::insert(h, Gap::Space, one.map(|p| p.as_path())),
        Pick::Own(gaps::OWN_LINE) => gaps::insert(h, Gap::Line, one.map(|p| p.as_path())),
        Pick::Own(k) if k < targets.len() => moveto::run(h, paths.to_vec(), targets.swap_remove(k)),
        Pick::Shell(id) if native.verb(id).eq_ignore_ascii_case("rename") => paths.first().iter().for_each(|p| edit::item(h, p)),
        Pick::Shell(id) => run_verb(&native, id, h, at, paths),
        _ => {}
    }
}

pub(super) fn pin(fence: HWND, host: HWND, m: HMENU, pos: u32) {
    let root = ROOT.get();
    let cm = with(|a| a.view(fence)?.native.clone()).flatten();
    let Some(c) = cm.filter(|_| root != 0).and_then(|cm| menu::command_at(&cm, HMENU(root as _), m, pos)) else { return };
    let Some(label) = with(|a| a.t(T::PinToShort).to_string()) else { return };
    let small = crate::win::menu();
    crate::win::item(small, 1, &label, false);
    let (x, y) = crate::win::cursor_pos();
    let picked = unsafe { TrackPopupMenuEx(small, (TPM_RECURSE | TPM_RETURNCMD | TPM_RIGHTBUTTON).0, x, y, host, None) }.0 == 1;
    let _ = unsafe { DestroyMenu(small) };
    if picked {
        change(|cfg| {
            cfg.short.on = true;
            cfg.short.pin(c);
        });
    }
}

pub(super) fn forward(h: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> Option<LRESULT> {
    let cm = with(|a| a.view(h)?.native.clone()).flatten()?;
    menu::forward(&cm, msg, wp, lp)
}

pub(super) fn run_verb(native: &crate::shell::menu::Native, id: u32, h: HWND, at: (i32, i32), paths: &[PathBuf]) {
    let verb = native.verb(id);
    if verb.eq_ignore_ascii_case("cut") {
        crate::rules::expect_on_desktop(paths);
    }
    native.invoke(id, h, at);
    if may_move_files(&verb) {
        crate::undo::forget();
    }
}
