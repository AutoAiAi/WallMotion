pub mod exit;
mod filter;
mod guard;
pub mod map;
pub mod shared;
mod view;

use map::Map;
use shared::*;
use std::{
    sync::{
        Mutex, OnceLock,
        atomic::{AtomicU32, Ordering::SeqCst},
    },
    thread,
    time::{Duration, Instant},
};
use windows::{
    Win32::{
        Foundation::{HWND, LPARAM, LRESULT, WPARAM},
        UI::WindowsAndMessaging::*,
    },
    core::HSTRING,
};

static PID: AtomicU32 = AtomicU32::new(0);
static HIDDEN: Mutex<Vec<String>> = Mutex::new(Vec::new());

fn registered(cell: &OnceLock<u32>, name: &str) -> u32 {
    *cell.get_or_init(|| unsafe { RegisterWindowMessageW(&HSTRING::from(name)) })
}

pub fn message() -> u32 {
    static M: OnceLock<u32> = OnceLock::new();
    registered(&M, MESSAGE)
}

pub fn reply() -> u32 {
    static M: OnceLock<u32> = OnceLock::new();
    registered(&M, REPLY)
}

fn ask(map: &Map) -> u32 {
    let before = map.get(ASK);
    map.set(ASK, before.wrapping_add(1));
    map.set(STAGE, 0);
    before
}

pub fn post(view: HWND, map: &Map) -> Option<u32> {
    let before = ask(map);
    unsafe { PostMessageW(Some(view), message(), WPARAM(std::process::id() as usize), LPARAM(0)) }.ok()?;
    Some(before)
}

pub fn heard(map: &Map, before: u32) -> u32 {
    let mine = before.wrapping_add(1);
    if map.get(ANSWER) == mine { mine } else { before }
}

fn answer(map: &Map, ask: u32) {
    map.bump(PASSES, 1);
    map.set(ANSWER, ask);
}

pub fn wait(map: &Map, before: u32, timeout: Duration) -> bool {
    let t = Instant::now();
    while heard(map, before) == before && t.elapsed() < timeout {
        thread::sleep(Duration::from_millis(2));
    }
    heard(map, before) != before && map.get(STAGE) == DONE
}

pub fn command(view: HWND, map: &Map, timeout: Duration) -> bool {
    post(view, map).is_some_and(|before| wait(map, before, timeout))
}

fn run(defview: HWND) {
    let pid = PID.load(SeqCst);
    let Some(map) = Map::open(pid) else { return };
    let (t, asked) = (Instant::now(), map.get(ASK));
    if !guard::pin() {
        map.set(STAGE, NOT_PINNED);
    } else if !guard::watch(pid) {
        map.set(STAGE, NOT_WATCHED);
    } else {
        let ok = HIDDEN.try_lock().ok().and_then(|mut hidden| view::pass(defview, &map, &mut hidden));
        if ok.is_none() {
            map.bump(ERRORS, 1);
        }
    }
    map.set(MICROS, t.elapsed().as_micros() as u32);
    answer(&map, asked);
    let tray = map.get(TRAY);
    if tray != 0 {
        let _ = unsafe { PostMessageW(Some(HWND(tray as i32 as isize as _)), reply(), WPARAM(0), LPARAM(0)) };
    }
}

/// # Safety
/// WH_GETMESSAGE hook procedure, called by Windows only.
#[unsafe(no_mangle)]
pub unsafe extern "system" fn rdi_get_msg(code: i32, w: WPARAM, l: LPARAM) -> LRESULT {
    if code == HC_ACTION as i32
        && w.0 == PM_REMOVE.0 as usize
        && let Some(m) = (l.0 as *const MSG).as_ref().filter(|m| m.message == message() && m.wParam.0 != 0)
    {
        if PID.swap(m.wParam.0 as u32, SeqCst) != m.wParam.0 as u32
            && let Ok(mut hidden) = HIDDEN.try_lock()
        {
            hidden.clear();
        }
        run(m.hwnd);
    }
    CallNextHookEx(None, code, w, l)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wait_needs_a_new_pass_that_finished() {
        let map = Map::create(u32::MAX - 1).unwrap();
        map.set(STAGE, DONE);
        assert!(!wait(&map, map.get(ASK), Duration::from_millis(20)), "a stale DONE is not an answer");
        let before = ask(&map);
        map.set(STAGE, 3);
        answer(&map, before + 1);
        assert!(!wait(&map, before, Duration::from_millis(20)), "a pass that stopped early failed");
        let before = ask(&map);
        let t = thread::spawn(move || {
            let open = Map::open(u32::MAX - 1).unwrap();
            thread::sleep(Duration::from_millis(30));
            open.set(STAGE, DONE);
            answer(&open, before + 1);
        });
        assert!(wait(&map, before, Duration::from_secs(5)));
        t.join().unwrap();
        assert_ne!(message(), reply());
        assert!(message() >= 0xC000);
    }

    #[test]
    fn a_late_answer_to_an_older_request_is_not_taken_for_the_new_one() {
        let map = Map::create(u32::MAX - 6).unwrap();
        let old = ask(&map);
        let late = map.get(ASK);
        let now = ask(&map);
        map.set(STAGE, DONE);
        answer(&map, late);
        assert!(!wait(&map, now, Duration::from_millis(20)), "the slow pass answered the request before");
        answer(&map, map.get(ASK));
        assert!(wait(&map, now, Duration::from_millis(20)) && old != now);
    }
}
