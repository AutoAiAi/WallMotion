pub mod age;
mod batch;
mod games;

use crate::{
    app::with, domain::kind::ignored, domain::pins::key, fence, i18n::T, keep, report, shell, shell::hide::Desk, store, tray,
    win::buttons_down,
};
use std::{
    collections::HashSet,
    fs,
    os::windows::fs::MetadataExt,
    path::{Path, PathBuf},
    time::Duration,
};
use windows::Win32::{Foundation::HWND, UI::WindowsAndMessaging::WM_APP};

pub const WM_DESK: u32 = WM_APP + 20;
pub const TIMER: usize = tray::timers::RULES;
const OWN_SHORTCUT: &str = "Rust Desktop Icons.lnk";
const SETTLE: Duration = Duration::from_secs(10);
const RETRY_MS: u32 = 3000;
const RETRY_MAX: u32 = 60_000;

const BIG_WAIT: Duration = Duration::from_secs(600);

const AWAIT: Duration = Duration::from_secs(600);

type Awaited = (std::time::Instant, Option<(u64, std::time::SystemTime)>);

thread_local! {
    static BLIND: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
    static DESKS: std::cell::RefCell<Vec<PathBuf>> = Default::default();
    static LATER: std::cell::RefCell<Vec<PathBuf>> = Default::default();
    static AWAITED: std::cell::RefCell<std::collections::HashMap<PathBuf, Awaited>> = Default::default();
    static SINCE: std::cell::RefCell<std::collections::HashMap<PathBuf, std::time::Instant>> = Default::default();
    static WAITING: std::cell::RefCell<(HashSet<PathBuf>, u32)> = std::cell::RefCell::new((HashSet::new(), 0));
    static HELD: std::cell::Cell<u32> = const { std::cell::Cell::new(0) };
    static AGAIN: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}

fn deferred(all: bool) -> bool {
    if HELD.get() == 0 {
        return false;
    }
    if all {
        AGAIN.set(true);
    }
    true
}

pub fn held<R>(f: impl FnOnce() -> R) -> R {
    HELD.set(HELD.get() + 1);
    let r = f();
    HELD.set(HELD.get() - 1);
    r
}

fn retry_in(pending: &HashSet<PathBuf>) -> u32 {
    WAITING.with(|w| {
        let mut w = w.borrow_mut();
        let rounds = if w.0 == *pending { w.1 + 1 } else { 0 };
        *w = (pending.clone(), rounds);
        (RETRY_MS << rounds.saturating_sub(5).min(5)).min(RETRY_MAX)
    })
}

fn seen_after(now: Listed, first: &HashSet<PathBuf>, known: &HashSet<PathBuf>, pending: &HashSet<PathBuf>) -> HashSet<PathBuf> {
    let unread = |p: &PathBuf| p.parent().is_some_and(|d| now.1.iter().any(|f| shell::same_path(d, f)));
    let kept = known.iter().filter(|p| unread(p)).cloned().collect::<Vec<_>>();
    now.0.into_iter().filter(|p| (first.contains(p) || known.contains(p)) && !pending.contains(p)).chain(kept).collect()
}

type Listed = (HashSet<PathBuf>, Vec<PathBuf>);

fn loose(
    listed: HashSet<PathBuf>,
    reach: impl Fn(&Path) -> bool,
    pinned: &HashSet<String>,
    movable: impl Fn(&Path) -> bool,
) -> Vec<PathBuf> {
    listed.into_iter().filter(|p| reach(p) && !pinned.contains(&key(p)) && movable(p)).collect()
}

#[cfg(test)]
fn rebound(old: Option<HashSet<PathBuf>>, listed: Option<HashSet<PathBuf>>) -> Option<HashSet<PathBuf>> {
    rebound_to(old, listed, true)
}

fn rebound_to(old: Option<HashSet<PathBuf>>, listed: Option<HashSet<PathBuf>>, same: bool) -> Option<HashSet<PathBuf>> {
    if same { old.or(listed) } else { listed.or(old) }
}

