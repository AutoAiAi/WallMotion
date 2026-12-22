use std::{os::windows::ffi::OsStrExt, path::Path};
use windows::{
    Win32::{
        Foundation::*,
        Graphics::Gdi::{GetMonitorInfoW, HBITMAP, HBRUSH, HFONT, MONITOR_DEFAULTTONEAREST, MONITORINFO, MonitorFromRect},
        System::{
            LibraryLoader::GetModuleHandleW,
            Performance::{QueryPerformanceCounter, QueryPerformanceFrequency},
        },
        UI::{
            Controls::{Dialogs::*, EM_LIMITTEXT, EM_SETSEL},
            HiDpi::{GetDpiForMonitor, GetDpiForSystem, GetDpiForWindow, MDT_EFFECTIVE_DPI},
            Input::KeyboardAndMouse::{
                GetAsyncKeyState, GetKeyState, SetFocus, TME_LEAVE, TME_NONCLIENT, TRACKMOUSEEVENT, TRACKMOUSEEVENT_FLAGS, TrackMouseEvent,
                VIRTUAL_KEY, VK_LBUTTON, VK_RBUTTON,
            },
            WindowsAndMessaging::*,
        },
    },
    core::*,
};

mod dialogs;
mod menus;
mod token;
mod zorder;

pub use dialogs::*;
pub use menus::*;
pub use token::{elevated, elevated_pid, user_sid};
pub use zorder::keep_bottom;

pub fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain([0]).collect()
}

pub fn wide_path(p: &Path) -> Vec<u16> {
    p.as_os_str().encode_wide().chain([0]).collect()
}

pub fn inst() -> HINSTANCE {
    unsafe { GetModuleHandleW(None).map(|m| HINSTANCE(m.0)).unwrap_or_default() }
}

pub fn window_rect(h: HWND) -> RECT {
    let mut r = RECT::default();
    unsafe { GetWindowRect(h, &mut r).ok() };
    r
}

pub fn client_rect(h: HWND) -> RECT {
    let mut r = RECT::default();
    unsafe { GetClientRect(h, &mut r).ok() };
    r
}

pub fn work_area(r: &RECT) -> RECT {
    let mut mi = MONITORINFO { cbSize: size_of::<MONITORINFO>() as u32, ..Default::default() };
    let _ = unsafe { GetMonitorInfoW(MonitorFromRect(r, MONITOR_DEFAULTTONEAREST), &mut mi) };
    mi.rcWork
}

pub fn work_area_at((x, y): (i32, i32)) -> RECT {
    work_area(&RECT { left: x, top: y, right: x + 1, bottom: y + 1 })
}

pub fn wheel(wp: WPARAM) -> i32 {
    (wp.0 >> 16) as i16 as i32
}

pub fn typed(wp: WPARAM) -> Option<char> {
    (wp.0 >= 0x20 && wp.0 != 0x7F).then(|| char::from_u32(wp.0 as u32)).flatten()
}

pub fn scale(h: HWND, v: i32) -> i32 {
    v * unsafe { GetDpiForWindow(h) }.max(96) as i32 / 96
}

pub fn until_nul(buf: &[u16]) -> &[u16] {
    &buf[..buf.iter().position(|&c| c == 0).unwrap_or(buf.len())]
}

pub fn unscale(h: HWND, v: i32) -> i32 {
    v * 96 / scale(h, 96)
}

pub const WM_MOUSELEAVE: u32 = 0x02A3;

pub fn xy(lp: LPARAM) -> (i32, i32) {
    (lp.0 as i16 as i32, (lp.0 >> 16) as i16 as i32)
}

fn track(h: HWND, flags: TRACKMOUSEEVENT_FLAGS) {
    let mut tme = TRACKMOUSEEVENT { cbSize: size_of::<TRACKMOUSEEVENT>() as u32, dwFlags: flags, hwndTrack: h, dwHoverTime: 0 };
    let _ = unsafe { TrackMouseEvent(&mut tme) };
}

pub fn track_leave(h: HWND) {
    track(h, TME_LEAVE);
}

pub fn track_nc_leave(h: HWND) {
    track(h, TME_LEAVE | TME_NONCLIENT);
}

pub fn cursor_pos() -> (i32, i32) {
    let mut p = POINT::default();
    let _ = unsafe { GetCursorPos(&mut p) };
    (p.x, p.y)
}

