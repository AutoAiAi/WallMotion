mod layouts;
pub mod timers;
pub mod updates;

use crate::{
    app::{new_fence, new_portal, reopen, save_now, screens, with},
    i18n::T,
    keep,
    layered::glyph as g,
    prefs, report, rules, search, settings, visibility,
    win::*,
};
use windows::{
    Win32::{
        Foundation::*,
        UI::{Shell::*, WindowsAndMessaging::*},
    },
    core::*,
};

const WM_TRAY: u32 = WM_APP + 1;
const WM_ASK: u32 = WM_APP + 3;
const CLASS: PCWSTR = if cfg!(debug_assertions) { w!("RustDesktopIcons.Tray.dev") } else { w!("RustDesktopIcons.Tray") };
const URL: &str = "https://github.com/Flybrow/rust-desktop-icons";

pub fn hwnd() -> Option<HWND> {
    unsafe { FindWindowW(CLASS, None) }.ok()
}

#[derive(Clone, Copy)]
pub enum Ask {
    Settings,
    Fence,
    Portal,
}

impl Ask {
    pub fn from(new: bool, portal: bool) -> Self {
        if portal {
            Ask::Portal
        } else if new {
            Ask::Fence
        } else {
            Ask::Settings
        }
    }
}

pub fn request(ask: Ask) {
    if let Some(h) = hwnd() {
        let mut pid = 0;
        unsafe {
            GetWindowThreadProcessId(h, Some(&mut pid));
            let _ = AllowSetForegroundWindow(pid);
            let _ = PostMessageW(Some(h), WM_ASK, WPARAM(ask as usize), LPARAM(0));
        }
    }
}

pub fn launch(h: HWND, ask: Ask) {
    match ask {
        Ask::Settings => {}
        Ask::Fence => new_fence(),
        Ask::Portal => new_portal(h),
    }
}

pub fn create() -> Option<HWND> {
    register(CLASS, Some(proc));
    let h =
        unsafe { CreateWindowExW(WINDOW_EX_STYLE(0), CLASS, PCWSTR::null(), WS_POPUP, 0, 0, 0, 0, None, None, Some(inst()), None).ok()? };
    allow(h, &[WM_ASK, WM_TRAY, crate::keep::reply(), rules::WM_DESK]);
    Some(h)
}

thread_local! {
    static MISSED: std::cell::Cell<u32> = const { std::cell::Cell::new(0) };
}

pub fn add_icon(h: HWND) {
    let shown = icon(h, NIM_ADD) || icon(h, NIM_MODIFY);
    let missed = if shown { 0 } else { MISSED.get() + 1 };
    MISSED.set(missed);
    if noted(missed) {
        report::log(&format!("tray icon not added yet ({missed} tries), retrying"));
    }
    timers::set(timers::ICON, (!shown).then_some(2000));
}

fn noted(missed: u32) -> bool {
    missed.is_power_of_two()
}

pub fn icon(h: HWND, op: NOTIFY_ICON_MESSAGE) -> bool {
    unsafe {
        let size = GetSystemMetrics(SM_CXSMICON);
        let icon = LoadImageW(Some(inst()), PCWSTR(1 as _), IMAGE_ICON, size, size, LR_DEFAULTCOLOR | LR_SHARED)
            .map(|i| HICON(i.0))
            .unwrap_or_default();
        let mut nid = NOTIFYICONDATAW {
            cbSize: size_of::<NOTIFYICONDATAW>() as u32,
            hWnd: h,
            uID: 1,
            uFlags: NIF_ICON | NIF_MESSAGE | NIF_TIP,
            uCallbackMessage: WM_TRAY,
            hIcon: icon,
            ..Default::default()
        };
        for (d, s) in nid.szTip.iter_mut().zip("Rust Desktop Icons".encode_utf16()) {
            *d = s;
        }
        Shell_NotifyIconW(op, &nid).as_bool()
    }
}

