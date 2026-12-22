use crate::{
    domain::flight::{Flight, Next, WAIT_MS},
    report,
    shell::hide::listview,
    store, tray,
    win::now_ms,
};
use rdi_hook::{
    exit::{Watch, watch},
    heard,
    map::Map,
    post,
    shared::*,
};
use std::{cell::RefCell, ffi::c_void, path::PathBuf};
use windows::{
    Win32::{
        Foundation::{HWND, LPARAM, LRESULT, WPARAM},
        System::LibraryLoader::{GetProcAddress, LoadLibraryW},
        UI::WindowsAndMessaging::*,
    },
    core::{HSTRING, s},
};

pub use rdi_hook::reply;

type Proc = unsafe extern "system" fn(i32, WPARAM, LPARAM) -> LRESULT;

const GIVE_UP: u32 = 10;

static DLL: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/rdi_hook.dll"));

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Push {
    Done(usize),
    Pending,
    Absent,
    Failed,
}

struct Hook {
    handle: HHOOK,
    view: isize,
    _explorer: Option<Watch>,
    _dll: std::fs::File,
}

impl Drop for Hook {
    fn drop(&mut self) {
        let _ = unsafe { UnhookWindowsHookEx(self.handle) };
    }
}

struct State {
    map: Map,
    hook: Option<Hook>,
    flight: Flight,
    fit: usize,
    stuck: bool,
    clearing: Option<(u32, u64, u32)>,
}

thread_local! {
    static SAID: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
    static FAILED_ONCE: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
    static STATE: RefCell<Option<State>> = const { RefCell::new(None) };
}

fn defview() -> Option<HWND> {
    unsafe { GetParent(listview()?).ok() }
}

unsafe extern "system" fn gone(_: *mut c_void, _: bool) {
    super::keeper::wake();
}

fn explorer(view: HWND) -> Option<(u32, u32)> {
    let (mut pid, mut shell) = (0, 0);
    let tid = unsafe { GetWindowThreadProcessId(view, Some(&mut pid)) };
    unsafe { GetWindowThreadProcessId(GetShellWindow(), Some(&mut shell)) };
    (tid != 0 && pid != 0 && pid == shell).then_some((tid, pid))
}

fn hook(view: HWND) -> Option<Hook> {
    let (tid, pid) = explorer(view)?;
    unsafe {
        let (path, dll) = super::dll::ensure(&store::root().join("hook"), DLL)?;
        let m = LoadLibraryW(&HSTRING::from(path.as_os_str())).ok()?;
        let call = GetProcAddress(m, s!("rdi_get_msg"))?;
        let proc: HOOKPROC = Some(std::mem::transmute::<unsafe extern "system" fn() -> isize, Proc>(call));
        let handle = SetWindowsHookExW(WH_GETMESSAGE, proc, Some(m.into()), tid).ok()?;
        Some(Hook { handle, view: view.0 as isize, _explorer: watch(pid, Some(gone)), _dll: dll })
    }
}

fn session(view: HWND) -> Option<State> {
    let mut s = match STATE.take() {
        Some(s) => s,
        None => {
            State { map: Map::create(std::process::id())?, hook: None, flight: Flight::default(), fit: 0, stuck: false, clearing: None }
        }
    };
    if s.hook.as_ref().is_some_and(|h| h.view != view.0 as isize) {
        s.hook = None;
        s.flight = Flight::default();
    }
    Some(s)
}

impl State {
    fn send(&mut self, view: HWND, keys: Vec<String>, now: u64) -> Push {
        if self.hook.is_none() {
            self.hook = hook(view);
        }
        if cfg!(debug_assertions) && std::env::var_os("RDI_HOOK_FAIL_ONCE").is_some() && !FAILED_ONCE.replace(true) {
            self.flight.fail(now);
            return Push::Failed;
        }
        if self.hook.is_none() {
            report::log("cannot load the desktop hook");
            self.flight.fail(now);
            return Push::Failed;
        }
        (self.stuck, self.clearing) = (false, None);
        self.fit = self.map.write(&keys);
        if self.fit < keys.len() {
            report::log(&format!("desktop hook: {} pinned items do not fit in its list, they stay stacked", keys.len() - self.fit));
        }
        self.map.set(TRAY, tray::hwnd().map_or(0, |h| h.0 as isize as u32));
        match post(view, &self.map) {
            Some(before) => {
                self.flight.sending(keys, before, now);
                Push::Pending
            }
            None => {
                self.flight.fail(now);
                Push::Failed
            }
        }
    }

