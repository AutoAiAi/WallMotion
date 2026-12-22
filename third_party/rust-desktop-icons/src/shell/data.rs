use crate::win::wide_path;
use std::path::PathBuf;
use windows::{
    Win32::{
        Foundation::GlobalFree,
        System::{
            Com::{DVASPECT_CONTENT, FORMATETC, IDataObject, STGMEDIUM, STGMEDIUM_0, TYMED_HGLOBAL},
            Memory::{GMEM_MOVEABLE, GlobalAlloc, GlobalLock, GlobalUnlock},
            Ole::ReleaseStgMedium,
        },
        UI::Shell::{Common::ITEMIDLIST, *},
    },
    core::{Interface, PCWSTR},
};

const CF_HDROP: u16 = 15;

pub fn format(cf: u16) -> FORMATETC {
    FORMATETC { cfFormat: cf, ptd: std::ptr::null_mut(), dwAspect: DVASPECT_CONTENT.0, lindex: -1, tymed: TYMED_HGLOBAL.0 as u32 }
}

pub fn items<T: Interface>(paths: &[PathBuf], handler: &windows::core::GUID) -> Option<T> {
    unsafe {
        let pidls: Vec<*mut ITEMIDLIST> =
            paths.iter().map(|p| ILCreateFromPathW(PCWSTR(wide_path(p).as_ptr()))).filter(|p| !p.is_null()).collect();
        let raw: Vec<*const ITEMIDLIST> = pidls.iter().map(|p| *p as *const _).collect();
        let out =
            (!raw.is_empty()).then(|| SHCreateShellItemArrayFromIDLists(&raw).and_then(|a| a.BindToHandler::<_, T>(None, handler)).ok());
        for p in pidls {
            ILFree(Some(p));
        }
        out.flatten()
    }
}

pub fn set_global(obj: &IDataObject, cf: u16, bytes: &[u8]) -> bool {
    unsafe {
        let Ok(g) = GlobalAlloc(GMEM_MOVEABLE, bytes.len()) else { return false };
        let at = GlobalLock(g) as *mut u8;
        if at.is_null() {
            let _ = GlobalFree(Some(g));
            return false;
        }
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), at, bytes.len());
        let _ = GlobalUnlock(g);
        let medium = STGMEDIUM { tymed: TYMED_HGLOBAL.0 as u32, u: STGMEDIUM_0 { hGlobal: g }, ..Default::default() };
        let ok = obj.SetData(&format(cf), &medium, true).is_ok();
        if !ok {
            let _ = GlobalFree(Some(g));
        }
        ok
    }
}

pub fn object(paths: &[PathBuf]) -> Option<IDataObject> {
    items(paths, &BHID_DataObject)
}

pub fn dropped(d: HDROP) -> Vec<PathBuf> {
    let n = unsafe { DragQueryFileW(d, u32::MAX, None) };
    (0..n)
        .map(|i| {
            let mut b = vec![0u16; unsafe { DragQueryFileW(d, i, None) } as usize + 1];
            let len = unsafe { DragQueryFileW(d, i, Some(&mut b)) } as usize;
            PathBuf::from(<std::ffi::OsString as std::os::windows::ffi::OsStringExt>::from_wide(&b[..len]))
        })
        .collect()
}

pub fn files(data: &IDataObject) -> Vec<PathBuf> {
    let Ok(mut medium) = (unsafe { data.GetData(&format(CF_HDROP)) }) else { return vec![] };
    let out = dropped(HDROP(unsafe { medium.u.hGlobal.0 }));
    unsafe { ReleaseStgMedium(&mut medium) };
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::windows::ffi::OsStrExt;

    #[test]
    fn dropped_names_keep_every_character_ntfs_allows() {
        let name: Vec<u16> = r"C:\d\a".encode_utf16().chain([0xD800]).chain(".txt".encode_utf16()).collect();
        let mut bytes = vec![0u8; 20];
        bytes[0] = 20;
        bytes[16] = 1;
        bytes.extend(name.iter().chain(&[0, 0]).flat_map(|c| c.to_le_bytes()));
        let got = unsafe {
            let g = GlobalAlloc(GMEM_MOVEABLE, bytes.len()).unwrap();
            std::ptr::copy_nonoverlapping(bytes.as_ptr(), GlobalLock(g) as *mut u8, bytes.len());
            let _ = GlobalUnlock(g);
            let got = dropped(HDROP(g.0));
            let _ = GlobalFree(Some(g));
            got
        };
        assert_eq!(got.len(), 1);
        assert_eq!(got[0].as_os_str().encode_wide().collect::<Vec<u16>>(), name, "a lone surrogate is kept, not replaced by U+FFFD");
    }
}
