use crate::win::{until_nul, wide_path};
use std::path::{Path, PathBuf};
use windows::{
    Win32::{Foundation::HWND, UI::Shell::*},
    core::PCWSTR,
};

pub fn face(file: &Path, index: i32) -> Option<i32> {
    let w = wide_path(file);
    let i = unsafe { Shell_GetCachedImageIndexW(PCWSTR(w.as_ptr()), index, 0) };
    (i >= 0).then_some(i)
}

pub fn pick_icon(h: HWND, start: Option<(PathBuf, i32)>) -> Option<(PathBuf, i32)> {
    let (file, mut index) = start.unwrap_or_else(|| (PathBuf::from(r"%SystemRoot%\System32\shell32.dll"), 0));
    let mut buf = [0u16; 1024];
    let w = wide_path(&file);
    let n = w.len().min(buf.len() - 1);
    buf[..n].copy_from_slice(&w[..n]);
    buf[n] = 0;
    if unsafe { PickIconDlg(Some(h), &mut buf, Some(&mut index)) } == 0 {
        return None;
    }
    let raw = String::from_utf16_lossy(until_nul(&buf));
    let path = expand(&raw);
    (!path.as_os_str().is_empty()).then_some((path, index))
}

fn expand(raw: &str) -> PathBuf {
    PathBuf::from(crate::domain::faces::expand(raw, |v| std::env::var(v).ok()))
}

pub fn open_with(h: HWND, p: &Path) -> bool {
    let w = wide_path(p);
    let info = OPENASINFO { pcszFile: PCWSTR(w.as_ptr()), oaifInFlags: OAIF_EXEC | OAIF_ALLOW_REGISTRATION, ..Default::default() };
    unsafe { SHOpenWithDialog(Some(h), &info) }.is_ok()
}

pub fn locate(p: &Path) -> bool {
    let w = wide_path(&super::link::located(p));
    unsafe {
        let pidl = ILCreateFromPathW(PCWSTR(w.as_ptr()));
        if pidl.is_null() {
            return false;
        }
        let ok = SHOpenFolderAndSelectItems(pidl, None, 0).is_ok();
        ILFree(Some(pidl));
        ok
    }
}

pub fn properties(paths: &[PathBuf]) -> bool {
    super::data::object(paths).is_some_and(|o| unsafe { SHMultiFileProperties(&o, 0) }.is_ok())
}
