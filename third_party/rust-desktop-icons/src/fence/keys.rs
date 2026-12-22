use super::{edit, fence_of, peek, reload, reload_all, select};
use crate::{
    keep,
    shell::{self, clip},
    store,
    win::key_down,
};
use windows::Win32::{Foundation::HWND, UI::Input::KeyboardAndMouse::*};

pub(super) fn copy(sel: &[std::path::PathBuf], cut: bool) {
    if !clip::set(sel, cut) {
        return crate::report::alert(crate::i18n::T::ErrClipboard, "");
    }
    if cut {
        crate::rules::expect_on_desktop(sel);
    }
}

fn paste(h: HWND) {
    let (Some((files, cut)), Some(f)) = (clip::get(), fence_of(h)) else { return };
    let t = &super::browse::tab(h, f.active().clone());
    if t.note.is_some() {
        return;
    }
    let (done, moved) = if keep::on() && t.portal.is_none() {
        keep::paste(h, &files, cut, f.id, t.id)
    } else {
        let dir = store::tab_dir(t);
        let done = crate::rules::sheltered(&dir, || shell::transfer(h, &files, &dir, cut));
        (done, done)
    };
    if moved {
        crate::undo::forget();
        crate::rules::unexpect_on_desktop(&files);
    }
    if done {
        reload_all();
    }
}

pub(super) fn delete(h: HWND, sel: &[std::path::PathBuf], shift: bool) {
    if !sel.is_empty() && shell::delete(h, sel, shift) {
        crate::undo::forget();
        reload(h);
    }
}

pub(super) fn handle(h: HWND, vk: u16) -> bool {
    super::press::cancel(h);
    let (ctrl, shift, k) = (key_down(VK_CONTROL) && !key_down(VK_MENU), key_down(VK_SHIFT), VIRTUAL_KEY(vk));
    let all: Vec<_> = select::selection(h).into_iter().collect();
    let sel: Vec<_> = all.iter().filter(|p| crate::domain::system::Sys::of(p).is_none()).cloned().collect();
    match k {
        VK_DELETE if super::filter::active(h) => {}
        VK_DELETE | VK_X if super::press::locked(h) && (k == VK_DELETE || ctrl) => {}
        VK_DELETE if !sel.is_empty() => delete(h, &sel, shift),
        VK_DELETE if !select::gaps(h).is_empty() => super::gaps::remove(h, &select::gaps(h)),
        VK_F2 | VK_RETURN if super::note::active(h) => super::note::begin(h),
        VK_F2 => sel.first().iter().for_each(|p| edit::item(h, p)),
        VK_RETURN if sel.is_empty() && super::filter::first(h).is_some() => {
            super::filter::first(h).iter().for_each(|p| super::browse::open(h, p, ctrl))
        }
        VK_RETURN if all.len() == 1 => super::browse::open(h, &all[0], ctrl),
        VK_RETURN => {
            all.iter().for_each(|p| shell::open(p));
            select::clear(h);
        }
        VK_BACK if super::filter::back(h) || super::browse::back(h) => {}
        VK_F5 => reload(h),
        VK_TAB if ctrl => super::nav::tab(h, shift),
        _ if super::nav::key(h, k, shift) => {}
        VK_ESCAPE if select::drop_gap(h) || super::filter::escape(h) => {}
        VK_ESCAPE => select::replace(h, Default::default()),
        VK_A if ctrl => select::all(h),
        VK_F if ctrl && !super::note::active(h) => super::filter::toggle(h),
        VK_C if ctrl && !sel.is_empty() => copy(&sel, false),
        VK_X if ctrl && !sel.is_empty() => copy(&sel, true),
        VK_V if ctrl => paste(h),
        VK_APPS | VK_F10 if (k == VK_APPS || shift) && !all.is_empty() => {
            peek::keep_open(h, || super::short::show(h, &all, super::keyboard_spot(h, all.first()), true));
        }
        VK_APPS | VK_F10 if (k == VK_APPS || shift) && !select::gaps(h).is_empty() => {
            peek::keep_open(h, || super::gaps::menu_for(h, &select::gaps(h)));
        }
        _ => return false,
    }
    true
}
