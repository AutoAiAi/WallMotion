use super::{apply, live, pin_of, restore};
use crate::{
    app::{change, rebuild, with},
    domain::pins::{Pin, journal},
    fence,
    i18n::T,
    report, rules, shell, store, tray,
};
use std::{
    fs,
    path::PathBuf,
    sync::atomic::{AtomicBool, Ordering},
    thread,
};
use windows::Win32::{
    Foundation::{HWND, LPARAM},
    UI::WindowsAndMessaging::WM_APP,
};

pub const WM_KEEP: u32 = WM_APP + 21;
static BUSY: AtomicBool = AtomicBool::new(false);

struct Job {
    keep: bool,
    desk: PathBuf,
    tabs: Vec<(u64, u64, PathBuf, Vec<Pin>)>,
}

#[derive(Default)]
struct Done {
    keep: bool,
    rebuild: bool,
    pinned: Vec<(u64, u64, Vec<Pin>)>,
    back: Vec<PathBuf>,
    moved: Vec<(PathBuf, PathBuf)>,
    errors: Vec<String>,
}

fn journal() -> PathBuf {
    store::root().join("keep.journal")
}

struct Log {
    file: Option<fs::File>,
    lines: usize,
    syncs: usize,
}

impl Log {
    fn open(path: &std::path::Path) -> Log {
        let file = fs::OpenOptions::new().create(true).append(true).open(path);
        let file =
            file.inspect_err(|e| report::log(&format!("keep.journal cannot be written ({e}): a migration cut short is not resumed"))).ok();
        Log { file, lines: 0, syncs: 0 }
    }

    fn note(&mut self, text: &str) {
        let Some(f) = self.file.as_mut() else { return };
        if let Err(e) = std::io::Write::write_all(f, text.as_bytes()) {
            report::log(&format!("keep.journal write failed ({e})"));
            self.file = None;
            return;
        }
        self.lines += 1;
        if self.lines.is_multiple_of(64) {
            self.sync();
        }
    }

    fn sync(&mut self) {
        if let Some(f) = self.file.as_ref() {
            let _ = f.sync_data();
            self.syncs += 1;
        }
    }
}

fn run(job: Job, rebuild: bool) -> Done {
    let mut d = Done { keep: job.keep, rebuild, ..Done::default() };
    let mut log = job.keep.then(|| Log::open(&journal()));
    for (fence, tab, dir, pins) in job.tabs {
        if job.keep {
            match fs::read_dir(&dir).map(|mut e| e.next().is_some()) {
                Ok(true) => {
                    let note = |to: &std::path::Path| log.iter_mut().for_each(|l| l.note(&journal::line(fence, tab, to)));
                    let (moved, errors) = store::evacuate_with(&dir, &job.desk, note);
                    log.iter_mut().for_each(Log::sync);
                    d.errors.extend(errors);
                    d.pinned.push((fence, tab, moved.iter().map(|(_, p)| pin_of(p.clone())).collect()));
                    d.moved.extend(moved);
                }
                Err(e) if e.kind() != std::io::ErrorKind::NotFound => d.errors.push(format!("{} ({e})", dir.display())),
                _ => {}
            }
            continue;
        }
        for p in pins {
            if shell::on_desktop(&p.path) == Some(1) {
                d.back.push(p.path);
                continue;
            }
            match store::move_into(&p.path, &dir) {
                Ok(n) => {
                    d.moved.push((p.path.clone(), n));
                    d.back.push(p.path)
                }
                Err(_) if !p.path.exists() => d.back.push(p.path),
                Err(e) => d.errors.push(format!("{} ({e})", store::name(&p.path))),
            }
        }
    }
    d
}

pub fn sync(rebuild_after: bool) {
    if !live() {
        if rebuild_after {
            rebuild();
        }
        return;
    }
    let (Some(desk), Some(t)) = (shell::desktop(), tray::hwnd()) else {
        return report::cannot_start(T::KeepOnDesktop, "Desktop folder not found");
    };
    if BUSY.swap(true, Ordering::AcqRel) {
        return;
    }
    let Some(job) = with(|a| Job {
        keep: a.cfg.keep_on_desktop,
        desk,
        tabs: a
            .cfg
            .fences
            .iter()
            .flat_map(|f| f.tabs.iter().filter(|t| t.files()).map(|t| (f.id, t.id, store::tab_dir(t), t.pins.clone())))
            .collect(),
    }) else {
        return BUSY.store(false, Ordering::Release);
    };
    let tray = t.0 as isize;
    thread::spawn(move || {
        if !crate::mail::post(HWND(tray as _), WM_KEEP, run(job, rebuild_after)) {
            BUSY.store(false, Ordering::Release);
        }
    });
}

pub fn resume() {
    let Ok(text) = fs::read_to_string(journal()) else { return };
    if with(|a| a.cfg.keep_on_desktop) == Some(true) {
        let pinned = with(|a| a.cfg.pin_keys()).unwrap_or_default();
        let back = journal::replay(&text, &pinned, |p| p.exists());
        report::log(&format!(
            "keep.journal: {} file(s) of a migration cut short pinned again",
            back.iter().map(|g| g.2.len()).sum::<usize>()
        ));
        back.iter().flat_map(|g| &g.2).for_each(|p| rules::ignore(p.clone()));
        change(|c| back.into_iter().for_each(|(f, t, p)| c.pin(f, t, p.into_iter().map(pin_of).collect())));
    }
    let _ = fs::remove_file(journal());
}

pub fn drain() {
    use windows::Win32::UI::WindowsAndMessaging::{MSG, PM_REMOVE, PeekMessageW};
    let (Some(t), until) = (tray::hwnd(), crate::win::now_ms() + 30_000.) else { return };
    while BUSY.load(Ordering::Acquire) && crate::win::now_ms() < until {
        let mut m = MSG::default();
        if unsafe { PeekMessageW(&mut m, Some(t), WM_KEEP, WM_KEEP, PM_REMOVE) }.as_bool() {
            return finish(m.lParam);
        }
        thread::sleep(std::time::Duration::from_millis(50));
    }
}

pub fn finish(lp: LPARAM) {
    let Some(d) = crate::mail::take::<Done>(lp) else { return };
    BUSY.store(false, Ordering::Release);
    let (back, errors, moved) = (d.back, d.errors, d.moved);
    d.pinned.iter().flat_map(|(_, _, pins)| pins).for_each(|p| rules::ignore(p.path.clone()));
    change(|c| {
        for (f, t, pins) in d.pinned {
            c.pin(f, t, pins);
        }
        c.unpin(&back);
        moved.iter().for_each(|(from, to)| _ = c.reface(from, to));
    });
    let _ = fs::remove_file(journal());
    crate::undo::forget();
    report::failures(T::ErrMove, &errors);
    if with(|a| a.cfg.keep_on_desktop) != Some(d.keep) {
        return sync(true);
    }
    if d.keep {
        apply()
    } else {
        restore()
    }
    if d.rebuild { rebuild() } else { fence::reload_all() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_journal_reaches_the_disk_in_batches_not_once_per_file() {
        let p = std::env::temp_dir().join(format!("rdi-journal-{}", std::process::id()));
        let _ = fs::remove_file(&p);
        let mut log = Log::open(&p);
        (0..100).for_each(|i| log.note(&format!("1\t1\tC:\\D\\{i}.txt\n")));
        log.sync();
        assert_eq!((log.syncs, fs::read_to_string(&p).unwrap().lines().count()), (2, 100), "one flush per 64 files and one at the end");
        let _ = fs::remove_file(&p);
    }
}