fn fresh(p: &Path, depth: u8, budget: &mut usize) -> bool {
    let Ok(m) = fs::symlink_metadata(p) else { return true };
    if [m.modified(), m.created()].into_iter().flatten().filter_map(|t| t.elapsed().ok()).any(|age| age < SETTLE) {
        return true;
    }
    m.is_dir()
        && depth > 0
        && fs::read_dir(p).is_ok_and(|r| {
            r.flatten().any(|e| {
                *budget = budget.saturating_sub(1);
                *budget == 0 || fresh(&e.path(), depth - 1, budget)
            })
        })
}

fn settled(p: &Path, waited: Duration) -> bool {
    settles(p, 4000, waited)
}

fn settles(p: &Path, mut budget: usize, waited: Duration) -> bool {
    fs::metadata(p).is_ok() && (!fresh(p, 4, &mut budget) || budget == 0 && waited >= BIG_WAIT)
}

fn waited(p: &Path) -> Duration {
    SINCE.with(|s| s.borrow().get(p).map_or(Duration::ZERO, |t| t.elapsed()))
}

fn still_waiting(pending: &HashSet<PathBuf>) {
    SINCE.with(|s| {
        let mut s = s.borrow_mut();
        s.retain(|p, _| pending.contains(p));
        pending.iter().for_each(|p| _ = s.entry(p.clone()).or_insert_with(std::time::Instant::now));
    });
}

fn listing(desks: &[PathBuf]) -> Option<Listed> {
    shell::listed(desks).map_err(|e| report::log(&format!("auto-sort: {e}"))).ok().map(|(all, failed)| (HashSet::from_iter(all), failed))
}

fn entries(desks: &[PathBuf]) -> Option<HashSet<PathBuf>> {
    listing(desks).map(|l| l.0)
}

fn movable(p: &Path) -> bool {
    let hidden = fs::metadata(p).is_ok_and(|m| m.file_attributes() & 0x6 != 0);
    !ignored(&store::name(p), hidden, OWN_SHORTCUT)
}

pub fn watch(tray: HWND) {
    age::start();
    bind(tray);
}

pub fn bind(tray: HWND) {
    let desks = shell::desktops();
    let Some(desk) = desks.first() else { return report::log("auto-sort: no desktop folder") };
    let watches: Vec<Option<shell::Watch>> = desks.iter().map(|d| shell::Watch::new(tray, d, WM_DESK)).collect();
    BLIND.set(blind(&watches.iter().map(Option::is_some).collect::<Vec<_>>()));
    let (seen, w) = (entries(&desks), watches.into_iter().flatten().collect::<Vec<_>>());
    if BLIND.get() && with(|a| a.cfg.auto_sort) == Some(true) {
        report::cannot_start(T::AutoSort, &desk.display().to_string());
    }
    let same = DESKS.with(|d| std::mem::replace(&mut *d.borrow_mut(), desks.clone()) == desks);
    with(|a| {
        a.seen = rebound_to(a.seen.take(), seen, same);
        a.desk = w;
    });
}

fn blind(watched: &[bool]) -> bool {
    !watched.first().copied().unwrap_or(false)
}

pub fn warn_blind() {
    if BLIND.get() && with(|a| a.cfg.auto_sort) == Some(true) {
        let desk = shell::desktop().map(|d| d.display().to_string()).unwrap_or_default();
        report::cannot_start(T::AutoSort, &desk);
    }
}

pub fn changed() {
    tray::timers::set(TIMER, Some(2000));
}

pub fn ignore(p: PathBuf) {
    games::forget(&p);
    with(|a| a.seen.as_mut().map(|s| s.insert(p)));
}

pub fn sheltered<R>(dir: &Path, f: impl FnOnce() -> R) -> R {
    let Some(desk) = shell::desktop_of(dir) else { return f() };
    held(|| {
        let before = entries(std::slice::from_ref(&desk)).unwrap_or_default();
        let r = f();
        entries(&[desk]).unwrap_or_default().into_iter().filter(|p| !before.contains(p)).for_each(ignore);
        r
    })
}

fn signature(p: &Path) -> Option<(u64, std::time::SystemTime)> {
    let m = fs::metadata(p).ok()?;
    if m.is_dir() { Some((u64::MAX, std::time::UNIX_EPOCH)) } else { Some((m.len(), m.modified().ok()?)) }
}

pub fn expect_on_desktop(paths: &[PathBuf]) {
    if let Some(desk) = shell::desktop() {
        paths.iter().filter_map(|p| Some((p, p.file_name()?))).for_each(|(p, n)| expect(desk.join(n), p));
    }
}