pub fn key_down(k: VIRTUAL_KEY) -> bool {
    (unsafe { GetKeyState(k.0 as i32) }) < 0
}

pub fn held(k: VIRTUAL_KEY) -> bool {
    (unsafe { GetAsyncKeyState(k.0 as i32) }) < 0
}

pub fn buttons_down() -> bool {
    [VK_LBUTTON, VK_RBUTTON].into_iter().any(held)
}

fn qpc_ms(ticks: i64) -> f64 {
    let mut freq = 0i64;
    let _ = unsafe { QueryPerformanceFrequency(&mut freq) };
    ticks as f64 * 1000. / freq.max(1) as f64
}

pub fn now_ms() -> f64 {
    let mut t = 0i64;
    let _ = unsafe { QueryPerformanceCounter(&mut t) };
    qpc_ms(t)
}

pub fn allow(h: HWND, messages: &[u32]) {
    if !elevated() {
        return;
    }
    for &m in messages {
        let _ = unsafe { ChangeWindowMessageFilterEx(h, m, MSGFLT_ALLOW, None) };
    }
}

pub fn class_of(h: HWND) -> String {
    let mut buf = [0u16; 64];
    let n = unsafe { GetClassNameW(h, &mut buf) } as usize;
    String::from_utf16_lossy(&buf[..n])
}

pub fn is_desktop(h: HWND) -> bool {
    matches!(class_of(h).as_str(), "Progman" | "WorkerW")
}

pub fn root_at((x, y): (i32, i32)) -> HWND {
    unsafe { GetAncestor(WindowFromPoint(POINT { x, y }), GA_ROOT) }
}

pub fn desktop_at(p: (i32, i32)) -> bool {
    is_desktop(root_at(p))
}

pub fn stamp(seconds: bool) -> String {
    let t = unsafe { windows::Win32::System::SystemInformation::GetLocalTime() };
    let day = format!("{:04}-{:02}-{:02} {:02}:{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    if seconds { format!("{day}:{:02}", t.wSecond) } else { day }
}

pub fn sys_scale(v: i32) -> i32 {
    v * unsafe { GetDpiForSystem() }.max(96) as i32 / 96
}

pub fn scale_at((x, y): (i32, i32), v: i32) -> i32 {
    let m = unsafe { MonitorFromRect(&RECT { left: x, top: y, right: x + 1, bottom: y + 1 }, MONITOR_DEFAULTTONEAREST) };
    let (mut dx, mut dy) = (0, 0);
    let dpi = if unsafe { GetDpiForMonitor(m, MDT_EFFECTIVE_DPI, &mut dx, &mut dy) }.is_ok() { dx } else { unsafe { GetDpiForSystem() } };
    v * dpi.max(96) as i32 / 96
}

pub fn register(class: PCWSTR, proc: WNDPROC) {
    register_with(class, proc, HBRUSH::default());
}

pub fn register_with(class: PCWSTR, proc: WNDPROC, brush: HBRUSH) {
    let wc = WNDCLASSW {
        style: CS_DBLCLKS,
        lpfnWndProc: proc,
        hInstance: inst(),
        lpszClassName: class,
        hCursor: unsafe { LoadCursorW(None, IDC_ARROW).unwrap_or_default() },
        hbrBackground: brush,
        ..Default::default()
    };
    unsafe { RegisterClassW(&wc) };
}

pub fn progman() -> Option<HWND> {
    unsafe { FindWindowW(w!("Progman"), None) }.ok()
}

pub fn desk_view() -> Option<(HWND, HWND)> {
    let view = |h: HWND| unsafe { FindWindowExW(Some(h), None, w!("SHELLDLL_DefView"), None) }.ok().map(|v| (h, v));
    let progman = progman()?;
    let mut worker = None;
    view(progman).or_else(|| {
        loop {
            let h = unsafe { FindWindowExW(None, worker, w!("WorkerW"), None) }.ok()?;
            if let Some(found) = view(h) {
                return Some(found);
            }
            worker = Some(h);
        }
    })
}

pub fn desk_host() -> Option<HWND> {
    match desk_view() {
        Some((h, _)) if unsafe { IsWindowVisible(h) }.as_bool() => Some(h),
        _ => progman(),
    }
}
