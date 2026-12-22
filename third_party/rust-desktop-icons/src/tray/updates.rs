use crate::{
    app::{text as t, with},
    dialog::{self, Button, Spec},
    i18n::T,
    report,
    update::{self, Release, permille},
};
use std::{
    cell::RefCell,
    sync::{
        Mutex,
        atomic::{AtomicBool, AtomicU32, Ordering},
    },
    thread,
    time::Duration,
};
use windows::Win32::{Foundation::*, UI::WindowsAndMessaging::*};

pub const WM_UPDATE: u32 = WM_APP + 2;
static AUTO: AtomicBool = AtomicBool::new(false);
static BUSY: AtomicBool = AtomicBool::new(false);
static ASKED: AtomicBool = AtomicBool::new(false);
static RUNNING: AtomicBool = AtomicBool::new(false);
static GEN: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
static QUEUED: AtomicBool = AtomicBool::new(false);
static INSTALLING: AtomicBool = AtomicBool::new(false);
static CANCELLED: AtomicBool = AtomicBool::new(false);
static LATEST: AtomicU32 = AtomicU32::new(0);
static DISMISSED: Mutex<Option<[u64; 3]>> = Mutex::new(None);

thread_local! {
    static PENDING: RefCell<Option<Release>> = const { RefCell::new(None) };
}

enum Msg {
    Current,
    Failed,
    DownloadFailed,
    Available(Release),
    Progress,
    Installing,
    InstallFailed(u32),
}

fn post(h: isize, m: Msg) {
    crate::mail::post(HWND(h as _), WM_UPDATE, m);
}

pub fn enable(on: bool) {
    AUTO.store(on, Ordering::Relaxed);
}

fn asked(manual: bool) -> bool {
    let asked = ASKED.swap(false, Ordering::AcqRel);
    manual || asked
}

fn rerun(manual: bool) -> bool {
    !manual && ASKED.swap(false, Ordering::AcqRel)
}

fn still_wanted(version: [u64; 3]) -> bool {
    *DISMISSED.lock().unwrap_or_else(|e| e.into_inner()) != Some(version) && AUTO.load(Ordering::Relaxed)
}

fn ignored(m: &Msg) -> bool {
    let (installing, cancelled) = (INSTALLING.load(Ordering::Acquire), CANCELLED.load(Ordering::Acquire));
    match m {
        Msg::Current | Msg::Failed | Msg::Available(_) => installing,
        Msg::Progress | Msg::DownloadFailed => cancelled,
        _ => false,
    }
}

fn check(h: isize, manual: bool) {
    if BUSY.swap(true, Ordering::AcqRel) {
        ASKED.fetch_or(manual, Ordering::AcqRel);
        return;
    }
    let found = update::check();
    let manual = asked(manual);
    let msg = match found {
        Ok(Some(r)) if manual || *DISMISSED.lock().unwrap_or_else(|e| e.into_inner()) != Some(r.version) => Some(Msg::Available(r)),
        Ok(Some(_)) => None,
        Ok(None) => manual.then_some(Msg::Current),
        Err(e) => {
            report::log(&format!("update check: {e}"));
            manual.then_some(Msg::Failed)
        }
    };
    BUSY.store(false, Ordering::Release);
    if rerun(manual) {
        return check(h, true);
    }
    if let Some(m) = msg {
        if let (false, Msg::Available(r)) = (manual, &m) {
            wait_for_user();
            if !still_wanted(r.version) {
                return;
            }
        }
        post(h, m);
    }
}

fn away(state: i32) -> bool {
    matches!(state, 1..=4)
}

fn wait_for_user() {
    use windows::Win32::UI::Shell::SHQueryUserNotificationState;
    for _ in 0..6 * 60 {
        if !unsafe { SHQueryUserNotificationState() }.is_ok_and(|s| away(s.0)) {
            return;
        }
        thread::sleep(Duration::from_secs(60));
    }
}

pub fn spawn(h: HWND) {
    let h = h.0 as isize;
    thread::spawn(move || {
        let fake = cfg!(debug_assertions) && std::env::var_os("RDI_FAKE_VERSION").is_some();
        thread::sleep(Duration::from_secs(if fake { 2 } else { 30 }));
        loop {
            if AUTO.load(Ordering::Relaxed) {
                check(h, false);
            }
            thread::sleep(Duration::from_secs(6 * 3600));
        }
    });
}

pub fn check_now(h: HWND) {
    let h = h.0 as isize;
    thread::spawn(move || check(h, true));
}

fn ok() -> Vec<Button> {
    vec![Button { label: t(T::GotIt), act: dialog::close }]
}

fn notice(body: String) {
    dialog::show(Spec {
        title: "Rust Desktop Icons".into(),
        body,
        buttons: ok(),
        progress: None,
        dismiss: dialog::close,
        notes: vec![],
        badge: None,
    });
}

fn later() {
    if RUNNING.load(Ordering::Acquire) {
        return;
    }
    if INSTALLING.load(Ordering::Acquire) {
        CANCELLED.store(true, Ordering::Release);
    }
    let version = PENDING.with(|p| p.borrow_mut().take().map(|r| r.version));
    *DISMISSED.lock().unwrap_or_else(|e| e.into_inner()) = version;
    dialog::close();
}

fn begin_download() -> u32 {
    CANCELLED.store(false, Ordering::Release);
    GEN.fetch_add(1, Ordering::AcqRel) + 1
}

fn alive(id: u32) -> bool {
    !CANCELLED.load(Ordering::Acquire) && GEN.load(Ordering::Acquire) == id
}

