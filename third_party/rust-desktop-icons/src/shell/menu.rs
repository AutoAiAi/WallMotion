use super::data;
use crate::domain::short::Command;
use std::path::PathBuf;
use windows::{
    Win32::{
        Foundation::{HWND, LPARAM, LRESULT, POINT, WPARAM},
        UI::{Shell::*, WindowsAndMessaging::*},
    },
    core::{Interface, PCSTR, PSTR},
};

const FIRST: u32 = 1;
pub const OWN: u32 = 0x7000;

fn pick(id: u32) -> Pick {
    match id {
        0 => Pick::Nothing,
        id if id >= OWN => Pick::Own((id - OWN) as usize),
        id => Pick::Shell(id - FIRST),
    }
}

#[derive(Debug, PartialEq)]
pub enum Pick {
    Nothing,
    Shell(u32),
    Own(usize),
}
const CMIC_MASK_UNICODE: u32 = 0x4000;

pub struct Native {
    pub cm: IContextMenu,
    menu: HMENU,
}

impl Drop for Native {
    fn drop(&mut self) {
        let _ = unsafe { DestroyMenu(self.menu) };
    }
}

pub fn build(paths: &[PathBuf], extended: bool) -> Option<Native> {
    let cm: IContextMenu = crate::perf::span("menu.items", 0, || data::items(paths, &BHID_SFUIObject))?;
    let native = Native { cm, menu: unsafe { CreatePopupMenu() }.ok()? };
    let flags = CMF_NORMAL | CMF_CANRENAME | if extended { CMF_EXTENDEDVERBS } else { 0 };
    crate::perf::span("menu.query", 0, || unsafe { native.cm.QueryContextMenu(native.menu, 0, FIRST, OWN - 1, flags) }).ok().ok()?;
    Some(native)
}

pub fn warm(dirs: Vec<PathBuf>) {
    use windows::Win32::System::Com::{COINIT_APARTMENTTHREADED, CoInitializeEx, CoUninitialize};
    std::thread::spawn(move || {
        std::thread::sleep(std::time::Duration::from_secs(4));
        let lnk = |p: &PathBuf| p.extension().is_some_and(|e| e.eq_ignore_ascii_case("lnk"));
        let Some(p) = dirs.iter().filter_map(|d| std::fs::read_dir(d).ok()).flatten().flatten().map(|e| e.path()).find(lnk) else { return };
        let com = unsafe { CoInitializeEx(None, COINIT_APARTMENTTHREADED) }.is_ok();
        drop(build(&[p], false));
        crate::perf::flush();
        if com {
            unsafe { CoUninitialize() };
        }
    });
}

impl Native {
    pub fn prepend(&self, label: &str, sub: HMENU) {
        let text = crate::win::wide(&crate::win::literal(label));
        unsafe {
            let _ = InsertMenuW(self.menu, 0, MF_BYPOSITION | MF_POPUP, sub.0 as usize, windows::core::PCWSTR(text.as_ptr()));
            let _ = InsertMenuW(self.menu, 1, MF_BYPOSITION | MF_SEPARATOR, 0, None);
        }
    }

    pub fn prepend_item(&self, label: &str, own: usize) {
        let text = crate::win::wide(&crate::win::literal(label));
        let _ = unsafe { InsertMenuW(self.menu, 0, MF_BYPOSITION | MF_STRING, OWN as usize + own, windows::core::PCWSTR(text.as_ptr())) };
    }

    pub fn track(&self, h: HWND, (x, y): (i32, i32), right: bool) -> Pick {
        let _ = unsafe { SetForegroundWindow(h) };
        let flags = if right { TPM_RETURNCMD | TPM_RIGHTBUTTON } else { TPM_RETURNCMD };
        pick(unsafe { TrackPopupMenuEx(self.menu, flags.0, x, y, h, None) }.0 as u32)
    }

    pub fn root(&self) -> HMENU {
        self.menu
    }

    pub fn insert_own(&self, label: &str, own: usize, sub: Option<HMENU>) {
        let text = crate::win::wide(&crate::win::literal(label));
        let at = (unsafe { GetMenuItemCount(Some(self.menu)) } - 1).max(0) as u32;
        let (flags, id) = match sub {
            Some(s) => (MF_BYPOSITION | MF_POPUP, s.0 as usize),
            None => (MF_BYPOSITION | MF_STRING, OWN as usize + own),
        };
        let _ = unsafe { InsertMenuW(self.menu, at, flags, id, windows::core::PCWSTR(text.as_ptr())) };
    }

    pub fn note(&self, label: &str) {
        let text = crate::win::wide(&crate::win::literal(label));
        unsafe {
            let _ = AppendMenuW(self.menu, MF_SEPARATOR, 0, None);
            let _ = AppendMenuW(self.menu, MF_STRING | MF_GRAYED, 0, windows::core::PCWSTR(text.as_ptr()));
        }
    }

    pub fn find(&self, c: &Command) -> Option<u32> {
        let top = (0..unsafe { GetMenuItemCount(Some(self.menu)) }).map(|pos| unsafe { GetMenuItemID(self.menu, pos) });
        if let Some(id) = top.filter(|id| (FIRST..OWN).contains(id)).map(|id| id - FIRST).find(|id| c.by_verb(&verb_of(&self.cm, *id))) {
            return Some(id);
        }
        let ids = flatten(&self.cm, self.menu, &mut vec![]);
        let by_verb = ids.iter().find(|(id, _)| c.by_verb(&verb_of(&self.cm, *id)));
        by_verb.or_else(|| ids.iter().find(|(_, path)| c.by_path(path))).map(|(id, _)| *id)
    }

