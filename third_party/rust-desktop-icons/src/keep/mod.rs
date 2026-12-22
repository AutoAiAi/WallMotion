mod cloud;
pub mod cover;
mod dll;
mod inject;
mod keeper;
mod migrate;
mod place;

use crate::{
    app::{change, with},
    domain::pins::{GRACE_MS, Listing, Missing, Pin},
    fence, rules, shell,
    win::now_ms,
};
pub use cloud::offer as offer_cloud;
pub use inject::reply;
pub use keeper::{SOON, TICK, apply, restore, shutdown, soon, tick};
pub use migrate::{WM_KEEP, drain, finish, resume, sync};
pub use place::{paste, place, release};
use std::{cell::RefCell, path::PathBuf};

thread_local! {
    static MISSING: RefCell<Missing> = RefCell::new(Missing::default());
}

pub fn live() -> bool {
    !cfg!(debug_assertions) || std::env::var_os("RDI_REAL_DESKTOP").is_some()
}

pub fn on() -> bool {
    with(|a| a.cfg.keep_on_desktop).unwrap_or(false)
}

pub fn pin_of(path: PathBuf) -> Pin {
    Pin { id: shell::file_id(&path), path }
}

pub fn toggle() {
    change(|c| c.keep_on_desktop ^= true);
    sync(true);
    crate::undo::forget();
}

fn listing(known: &std::collections::HashMap<String, u64>) -> Option<Listing> {
    shell::desktop()?;
    let (found, failed) = shell::listed(&shell::desktops()).ok()?;
    if !failed.is_empty() {
        return None;
    }
    let entries = found.into_iter().map(|p| {
        let id = entry_id(&p, known, shell::file_id);
        (p, id)
    });
    Some(Listing::new(entries.collect()))
}

fn entry_id(p: &std::path::Path, known: &std::collections::HashMap<String, u64>, read: impl Fn(&std::path::Path) -> u64) -> u64 {
    known.get(&crate::domain::pins::key(p)).copied().filter(|id| *id != 0).unwrap_or_else(|| read(p))
}

pub fn reconcile() {
    let Some(pins) = with(|a| a.cfg.fences.iter().flat_map(|f| f.tabs.iter().map(|t| (f.id, t.id, t.pins.clone()))).collect::<Vec<_>>())
    else {
        return;
    };
    if pins.iter().all(|(_, _, p)| p.iter().all(|p| p.path.exists())) {
        return MISSING.with_borrow_mut(Missing::clear);
    }
    let known = pins.iter().flat_map(|(_, _, p)| p).map(|p| (crate::domain::pins::key(&p.path), p.id)).collect();
    let Some(listing) = listing(&known) else { return };
    let now = now_ms() as u64;
    let mut changed = vec![];
    MISSING.with_borrow_mut(|m| {
        m.prune(pins.iter().flat_map(|(_, _, p)| p));
        for (f, t, p) in &pins {
            let (next, held) = listing.follow(p, m, now);
            held.into_iter().for_each(rules::ignore);
            if &next != p {
                changed.push((*f, *t, next));
            }
        }
        if m.any() {
            keeper::after(GRACE_MS as u32 + 50);
        }
    });
    if changed.is_empty() {
        return;
    }
    change(|c| {
        for (f, t, p) in changed {
            if let Some(tab) = c.tab_mut(f, t) {
                tab.pins = p;
            }
        }
    });
    fence::reload_all();
}

#[cfg(test)]
#[test]
fn a_missing_pin_opens_only_the_desktop_files_that_are_not_pinned() {
    let known = std::collections::HashMap::from([(crate::domain::pins::key(std::path::Path::new(r"C:\D\a.txt")), 7)]);
    let read = |p: &std::path::Path| if p.ends_with("a.txt") { panic!("a pinned file was opened again") } else { 9 };
    assert_eq!(entry_id(std::path::Path::new(r"C:\D\a.txt"), &known, read), 7);
    assert_eq!(entry_id(std::path::Path::new(r"C:\D\b.txt"), &known, read), 9);
}
