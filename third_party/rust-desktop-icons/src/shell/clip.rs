use super::data;
use std::path::PathBuf;
use windows::{
    Win32::{
        Foundation::{GlobalFree, HANDLE, HGLOBAL, HWND},
        System::{
            Com::STGMEDIUM,
            DataExchange::{CloseClipboard, EmptyClipboard, GetClipboardData, OpenClipboard, RegisterClipboardFormatW, SetClipboardData},
            Memory::{GMEM_MOVEABLE, GlobalAlloc, GlobalLock, GlobalUnlock},
            Ole::{DROPEFFECT_COPY, DROPEFFECT_MOVE, OleGetClipboard, OleSetClipboard, ReleaseStgMedium},
        },
    },
    core::w,
};

fn effect_format() -> u16 {
    unsafe { RegisterClipboardFormatW(w!("Preferred DropEffect")) as u16 }
}

pub fn set(paths: &[PathBuf], cut: bool) -> bool {
    let Some(obj) = data::object(paths) else { return false };
    let effect = if cut { DROPEFFECT_MOVE.0 } else { DROPEFFECT_COPY.0 };
    data::set_global(&obj, effect_format(), &effect.to_le_bytes()) && unsafe { OleSetClipboard(&obj).is_ok() }
}

pub fn get() -> Option<(Vec<PathBuf>, bool)> {
    unsafe {
        let obj = OleGetClipboard().ok()?;
        let files = data::files(&obj);
        let cut = obj.GetData(&data::format(effect_format())).ok().is_some_and(|mut m: STGMEDIUM| {
            let g: HGLOBAL = m.u.hGlobal;
            let p = GlobalLock(g) as *const u32;
            let v = !p.is_null() && *p & DROPEFFECT_MOVE.0 != 0;
            let _ = GlobalUnlock(g);
            ReleaseStgMedium(&mut m);
            v
        });
        (!files.is_empty()).then_some((files, cut))
    }
}

const UNICODE: u32 = 13;

pub fn set_text(h: HWND, text: &str) -> bool {
    let wide: Vec<u16> = text.encode_utf16().chain([0]).collect();
    unsafe {
        let Ok(g) = GlobalAlloc(GMEM_MOVEABLE, wide.len() * 2) else { return false };
        let p = GlobalLock(g) as *mut u16;
        let done = !p.is_null() && {
            std::ptr::copy_nonoverlapping(wide.as_ptr(), p, wide.len());
            let _ = GlobalUnlock(g);
            OpenClipboard(Some(h)).is_ok() && {
                let set = EmptyClipboard().is_ok() && SetClipboardData(UNICODE, Some(HANDLE(g.0))).is_ok();
                let _ = CloseClipboard();
                set
            }
        };
        if !done {
            let _ = GlobalFree(Some(g));
        }
        done
    }
}

pub fn text(h: HWND) -> Option<String> {
    unsafe {
        OpenClipboard(Some(h)).ok()?;
        let out = GetClipboardData(UNICODE).ok().and_then(|d| {
            let g = HGLOBAL(d.0);
            let p = GlobalLock(g) as *const u16;
            let s = (!p.is_null()).then(|| {
                let all = std::slice::from_raw_parts(p, windows::Win32::System::Memory::GlobalSize(g) / 2);
                String::from_utf16_lossy(crate::win::until_nul(all))
            });
            let _ = GlobalUnlock(g);
            s
        });
        let _ = CloseClipboard();
        out
    }
}
