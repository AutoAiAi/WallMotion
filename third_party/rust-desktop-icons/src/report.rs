use crate::{
    app::with,
    i18n::T,
    message::Kind,
    store,
    win::{msgbox, stamp},
};
use std::{fs::OpenOptions, io::Write};
use windows::Win32::{
    Foundation::HWND,
    UI::WindowsAndMessaging::{MB_ICONINFORMATION, MB_ICONWARNING, MB_OK},
};

pub fn rotated(file: &str) -> std::path::PathBuf {
    let dir = store::root();
    let _ = std::fs::create_dir_all(&dir);
    let path = dir.join(file);
    if std::fs::metadata(&path).is_ok_and(|m| m.len() > 1 << 20) {
        let _ = std::fs::rename(&path, dir.join(format!("{file}.old")));
    }
    path
}

fn append(file: &str, msg: &str) {
    if let Ok(mut f) = OpenOptions::new().create(true).append(true).open(rotated(file)) {
        let _ = writeln!(f, "[{}] v{} {msg}", stamp(true), env!("CARGO_PKG_VERSION"));
    }
}

pub fn log(msg: &str) {
    append("errors.log", msg);
}

pub fn confirm(h: HWND, q: T) -> bool {
    let _ = h;
    let Some((q, labels)) = with(|a| (a.t(q).to_string(), vec![a.t(T::Yes).to_string(), a.t(T::No).to_string()])) else { return false };
    crate::message::ask(&q, Kind::Question, labels, 1) == 0
}

pub fn show(text: &str, kind: Kind, rtl: bool) {
    match with(|a| a.t(T::Ok).to_string()) {
        Some(ok) => _ = crate::message::ask(text, kind, vec![ok], 0),
        None => _ = msgbox(None, text, MB_OK | if kind == Kind::Warning { MB_ICONWARNING } else { MB_ICONINFORMATION }, rtl),
    }
}

fn message(k: T, detail: &str) -> (String, bool) {
    with(|a| (a.t(k).replace("{}", detail), a.rtl())).unwrap_or_else(|| (detail.to_string(), false))
}

pub fn alert(k: T, detail: &str) {
    let (text, rtl) = message(k, detail);
    shout(&text, rtl);
}

pub fn cannot_start(name: T, err: &str) {
    let (text, rtl) = with(|a| (a.t(T::CannotStart).replacen("{}", a.t(name), 1).replacen("{}", err, 1), a.rtl())).unwrap_or_default();
    shout(&text, rtl);
}

fn shout(text: &str, rtl: bool) {
    log(text);
    crate::visibility::end_peek();
    show(text, Kind::Warning, rtl);
}

pub fn tell(k: T, detail: &str) {
    let (text, rtl) = message(k, detail);
    crate::visibility::end_peek();
    show(&text, Kind::Info, rtl);
}

pub fn failures(k: T, errors: &[String]) {
    if !errors.is_empty() {
        let mut shown: Vec<String> = errors.iter().take(10).cloned().collect();
        if errors.len() > 10 {
            shown.push(format!("+{}", errors.len() - 10));
        }
        alert(k, &shown.join("\n"));
    }
}

pub fn install_panic_hook() {
    std::panic::set_hook(Box::new(|info| {
        let bt = std::backtrace::Backtrace::force_capture();
        append("crash.log", &format!("{info}\n{bt}"));
        crate::visibility::rescue();
    }));
    unsafe extern "system" fn crashed(e: *const windows::Win32::System::Diagnostics::Debug::EXCEPTION_POINTERS) -> i32 {
        let code = unsafe { e.as_ref().and_then(|e| e.ExceptionRecord.as_ref()).map_or(0, |r| r.ExceptionCode.0) };
        append("crash.log", &format!("unhandled exception 0x{code:08X}"));
        crate::visibility::rescue();
        0
    }
    unsafe { windows::Win32::System::Diagnostics::Debug::SetUnhandledExceptionFilter(Some(crashed)) };
}
