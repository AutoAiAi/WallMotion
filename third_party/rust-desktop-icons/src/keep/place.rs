use super::{live, pin_of, soon};
use crate::{app::change, domain::pins::Pin, rules, shell, store};
use std::path::PathBuf;
use windows::Win32::Foundation::HWND;

fn commit(fence: u64, tab: u64, paths: Vec<PathBuf>) {
    paths.iter().cloned().for_each(rules::ignore);
    let pins: Vec<Pin> = paths.into_iter().map(pin_of).collect();
    change(|c| c.pin(fence, tab, pins));
    soon();
}

pub fn place(paths: &[PathBuf], fence: u64, tab: u64) -> Vec<String> {
    let Some(desk) = shell::desktop() else { return vec!["Desktop".into()] };
    let (mut done, mut errors) = (vec![], vec![]);
    for p in paths {
        let result = if shell::on_desktop(p).is_some() {
            Ok(p.clone())
        } else if store::in_fences(p) {
            store::move_into(p, &desk).map_err(|e| e.to_string())
        } else {
            shell::link_into(p, &desk).map_err(|e| e.to_string())
        };
        match result {
            Ok(dst) => done.push(dst),
            Err(e) => errors.push(format!("{} ({e})", store::name(p))),
        }
    }
    commit(fence, tab, done);
    errors
}

pub fn release(paths: &[PathBuf], at: (i32, i32)) -> (Vec<PathBuf>, Vec<String>) {
    let Some(desk) = shell::desktop() else { return (vec![], vec!["Desktop".into()]) };
    let (mut out, mut errors) = (vec![], vec![]);
    for p in paths.iter().filter(|p| crate::domain::system::Sys::of(p).is_none()) {
        match if shell::on_desktop(p).is_some() { Ok(p.clone()) } else { store::move_into(p, &desk).map_err(|e| e.to_string()) } {
            Ok(d) => out.push(d),
            Err(e) => errors.push(format!("{} ({e})", store::name(p))),
        }
    }
    out.iter().cloned().for_each(rules::ignore);
    change(|c| c.unpin(&out));
    if live() {
        super::keeper::reveal(out.clone(), at);
    }
    (out, errors)
}

pub fn paste(h: HWND, files: &[PathBuf], cut: bool, fence: u64, tab: u64) -> (bool, bool) {
    let Some(desk) = shell::desktop() else { return (false, false) };
    let (local, other): (Vec<PathBuf>, Vec<PathBuf>) = files.iter().cloned().partition(|p| cut && shell::on_desktop(p).is_some());
    let here = !local.is_empty();
    if here {
        commit(fence, tab, local);
    }
    if other.is_empty() {
        return (true, here);
    }
    let mut dests: Vec<PathBuf> = vec![];
    for p in &other {
        let name = p.file_name().unwrap_or_default();
        let dst = store::unique_by(&desk, name, |d| d.exists() || dests.iter().any(|x| x == d));
        dests.push(dst);
    }
    rules::held(|| {
        let ok = shell::transfer_to(h, &other, &dests, cut);
        let arrived: Vec<PathBuf> = dests.into_iter().filter(|d| d.exists()).collect();
        let any = here || !arrived.is_empty();
        commit(fence, tab, arrived);
        (ok, any)
    })
}
