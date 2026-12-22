mod dblclick;
pub mod desks;
pub mod hotkeys;
mod overlay;
pub mod privacy;

use crate::{app::with, fence, keep, search, shell::hide::listview, store, tray, win::typed};
use std::{
    cell::Cell,
    sync::atomic::{AtomicBool, Ordering::SeqCst},
};
use windows::Win32::{
    Foundation::{HWND, LPARAM, WPARAM},
    System::Threading::GetCurrentProcessId,
    UI::{Input::KeyboardAndMouse::VK_ESCAPE, WindowsAndMessaging::*},
};

pub use dblclick::sync as sync_dblclick;
pub use overlay::register_class;

const PEEK_TIMER: usize = tray::timers::PEEK;

static HIDDEN: AtomicBool = AtomicBool::new(false);
static DESK: AtomicBool = AtomicBool::new(false);

thread_local! {
    static PEEKING: Cell<bool> = const { Cell::new(false) };
}

pub fn peeking() -> bool {
    PEEKING.get()
}

fn show_all(show: bool) {
    let cmd = if show { SW_SHOWNOACTIVATE } else { SW_HIDE };
    for h in fence::hwnds().into_iter().filter(|h| !show || desks::shown(*h)) {
        let _ = unsafe { ShowWindow(h, cmd) };
    }
    if show {
        return show_list();
    }
    let visible = |lv: &HWND| unsafe { IsWindowVisible(*lv) }.as_bool();
    if let Some(lv) = listview().filter(|lv| with(|a| a.cfg.hide_desktop).unwrap_or(true) && keep::live() && visible(lv)) {
        if let Err(e) = std::fs::write(marker(), b"") {
            return crate::report::log(&format!("desktop icons left visible: cannot write the marker ({e})"));
        }
        DESK.store(true, SeqCst);
        let _ = unsafe { ShowWindowAsync(lv, SW_HIDE) };
    }
}

fn marker() -> std::path::PathBuf {
    store::root().join("icons.hidden")
}

fn show_list() {
    if !DESK.swap(false, SeqCst) {
        return;
    }
    if let Some(lv) = listview().filter(|_| keep::live()) {
        let _ = unsafe { ShowWindowAsync(lv, SW_SHOWNA) };
    }
    let _ = std::fs::remove_file(marker());
}

pub fn reveal() {
    if HIDDEN.swap(false, SeqCst) {
        show_all(true);
    }
}

fn hide() {
    end_peek();
    crate::fence::commit_edits();
    HIDDEN.store(true, SeqCst);
    show_all(false);
}

pub(super) fn ours(h: HWND) -> bool {
    let mut pid = 0;
    unsafe { GetWindowThreadProcessId(h, Some(&mut pid)) };
    pid == unsafe { GetCurrentProcessId() }
}

fn timer(on: bool) {
    tray::timers::set(PEEK_TIMER, on.then_some(250));
}

pub fn toggle_peek() {
    reveal();
    if peeking() {
        return end_peek();
    }
    PEEKING.set(true);
    overlay::show();
    let fences: Vec<HWND> = fence::hwnds().into_iter().filter(|h| desks::shown(*h)).collect();
    fences.iter().for_each(|h| fence::raise(*h, true));
    if let Some(h) = fences.first() {
        let _ = unsafe { SetForegroundWindow(*h) };
    }
    timer(true);
    masked_again();
}

fn masked_again() {
    if with(|a| a.cfg.privacy.on) == Some(true) {
        fence::redraw_all();
    }
}

pub fn end_peek() {
    if !PEEKING.replace(false) {
        return;
    }
    timer(false);
    overlay::hide();
    search::close();
    fence::hwnds().into_iter().for_each(|h| fence::raise(h, false));
    masked_again();
}

pub fn key(msg: &MSG) -> bool {
    if !peeking() || !fence::hwnds().contains(&msg.hwnd) || fence::writing(msg.hwnd) {
        return false;
    }
    match msg.message {
        WM_KEYDOWN if msg.wParam.0 as u16 == VK_ESCAPE.0 => end_peek(),
        WM_CHAR if typed(msg.wParam).is_some() => search::open(typed(msg.wParam)),
        _ => return false,
    }
    true
}

pub fn message(m: u32, wp: WPARAM, lp: LPARAM) -> bool {
    match m {
        WM_HOTKEY => hotkeys::fired(wp.0 as i32),
        WM_TIMER if wp.0 == PEEK_TIMER => {
            let fg = unsafe { GetForegroundWindow() };
            if !fg.is_invalid() && !ours(fg) {
                end_peek();
            }
        }
        dblclick::WM_DESKDBL if wp.0 == 1 => dblclick::failed(lp),
        dblclick::WM_DESKDBL => dblclick::received(lp),
        WM_POWERBROADCAST if wp.0 as u32 == PBT_APMRESUMEAUTOMATIC => dblclick::restart(),
        WM_TIMER if wp.0 == dblclick::TIMER => dblclick::check(),
        WM_TIMER if wp.0 == desks::TIMER => desks::poll(),
        desks::WM_DESKS => desks::woke(wp),
        _ => return false,
    }
    true
}

pub fn toggle_hidden() {
    if hidden() { reveal() } else { hide() }
}

pub fn hidden() -> bool {
    HIDDEN.load(SeqCst)
}

pub fn rehide() {
    if hidden() {
        show_all(false);
    }
}

pub fn rescue() {
    show_list();
}

pub fn recover() {
    if !hidden() && marker().exists() {
        DESK.store(true, SeqCst);
        show_list();
    }
}

pub fn shutdown() {
    end_peek();
    reveal();
    dblclick::stop();
}