    fn push(&mut self, view: HWND, keys: Vec<String>) -> Push {
        let now = now_ms() as u64;
        let passes = self.flight.before().map_or(self.map.get(ASK), |b| heard(&self.map, b));
        match self.flight.next(&keys, passes, self.map.get(STAGE) == DONE, now) {
            Next::Wait => Push::Pending,
            Next::Done => Push::Done(self.fit),
            Next::Failed => Push::Failed,
            Next::Broke => {
                report::log(&format!("desktop hook failed at stage {} ({} errors)", self.map.get(STAGE), self.map.get(ERRORS)));
                Push::Failed
            }
            Next::Send => self.send(view, keys, now),
        }
    }
}

pub fn retry_due() -> bool {
    STATE.with_borrow(|s| s.as_ref().is_some_and(|s| s.flight.due(now_ms() as u64)))
}

pub fn same_view() -> bool {
    let Some(view) = defview() else { return false };
    STATE.with_borrow(|s| s.as_ref().and_then(|s| s.hook.as_ref()).is_some_and(|h| h.view == view.0 as isize))
}

fn hookable(elevated: bool, explorer_elevated: bool, forced_off: bool) -> bool {
    !forced_off && (!elevated || explorer_elevated)
}

pub fn push(paths: &[PathBuf]) -> Push {
    let off = cfg!(debug_assertions) && std::env::var_os("RDI_NO_HOOK").is_some();
    let Some(view) = defview() else { return Push::Absent };
    let mut pid = 0;
    unsafe { GetWindowThreadProcessId(view, Some(&mut pid)) };
    let explorer = !crate::win::elevated() || crate::win::elevated_pid(pid).unwrap_or(false);
    if !hookable(crate::win::elevated(), explorer, off) {
        if !off && !SAID.replace(true) {
            report::log("running as administrator while Explorer is not: Explorer cannot reach the hook, pinned icons are stacked instead");
        }
        return Push::Failed;
    }
    let Some(mut s) = session(view) else { return Push::Failed };
    let r = s.push(view, paths.iter().map(|p| key(&p.to_string_lossy())).collect());
    STATE.set(Some(s));
    r
}

pub fn stop() -> bool {
    let Some(mut s) = STATE.take() else { return true };
    let Some(view) = s.hook.as_ref().map(|h| HWND(h.view as _)).filter(|v| unsafe { IsWindow(Some(*v)) }.as_bool()) else { return true };
    let now = now_ms() as u64;
    match s.clearing {
        Some((before, _, _)) if heard(&s.map, before) != before => return true,
        Some((_, at, _)) if now < at + WAIT_MS => {}
        Some((_, _, tries)) if tries >= GIVE_UP => {
            report::log("desktop hook never answered while showing the pinned items again, unhooked");
            return true;
        }
        _ => {
            let tries = s.clearing.map_or(0, |c| c.2) + 1;
            s.map.write::<&str>(&[]);
            s.map.set(TRAY, tray::hwnd().map_or(0, |h| h.0 as isize as u32));
            match post(view, &s.map) {
                Some(before) => s.clearing = Some((before, now, tries)),
                None if !std::mem::replace(&mut s.stuck, true) => {
                    report::log("desktop hook: cannot ask Explorer to show the pinned items again")
                }
                None => {}
            }
        }
    }
    STATE.set(Some(s));
    false
}

#[cfg(test)]
mod tests {
    #[test]
    fn an_elevated_app_does_not_wait_for_a_hook_explorer_cannot_reach() {
        assert!(super::hookable(false, false, false));
        assert!(!super::hookable(true, false, false), "an elevated section is closed to a medium-integrity Explorer");
        assert!(super::hookable(true, true, false), "an elevated Explorer (UAC off) reaches it");
        assert!(!super::hookable(false, false, true));
    }
}