pub fn unexpect_on_desktop(paths: &[PathBuf]) {
    if let Some(desk) = shell::desktop() {
        unexpect_in(&desk, paths);
    }
}

fn unexpect_in(desk: &Path, paths: &[PathBuf]) {
    AWAITED.with(|w| paths.iter().filter_map(|p| p.file_name()).for_each(|n| _ = w.borrow_mut().remove(&desk.join(n))));
}

pub fn expect(dest: PathBuf, src: &Path) {
    games::forget(&dest);
    let sig = signature(src);
    AWAITED.with(|w| w.borrow_mut().insert(dest, (std::time::Instant::now(), sig)));
}

fn awaited(p: &Path) -> bool {
    AWAITED.with(|w| {
        let mut w = w.borrow_mut();
        w.retain(|_, (at, _)| at.elapsed() < AWAIT);
        let found = w.get(p).is_some_and(|(_, sig)| sig.is_some() && *sig == signature(p));
        if found {
            w.remove(p);
        }
        found
    })
}

pub fn uncover_soon(paths: Vec<PathBuf>) {
    LATER.with(|l| l.borrow_mut().extend(paths));
    tray::timers::set(TIMER, Some(1500));
}

pub fn uncover(paths: &[PathBuf]) -> bool {
    if paths.is_empty() || !keep::live() {
        return true;
    }
    if buttons_down() {
        return false;
    }
    if let Some(d) = Desk::open() {
        d.uncover(paths, &fence::footprints());
    }
    true
}

pub fn run(tray: bool, all: bool) {
    if deferred(all) {
        return tray::timers::set(TIMER, Some(RETRY_MS));
    }
    let all = all || AGAIN.take();
    keep::reconcile();
    crate::undo::apart(|| sort(tray, all));
}

