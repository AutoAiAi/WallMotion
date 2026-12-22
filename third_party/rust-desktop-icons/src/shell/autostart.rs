use super::{
    reg::{reg_bytes, reg_delete, reg_set},
    task,
};
use crate::domain::autostart::disabled;
use std::env;
use windows::Win32::System::Registry::{RRF_RT_REG_BINARY, RRF_RT_REG_SZ};

pub const RUN: &str = r"Software\Microsoft\Windows\CurrentVersion\Run";
const APPROVED: &str = r"Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run";
const NAME: &str = "RustDesktopIcons";

fn in_run() -> bool {
    reg_bytes(RUN, NAME, RRF_RT_REG_SZ).is_some()
}

fn leave_run() {
    reg_delete(RUN, NAME);
    reg_delete(APPROVED, NAME);
}

pub fn set_autostart(on: bool) -> bool {
    if cfg!(debug_assertions) {
        return true;
    }
    let exe = env::current_exe().ok();
    if !on {
        let gone = task::delete();
        leave_run();
        return gone && !in_run();
    }
    if exe.as_deref().is_some_and(task::register) {
        leave_run();
        return true;
    }
    if let Some(exe) = exe {
        let _ = reg_set(RUN, NAME, &format!("\"{}\"", exe.display()));
        reg_delete(APPROVED, NAME);
    }
    in_run()
}

pub fn sync_autostart(on: bool) -> bool {
    if cfg!(debug_assertions) {
        return on;
    }
    let off = reg_bytes(APPROVED, NAME, RRF_RT_REG_BINARY).is_some_and(|b| disabled(&b));
    if !on || off {
        set_autostart(false);
        return false;
    }
    let registered = env::current_exe().is_ok_and(|exe| task::points_to(&exe));
    if registered {
        leave_run();
    }
    let kept = still_on(registered, || set_autostart(true));
    if !kept {
        crate::report::log("start with Windows could not be registered again: the setting is turned off");
    }
    kept
}

fn still_on(registered: bool, register: impl FnOnce() -> bool) -> bool {
    registered || register()
}

#[cfg(test)]
#[test]
fn start_with_windows_reads_off_when_it_cannot_be_registered_again() {
    assert!(!still_on(false, || false), "the setting shows the truth instead of a dead entry");
    assert!(still_on(false, || true) && still_on(true, || panic!("an existing task is not registered again")));
}
