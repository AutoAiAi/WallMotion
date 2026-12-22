use super::is_desktop;
use windows::Win32::{Foundation::*, UI::WindowsAndMessaging::*};

fn thread(h: HWND) -> u32 {
    unsafe { GetWindowThreadProcessId(h, None) }
}

fn topmost(h: HWND) -> bool {
    (unsafe { GetWindowLongPtrW(h, GWL_EXSTYLE) } as u32 & WS_EX_TOPMOST.0) != 0
}

fn follows(h: HWND, p: &WINDOWPOS) -> bool {
    let after = p.hwndInsertAfter;
    let special = [HWND_TOP, HWND_BOTTOM, HWND_TOPMOST, HWND_NOTOPMOST].contains(&after);
    let Ok(owner) = (unsafe { GetWindow(h, GW_OWNER) }) else { return false };
    (p.flags & SWP_NOACTIVATE).0 != 0 && !special && is_desktop(owner) && thread(after) == thread(owner) && !topmost(after)
}

pub fn keep_bottom(h: HWND, lp: LPARAM) {
    let p = unsafe { &mut *(lp.0 as *mut WINDOWPOS) };
    if (p.flags & SWP_NOZORDER).0 == 0 && !follows(h, p) {
        p.hwndInsertAfter = HWND_BOTTOM;
    }
}
