use super::{CLASS, items, layout, owner::owner, target};
use crate::{domain::Fence, win::*};
use windows::{
    Win32::{Foundation::*, UI::WindowsAndMessaging::*},
    core::*,
};

pub fn footprints() -> Vec<RECT> {
    items::windows().into_iter().filter_map(layout::footprint).collect()
}

pub(super) fn top() -> bool {
    cfg!(debug_assertions) && std::env::var_os("RDI_TOP").is_some()
}

pub fn raise(h: HWND, up: bool) {
    let owner = owner(up).map_or(0, |o| o.0 as isize);
    let after = if up || top() { HWND_TOPMOST } else { HWND_BOTTOM };
    unsafe {
        SetWindowLongPtrW(h, GWLP_HWNDPARENT, owner);
        let _ = SetWindowPos(h, Some(after), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

pub fn create(f: &Fence) -> Option<HWND> {
    unsafe {
        let (x, y) = (f.x, f.y);
        let ex = WS_EX_TOOLWINDOW | WS_EX_LAYERED;
        let h = CreateWindowExW(ex, CLASS, PCWSTR::null(), WS_POPUP, x, y, f.w, f.h, owner(false), None, Some(inst()), None).ok()?;
        if f.rolled {
            layout::resize(h, f);
        }
        crate::win::allow(h, &(super::WM_CHANGED..super::WM_CHANGED + crate::domain::TABS as u32).collect::<Vec<_>>());
        let _ = ShowWindow(h, SW_SHOWNOACTIVATE);
        raise(h, top());
        target::register(h);
        Some(h)
    }
}