fn install() {
    let (Some(rel), Some(tray)) = (PENDING.with(|p| p.borrow_mut().take()), super::hwnd()) else { return };
    INSTALLING.store(true, Ordering::Release);
    let id = begin_download();
    dialog::progress(Some(0.), t(T::Downloading).replace("{}", "0"));
    let h = tray.0 as isize;
    thread::spawn(move || {
        let step = |done, total| {
            LATEST.store(permille(done, total), Ordering::Release);
            if !QUEUED.swap(true, Ordering::AcqRel) {
                post(h, Msg::Progress);
            }
            alive(id)
        };
        let (path, held) = match update::download(&rel, step) {
            Ok(p) => p,
            Err(_) if !alive(id) => {
                report::log("update download cancelled");
                return INSTALLING.store(GEN.load(Ordering::Acquire) != id, Ordering::Release);
            }
            Err(e) => {
                report::log(&format!("update download: {e}"));
                return post(h, Msg::DownloadFailed);
            }
        };
        if !alive(id) {
            report::log("update download cancelled");
            drop(held);
            if GEN.load(Ordering::Acquire) == id {
                let _ = std::fs::remove_file(&path);
            }
            return INSTALLING.store(GEN.load(Ordering::Acquire) != id, Ordering::Release);
        }
        RUNNING.store(true, Ordering::Release);
        post(h, Msg::Installing);
        let code = update::install(&path).unwrap_or_else(|e| {
            report::log(&format!("msiexec: {e}"));
            0xFFFF
        });
        drop(held);
        RUNNING.store(false, Ordering::Release);
        INSTALLING.store(false, Ordering::Release);
        if !update::installed(code) {
            let _ = std::fs::remove_file(&path);
            post(h, Msg::InstallFailed(code));
        }
    });
}

fn offer(rel: Release) {
    let body = t(T::UpdateVersion).replace("{new}", &rel.label()).replace("{cur}", &update::current());
    let lang = with(|a| crate::i18n::LANGS[a.lang()].0).unwrap_or("en");
    let (notes, badge) = (rel.notes_in(lang).blocks.clone(), Some(rel.label()));
    PENDING.with(|p| *p.borrow_mut() = Some(rel));
    let buttons = vec![Button { label: t(T::Install), act: install }, Button { label: t(T::Later), act: later }];
    dialog::show(Spec { title: t(T::UpdateAvailable), body, buttons, progress: None, dismiss: later, notes, badge });
}

pub fn install_failed(code: u32) {
    report::log(&format!("update install failed ({code})"));
    notice(t(T::ErrInstall).replace("{}", &code.to_string()))
}

pub fn received(lp: LPARAM) {
    let Some(m) = crate::mail::take::<Msg>(lp) else { return };
    if ignored(&m) {
        match m {
            Msg::Progress => QUEUED.store(false, Ordering::Release),
            Msg::DownloadFailed => INSTALLING.store(false, Ordering::Release),
            _ => {}
        }
        return;
    }
    match m {
        Msg::Current => notice(t(T::UpToDate)),
        Msg::Failed => notice(t(T::UpdateFailed)),
        Msg::DownloadFailed => {
            INSTALLING.store(false, Ordering::Release);
            notice(t(T::UpdateDownloadFailed))
        }
        Msg::Available(r) => offer(r),
        Msg::Progress => {
            QUEUED.store(false, Ordering::Release);
            let p = LATEST.load(Ordering::Acquire);
            dialog::progress(Some(p as f32 / 1000.), t(T::Downloading).replace("{}", &(p / 10).to_string()));
        }
        Msg::Installing => dialog::progress(None, t(T::Installing)),
        Msg::InstallFailed(code) => {
            INSTALLING.store(false, Ordering::Release);
            install_failed(code)
        }
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn an_update_offer_waits_while_a_game_or_presentation_is_full_screen() {
        assert!((1..=4).all(super::away) && ![0, 5, 6, 7].into_iter().any(super::away));
    }

    #[test]
    fn the_update_flow_keeps_to_what_the_user_did() {
        use super::*;
        ASKED.store(true, Ordering::Release);
        assert!(asked(true) && !ASKED.load(Ordering::Acquire), "a double click on Check for updates leaves no request behind");
        assert!(!asked(false));
        ASKED.store(true, Ordering::Release);
        assert!(rerun(false) && !ASKED.load(Ordering::Acquire), "a manual check asked during an automatic one gets its own answer");
        assert!(!rerun(true));
        AUTO.store(true, Ordering::Relaxed);
        *DISMISSED.lock().unwrap() = Some([1, 6, 0]);
        assert!(!still_wanted([1, 6, 0]) && still_wanted([1, 7, 0]), "Later during the wait for a game drops the offer");
        AUTO.store(false, Ordering::Relaxed);
        assert!(!still_wanted([1, 7, 0]), "turning automatic updates off drops a waiting offer");
        INSTALLING.store(true, Ordering::Release);
        assert!(ignored(&Msg::Current) && ignored(&Msg::Failed), "no notice replaces the download progress");
        CANCELLED.store(true, Ordering::Release);
        assert!(ignored(&Msg::Progress) && ignored(&Msg::DownloadFailed), "a cancelled download stays closed and quiet");
        RUNNING.store(true, Ordering::Release);
        CANCELLED.store(false, Ordering::Release);
        later();
        assert!(!CANCELLED.load(Ordering::Acquire), "closing the popup while msiexec runs cancels nothing it cannot stop");
        INSTALLING.store(false, Ordering::Release);
        RUNNING.store(false, Ordering::Release);
        assert!(!ignored(&Msg::Current));
        let (first, second) = (begin_download(), begin_download());
        assert!(!alive(first) && alive(second), "a download abandoned earlier stops when a new one starts");
    }
}