fn sort(tray: bool, all: bool) {
    if tray {
        tray::timers::set(TIMER, None);
    }
    let (desks, user) = (shell::desktops(), shell::desktop());
    let Some((cfg, seen)) = with(|a| (a.cfg.clone(), a.seen.clone())) else { return };
    let (mut errors, mut pending) = (vec![], HashSet::new());
    let (pinned, keep) = (cfg.pin_keys(), cfg.keep_on_desktop && keep::live());
    let mut batch = batch::Batch::new(keep);
    let Some(listed) = entries(&desks) else {
        if all {
            report::cannot_start(T::SortNow, &user.as_deref().map(|d| d.display().to_string()).unwrap_or_default());
        } else if tray {
            tray::timers::set(TIMER, Some(RETRY_MAX));
        }
        return;
    };
    let first = listed.clone();
    let loose = loose(listed, |p| keep || p.parent() == user.as_deref(), &pinned, movable);
    let fresh: Vec<PathBuf> = seen.map_or(vec![], |seen| loose.iter().filter(|p| !seen.contains(*p) && !awaited(p)).cloned().collect());
    if all || cfg.auto_sort {
        let (known, renaming) = (games::Known::new(), !all && shell::hide::renaming());
        for p in if all { loose } else { fresh.clone() } {
            if !all && (renaming || !settled(&p, waited(&p))) {
                pending.insert(p);
                continue;
            }
            let kinds = games::kinds(&p, &known);
            match cfg.target_for(&store::name(&p), &kinds).map(|ft| batch.put(&cfg, &p, ft)) {
                Some(Ok(true)) => {}
                Some(Err((_, true))) if !all => _ = pending.insert(p),
                Some(Err((e, _))) => errors.push(e),
                Some(Ok(false)) => {}
                None => games::wait(&p, &kinds),
            }
        }
    }
    errors.extend(batch.finish());
    let pins = with(|a| a.cfg.pin_keys());
    let later = LATER.with(|l| std::mem::take(&mut *l.borrow_mut()));
    let left: Vec<PathBuf> = fresh.into_iter().filter(|p| p.exists() && pins.as_ref().is_some_and(|k| !k.contains(&key(p)))).collect();
    let later: Vec<PathBuf> = later.into_iter().filter(|p| p.exists() && !left.contains(p)).collect();
    if !uncover(&[left.as_slice(), later.as_slice()].concat()) {
        pending.extend(left);
        uncover_soon(later);
    }
    if let Some(now) = listing(&desks) {
        with(|a| {
            let known = a.seen.take().unwrap_or_default();
            a.seen = Some(seen_after(now, &first, &known, &pending))
        });
    }
    let wait = retry_in(&pending);
    still_waiting(&pending);
    if tray && !pending.is_empty() {
        tray::timers::set(TIMER, Some(wait));
    }
    report::failures(T::ErrMove, &errors);
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        fs::{File, FileTimes},
        os::windows::fs::{FileTimesExt, OpenOptionsExt},
        time::SystemTime,
    };

    #[test]
    fn a_desktop_that_cannot_be_read_does_not_stop_the_others() {
        let d = std::env::temp_dir().join(format!("rdi-listed-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        fs::write(d.join("a.txt"), "x").unwrap();
        let gone = d.join("missing");
        assert_eq!(
            shell::listed(&[d.clone(), gone.clone()]),
            Ok((vec![d.join("a.txt")], vec![gone.clone()])),
            "an unreadable Public desktop is skipped"
        );
        let public = gone.join("old.lnk");
        let seen = seen_after(
            (HashSet::from([d.join("a.txt")]), vec![gone.clone()]),
            &HashSet::new(),
            &HashSet::from([public.clone(), d.join("a.txt")]),
            &HashSet::new(),
        );
        assert!(
            seen.contains(&public),
            "icons of a desktop that could not be read stay seen, so they are not sorted as new once it reads again"
        );
        let pinned = HashSet::from([key(&d.join("pinned.txt"))]);
        let looked = std::cell::Cell::new(0);
        let left = loose(
            HashSet::from([d.join("pinned.txt"), d.join("a.txt")]),
            |_| true,
            &pinned,
            |_| {
                looked.set(looked.get() + 1);
                true
            },
        );
        assert_eq!((left, looked.get()), (vec![d.join("a.txt")], 1), "a pinned file is skipped before its attributes are read");
        assert!(shell::listed(&[gone, d.clone()]).is_err(), "the user's own desktop must be readable");
        assert!(blind(&[false, true]) && !blind(&[true, false]) && blind(&[]), "auto-sort is blind when the user's desktop is not watched");
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn sort_now_asked_while_a_paste_holds_the_passes_runs_once_it_ends() {
        held(|| held(|| assert!(deferred(true) && deferred(false), "no pass while a paste is held")));
        assert!(!deferred(false), "the hold ends with the paste");
        assert!(AGAIN.take(), "the sort of the whole desktop is still owed");
    }

    #[test]
    fn a_file_the_app_put_aside_for_the_desktop_stays_there_even_after_a_pass() {
        let d = std::env::temp_dir().join(format!("rdi-await-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(d.join("fence")).unwrap();
        let (src, dest) = (d.join("fence").join("cut.txt"), d.join("cut.txt"));
        fs::write(&src, "mine").unwrap();
        expect(dest.clone(), &src);
        let passed = seen_after((HashSet::new(), vec![]), &HashSet::new(), &HashSet::from([dest.clone()]), &HashSet::new());
        assert!(!passed.contains(&dest), "a pass before the paste forgets it in seen");
        fs::copy(&src, &dest).unwrap();
        assert!(awaited(&dest), "but it is still expected, so the paste does not count as a new file");
        assert!(!awaited(&dest), "once seen it is no longer awaited");
        expect(dest.clone(), &src);
        fs::write(&dest, "a new download with the same name").unwrap();
        assert!(!awaited(&dest), "another file with that name is sorted as usual");
        fs::remove_file(&dest).unwrap();
        expect(dest.clone(), &src);
        fs::write(&dest, "half").unwrap();
        assert!(!awaited(&dest), "a paste still being copied does not match yet");
        fs::remove_file(&dest).unwrap();
        fs::copy(&src, &dest).unwrap();
        assert!(awaited(&dest), "it is still expected once the copy is complete");
        let (folder, copy) = (d.join("fence").join("Photos"), d.join("Photos"));
        fs::create_dir_all(&folder).unwrap();
        expect(copy.clone(), &folder);
        std::thread::sleep(Duration::from_millis(1100));
        fs::create_dir_all(&copy).unwrap();
        assert!(awaited(&copy), "a folder copied out of a fence gets a new date but is still the one expected");
        expect(copy.clone(), &folder);
        unexpect_in(&d, std::slice::from_ref(&folder));
        assert!(!awaited(&copy), "a folder dragged to another fence is not awaited on the desktop afterwards");
        fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn files_that_arrive_during_a_pass_are_sorted_by_the_next_one() {
        let set = |v: &[&str]| v.iter().map(PathBuf::from).collect::<HashSet<_>>();
        let seen = seen_after((set(&["a", "b", "late"]), vec![]), &set(&["a", "b"]), &set(&["old"]), &set(&["b"]));
        assert_eq!(seen, set(&["a"]), "a file listed only after the pass stays unseen, a waiting one too");
        assert_eq!(
            seen_after((set(&["x"]), vec![]), &set(&[]), &set(&["x"]), &set(&[])),
            set(&["x"]),
            "files the app put there itself stay seen"
        );
        assert_eq!(
            rebound(Some(set(&["a"])), Some(set(&["a", "waiting"]))),
            Some(set(&["a"])),
            "Explorer restarting does not mark waiting files seen"
        );
        assert_eq!(rebound(None, Some(set(&["a"]))), Some(set(&["a"])));
        assert_eq!(
            rebound_to(Some(set(&["C:/Desk/a"])), Some(set(&["D:/OneDrive/Desk/b"])), false),
            Some(set(&["D:/OneDrive/Desk/b"])),
            "a moved Desktop starts from its own listing"
        );
    }

    #[test]
    fn a_file_that_keeps_waiting_is_retried_less_often() {
        let p = HashSet::from([PathBuf::from("busy.docx")]);
        let waits: Vec<u32> = (0..12).map(|_| retry_in(&p)).collect();
        assert_eq!(waits[..6], [RETRY_MS; 6]);
        assert_eq!(waits[6..], [6000, 12000, 24000, 48000, RETRY_MAX, RETRY_MAX]);
        assert_eq!(retry_in(&HashSet::from([PathBuf::from("new.txt")])), RETRY_MS, "new files start fast again");
    }

    #[test]
    fn files_wait_until_written_and_hidden_ones_stay() {
        let d = std::env::temp_dir().join(format!("rdi-rules-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        let (new, old, copied) = (d.join("new.txt"), d.join("old.txt"), d.join("copied.txt"));
        for p in [&new, &old, &copied] {
            fs::write(p, "x").unwrap();
        }
        let past = SystemTime::now() - Duration::from_secs(60);
        let open = |p: &Path| File::options().write(true).custom_flags(0x0200_0000).open(p).unwrap();
        open(&old).set_times(FileTimes::new().set_modified(past).set_created(past)).unwrap();
        open(&copied).set_times(FileTimes::new().set_modified(past)).unwrap();
        let settled = |p: &Path| settled(p, Duration::ZERO);
        assert!(!settled(&new) && settled(&old) && !settled(&copied) && !settled(&d.join("missing")));
        let (folder, inner) = (d.join("folder"), d.join("folder").join("sub"));
        fs::create_dir_all(&inner).unwrap();
        fs::write(inner.join("big.bin"), "x").unwrap();
        for p in [&folder, &inner] {
            open(p).set_times(FileTimes::new().set_modified(past).set_created(past)).unwrap();
        }
        assert!(!settled(&folder), "a folder still being filled deep inside waits");
        open(&inner.join("big.bin")).set_times(FileTimes::new().set_modified(past).set_created(past)).unwrap();
        open(&inner).set_times(FileTimes::new().set_modified(past).set_created(past)).unwrap();
        open(&folder).set_times(FileTimes::new().set_modified(past).set_created(past)).unwrap();
        assert!(settled(&folder));
        assert!(fresh(&folder, 4, &mut 1), "a folder too big to scan whole is not taken as settled");
        assert!(!settles(&folder, 1, Duration::from_secs(60)), "at first");
        assert!(settles(&folder, 1, BIG_WAIT), "but a big folder is sorted once it has waited long enough");
        let hidden = d.join("hidden.txt");
        fs::write(&hidden, "h").unwrap();
        std::process::Command::new("attrib").arg("+h").arg(&hidden).status().unwrap();
        assert!(movable(&old) && !movable(&hidden) && !movable(&d.join("a.crdownload")) && !movable(&d.join(OWN_SHORTCUT)));
        fs::remove_dir_all(d).unwrap();
    }
}