unsafe extern "system" fn proc(h: HWND, m: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    match m {
        WM_TRAY if lp.0 as u32 == WM_RBUTTONUP => crate::undo::step(|| menu_at(h)),
        WM_TRAY if lp.0 as u32 == WM_LBUTTONDBLCLK => settings::open(),
        WM_ASK => match wp.0 {
            1 => crate::undo::step(|| launch(h, Ask::Fence)),
            2 => crate::undo::step(|| launch(h, Ask::Portal)),
            _ => settings::open(),
        },
        WM_QUERYENDSESSION => return LRESULT(1),
        WM_ENDSESSION if wp.0 != 0 => {
            crate::fence::commit_edits();
            crate::keep::drain();
            visibility::shutdown();
            crate::keep::shutdown();
            save_now();
            quit("closed by Windows (session end or installer)")
        }
        WM_CLOSE => quit("closed on request"),
        rules::WM_DESK => rules::changed(),
        WM_TIMER if wp.0 == rules::TIMER => rules::run(true, false),
        WM_TIMER if wp.0 == rules::age::TIMER => rules::age::run(),
        keep::WM_KEEP => keep::finish(lp),
        WM_DISPLAYCHANGE => screens::changed(),
        WM_SETTINGCHANGE if wp.0 as u32 == SPI_SETDESKWALLPAPER.0 => crate::fence::wallpaper_changed(),
        WM_SETTINGCHANGE if crate::app::theme::changed(lp) => crate::app::theme::apply(true),
        WM_TIMER if wp.0 == screens::TIMER => screens::settled(),
        WM_TIMER if wp.0 == keep::TICK => keep::tick(),
        WM_TIMER if wp.0 == keep::SOON => keep::apply(),
        updates::WM_UPDATE => updates::received(lp),
        _ if m == keep::reply() => keep::apply(),
        _ if visibility::message(m, wp, lp) => {}
        WM_TIMER if wp.0 == timers::ICON => add_icon(h),
        WM_TIMER if wp.0 == crate::fence::ADOPT => crate::fence::adopt(),
        _ if with(|a| a.taskbar) == Some(m) => {
            add_icon(h);
            rules::bind(h);
            reopen();
            keep::apply();
        }
        _ => return unsafe { DefWindowProcW(h, m, wp, lp) },
    }
    LRESULT(0)
}

fn menu_at(h: HWND) {
    let Some((m, rtl)) = with(|a| {
        let m = menu();
        if crate::undo::available() {
            a.entry(m, 9, T::Undo, false, g::UNDO);
            separator(m);
        }
        a.entry(m, 1, T::NewFence, false, g::ADD);
        a.entry(m, 11, T::NewPortalFence, false, g::PORTAL);
        a.entry(m, 12, T::NewNote, false, g::NOTE);
        a.entry(m, 8, T::Search, false, g::SEARCH);
        a.entry(m, 7, T::Settings, false, g::SETTINGS);
        layouts::submenu(a, m);
        separator(m);
        let l = prefs::lang_menu(a);
        a.sub(m, T::Language, l, g::GLOBE);
        a.entry(m, 10, T::PrivacyOn, a.cfg.privacy.on, g::HIDE);
        a.entry(m, 2, T::Autostart, a.cfg.autostart, g::POWER);
        a.entry(m, 3, T::AutoUpdate, a.cfg.auto_update, g::SYNC);
        a.entry(m, 4, T::CheckUpdates, false, g::REFRESH);
        a.entry(m, 5, T::About, false, g::INFO);
        separator(m);
        a.entry(m, 6, T::Quit, false, g::CLOSE);
        (m, a.rtl())
    }) else {
        return;
    };
    match crate::layered::menu::track(h, m, cursor_pos(), rtl) {
        1 => new_fence(),
        11 => crate::app::new_portal(h),
        12 => crate::app::new_note(),
        10 => settings::private(|p| p.on ^= true),
        9 => crate::undo::undo(),
        2 => prefs::toggle_autostart(),
        3 => prefs::toggle_auto_update(),
        4 => updates::check_now(h),
        5 => {
            let text = format!("Rust Desktop Icons {}\nMIT License\n{URL}", env!("CARGO_PKG_VERSION"));
            let _ = rtl;
            report::show(&text, crate::message::Kind::Info, false);
        }
        6 => quit("closed from the tray menu"),
        7 => settings::open(),
        8 => search::open(None),
        n if layouts::handle(n) => {}
        n => {
            prefs::set_lang(n);
        }
    }
    settings::refresh();
}

fn quit(reason: &str) {
    report::log(reason);
    crate::perf::flush();
    unsafe { PostQuitMessage(0) }
}

#[cfg(test)]
#[test]
fn a_missing_tray_logs_less_and_less_often() {
    assert_eq!((1..=1800).filter(|n| noted(*n)).count(), 11, "an hour of retries every 2 s writes 11 lines, not 1800");
    assert!(!noted(0));
}