    pub fn drop_verbs(&self, drop: impl Fn(&str) -> bool) {
        for pos in (0..unsafe { GetMenuItemCount(Some(self.menu)) }).rev() {
            let id = unsafe { GetMenuItemID(self.menu, pos) };
            if id != u32::MAX && (FIRST..OWN).contains(&id) && drop(&self.verb(id - FIRST)) {
                let _ = unsafe { DeleteMenu(self.menu, pos as u32, MF_BYPOSITION) };
            }
        }
        let separator = |pos: i32| {
            let mut i = MENUITEMINFOW { cbSize: size_of::<MENUITEMINFOW>() as u32, fMask: MIIM_FTYPE, ..Default::default() };
            pos < 0 || (unsafe { GetMenuItemInfoW(self.menu, pos as u32, true, &mut i) }.is_ok() && i.fType.contains(MFT_SEPARATOR))
        };
        for pos in (0..unsafe { GetMenuItemCount(Some(self.menu)) }).rev() {
            if separator(pos) && separator(pos - 1) {
                let _ = unsafe { DeleteMenu(self.menu, pos as u32, MF_BYPOSITION) };
            }
        }
    }

    pub fn verb(&self, id: u32) -> String {
        verb_of(&self.cm, id)
    }

    pub fn invoke(&self, id: u32, h: HWND, (x, y): (i32, i32)) {
        use windows::Win32::UI::Input::KeyboardAndMouse::{VK_CONTROL, VK_SHIFT};
        let held = |k, m| if crate::win::key_down(k) { m } else { 0 };
        let info = CMINVOKECOMMANDINFOEX {
            cbSize: size_of::<CMINVOKECOMMANDINFOEX>() as u32,
            fMask: CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | held(VK_SHIFT, CMIC_MASK_SHIFT_DOWN) | held(VK_CONTROL, CMIC_MASK_CONTROL_DOWN),
            hwnd: h,
            lpVerb: PCSTR(id as usize as *const u8),
            lpVerbW: windows::core::PCWSTR(id as usize as *const u16),
            nShow: SW_SHOWNORMAL.0,
            ptInvoke: POINT { x, y },
            ..Default::default()
        };
        let _ = unsafe { self.cm.InvokeCommand(&info as *const _ as *const CMINVOKECOMMANDINFO) };
    }
}

fn verb_of(cm: &IContextMenu, id: u32) -> String {
    let mut b = [0u16; 64];
    let ok = unsafe { cm.GetCommandString(id as usize, GCS_VERBW, None, PSTR(b.as_mut_ptr().cast()), b.len() as u32) };
    ok.map(|_| String::from_utf16_lossy(crate::win::until_nul(&b))).unwrap_or_default()
}

fn text(m: HMENU, pos: i32) -> String {
    let mut b = [0u16; 260];
    let n = unsafe { GetMenuStringW(m, pos as u32, Some(&mut b), MF_BYPOSITION) }.max(0) as usize;
    String::from_utf16_lossy(&b[..n.min(b.len())])
}

fn flatten(cm: &IContextMenu, m: HMENU, path: &mut Vec<String>) -> Vec<(u32, Vec<String>)> {
    let mut out = vec![];
    for pos in 0..unsafe { GetMenuItemCount(Some(m)) } {
        path.push(text(m, pos));
        let sub = unsafe { GetSubMenu(m, pos) };
        if !sub.is_invalid() {
            let _ = forward(cm, WM_INITMENUPOPUP, WPARAM(sub.0 as usize), LPARAM(pos as isize));
            out.extend(flatten(cm, sub, path));
        } else {
            let id = unsafe { GetMenuItemID(m, pos) };
            if (FIRST..OWN).contains(&id) {
                out.push((id - FIRST, path.clone()));
            }
        }
        path.pop();
    }
    out
}

fn trail(from: HMENU, to: HMENU) -> Option<Vec<String>> {
    if from == to {
        return Some(vec![]);
    }
    (0..unsafe { GetMenuItemCount(Some(from)) }).find_map(|pos| {
        let sub = unsafe { GetSubMenu(from, pos) };
        let mut t = (!sub.is_invalid()).then(|| trail(sub, to)).flatten()?;
        t.insert(0, text(from, pos));
        Some(t)
    })
}

pub fn command_at(cm: &IContextMenu, root: HMENU, m: HMENU, pos: u32) -> Option<Command> {
    let id = unsafe { GetMenuItemID(m, pos as i32) };
    if !(FIRST..OWN).contains(&id) {
        return None;
    }
    let mut path = trail(root, m)?;
    path.push(text(m, pos as i32));
    Command::new(&verb_of(cm, id - FIRST), &path)
}

pub fn forward(cm: &IContextMenu, msg: u32, wp: WPARAM, lp: LPARAM) -> Option<LRESULT> {
    if let Ok(c3) = cm.cast::<IContextMenu3>() {
        let mut r = LRESULT(0);
        return unsafe { c3.HandleMenuMsg2(msg, wp, lp, Some(&mut r)) }.ok().map(|_| r);
    }
    let c2 = cm.cast::<IContextMenu2>().ok()?;
    unsafe { c2.HandleMenuMsg(msg, wp, lp) }.ok().map(|_| LRESULT(0))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn menu_ids_split_between_windows_and_the_app() {
        assert_eq!(
            (pick(0), pick(FIRST), pick(OWN - 1), pick(OWN), pick(OWN + 3)),
            (Pick::Nothing, Pick::Shell(0), Pick::Shell(OWN - 2), Pick::Own(0), Pick::Own(3))
        );
    }
}
