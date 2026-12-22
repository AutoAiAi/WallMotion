use crate::{
    app::with,
    backup,
    domain::{
        Config,
        history::{History, Op},
    },
    i18n::T,
    report, store,
};
use std::{
    cell::RefCell,
    fs, io,
    path::{Path, PathBuf},
};

thread_local! {
    static HISTORY: RefCell<History> = RefCell::new(History::default());
}

fn now() -> Option<Config> {
    with(|a| a.cfg.clone())
}

pub fn step<R>(f: impl FnOnce() -> R) -> R {
    recorded_step(now, f).0
}

fn recorded_step<R>(snap: fn() -> Option<Config>, f: impl FnOnce() -> R) -> (R, bool) {
    let open = HISTORY.with(|h| h.borrow_mut().begin(snap));
    let out = f();
    let recorded = open && HISTORY.with(|h| h.borrow_mut().end(snap));
    if recorded {
        for (before, tab) in crate::fence::note_edits() {
            HISTORY.with(|h| h.borrow_mut().under_last(before, tab));
        }
    }
    (out, recorded)
}

pub fn snapshot() -> Option<Config> {
    now()
}

pub fn note_since(before: Config, tab: u64) {
    match HISTORY.with(|h| h.borrow().open()) {
        true => HISTORY.with(|h| h.borrow_mut().under_open(before, tab)),
        false => since(before),
    }
}

pub fn apart<R>(f: impl FnOnce() -> R) -> R {
    apart_with(now, f)
}

fn apart_with<R>(snap: fn() -> Option<Config>, f: impl FnOnce() -> R) -> R {
    let held = HISTORY.with(|h| h.borrow_mut().suspend());
    let (out, recorded) = recorded_step(snap, f);
    HISTORY.with(|h| h.borrow_mut().resume(held, recorded, snap()));
    out
}

pub fn since(before: Config) {
    let held = HISTORY.with(|h| h.borrow_mut().suspend());
    let recorded = HISTORY.with(|h| h.borrow_mut().begin(|| Some(before))) && HISTORY.with(|h| h.borrow_mut().end(now));
    HISTORY.with(|h| h.borrow_mut().resume(held, recorded, now()));
}

pub fn forget() {
    let now = now();
    HISTORY.with(|h| h.borrow_mut().clear(now.as_ref()));
}

fn note(op: Op) {
    let _ = HISTORY.try_with(|h| h.try_borrow_mut().map(|mut h| h.note(op)));
}

pub fn moved(from: &Path, to: &Path) {
    note(Op::Moved(from.to_path_buf(), to.to_path_buf()));
}

pub fn created(p: &Path) {
    note(Op::Created(p.to_path_buf(), crate::shell::file_id(p)));
}

pub fn shortcut(vk: u16) -> bool {
    use windows::Win32::UI::Input::KeyboardAndMouse::{VK_CONTROL, VK_MENU, VK_Z};
    vk == VK_Z.0 && crate::win::key_down(VK_CONTROL) && !crate::win::key_down(VK_MENU)
}

pub fn available() -> bool {
    HISTORY.with(|h| h.borrow().any())
}

fn back(from: &Path, to: &Path) -> io::Result<PathBuf> {
    let (dir, name) = (from.parent().ok_or(io::ErrorKind::InvalidInput)?, from.file_name().ok_or(io::ErrorKind::InvalidInput)?);
    if crate::shell::same_path(&dir.join(name), to) {
        return store::rename_new(to, from).map(|_| from.to_path_buf());
    }
    store::move_named(to, dir, name)
}

fn revert(ops: &[Op]) -> Vec<String> {
    let mut errors = vec![];
    for op in ops.iter().rev() {
        match op {
            Op::Moved(from, to) if to.exists() => match back(from, to) {
                Ok(p) => crate::rules::ignore(p),
                Err(e) => errors.push(format!("{} ({e})", store::name(to))),
            },
            Op::Created(p, id) if p.exists() && (*id == 0 || crate::shell::file_id(p) == *id) => {
                if let Err(e) = fs::remove_file(p) {
                    errors.push(format!("{} ({e})", store::name(p)));
                }
            }
            _ => {}
        }
    }
    errors
}

pub fn undo() {
    let Some(step) = HISTORY.with(|h| h.borrow_mut().pop()) else { return };
    let errors = revert(&step.ops);
    let before = match now() {
        Some(now) => crate::domain::history::keep_tabs(step.before, &now),
        None => step.before,
    };
    backup::adopt(|c| c.rewind(before));
    if let Some(after) = now() {
        HISTORY.with(|h| h.borrow_mut().rebase(&after));
    }
    crate::fence::reload_all();
    report::failures(T::ErrMove, &errors);
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::windows::fs::OpenOptionsExt;

    fn tmp(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("rdi-undo-{tag}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    fn moved(from: &Path, dir: &Path) -> Op {
        Op::Moved(from.to_path_buf(), store::move_into(from, dir).unwrap())
    }

    #[test]
    fn files_go_back_in_reverse_order() {
        let d = tmp("order");
        let (desk, a, b) = (d.join("desk"), d.join("a"), d.join("b"));
        fs::create_dir_all(&desk).unwrap();
        fs::write(desk.join("x.txt"), "x").unwrap();
        let first = moved(&desk.join("x.txt"), &a);
        let second = moved(&a.join("x.txt"), &b);
        fs::remove_dir_all(&desk).unwrap();
        fs::write(d.join("link.lnk"), "l").unwrap();
        let errors = revert(&[first, second, Op::Created(d.join("link.lnk"), 0)]);
        assert!(errors.is_empty(), "{errors:?}");
        assert_eq!(fs::read_to_string(desk.join("x.txt")).unwrap(), "x");
        assert!(!a.join("x.txt").exists() && !b.join("x.txt").exists() && !d.join("link.lnk").exists());
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn an_automatic_step_is_seen_even_when_the_history_is_full() {
        (0..crate::domain::history::CAP + 2).for_each(|_| since(Config::default()));
        fn sorted() -> Option<Config> {
            Some(Config { lang: Some("sorted".into()), ..Config::default() })
        }
        assert!(HISTORY.with(|h| h.borrow_mut().begin(|| Some(Config::default()))));
        apart_with(sorted, || created(Path::new("pinned.lnk")));
        let before = HISTORY.with(|h| h.borrow().held().cloned());
        assert_eq!(before, sorted(), "the menu step starts after the sort, so undoing it keeps what the sort did");
        HISTORY.with(|h| h.borrow_mut().end(|| Some(Config::default())));
    }

    #[test]
    fn a_change_recorded_during_another_action_is_its_own_step() {
        let count = || HISTORY.with(|h| h.borrow().count());
        assert!(HISTORY.with(|h| h.borrow_mut().begin(|| Some(Config::default()))));
        let n = count();
        since(Config { lang: Some("de".into()), ..Config::default() });
        assert_eq!(count(), n + 1, "a column resize cut short by Ctrl+Tab is undone on its own");
        HISTORY.with(|h| h.borrow_mut().end(|| Some(Config::default())));
    }

    #[test]
    fn undoing_a_change_of_case_gives_the_old_name_back() {
        let d = tmp("case");
        fs::write(d.join("report.pdf"), "r").unwrap();
        store::rename_new(&d.join("report.pdf"), &d.join("Report.pdf")).unwrap();
        assert!(revert(&[Op::Moved(d.join("report.pdf"), d.join("Report.pdf"))]).is_empty());
        let names: Vec<String> = fs::read_dir(&d).unwrap().flatten().map(|e| store::name(&e.path())).collect();
        assert_eq!(names, ["report.pdf"]);
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn undo_only_deletes_the_file_it_created() {
        let d = tmp("created");
        let link = d.join("app.lnk");
        fs::write(&link, "ours").unwrap();
        let op = Op::Created(link.clone(), crate::shell::file_id(&link));
        fs::remove_file(&link).unwrap();
        fs::write(&link, "an installer's").unwrap();
        assert!(revert(&[op]).is_empty());
        assert_eq!(fs::read_to_string(&link).unwrap(), "an installer's", "a file another program put there since is kept");
        let mine = Op::Created(link.clone(), crate::shell::file_id(&link));
        assert!(revert(&[mine]).is_empty() && !link.exists());
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn a_file_renamed_on_its_way_in_gets_its_own_name_back() {
        let d = tmp("renamed");
        let (desk, fence) = (d.join("desk"), d.join("fence"));
        fs::create_dir_all(&desk).unwrap();
        fs::create_dir_all(&fence).unwrap();
        fs::write(fence.join("report.docx"), "other").unwrap();
        fs::write(desk.join("report.docx"), "mine").unwrap();
        let op = moved(&desk.join("report.docx"), &fence);
        assert_eq!(op, Op::Moved(desk.join("report.docx"), fence.join("report (2).docx")));
        assert!(revert(&[op]).is_empty());
        assert_eq!(fs::read_to_string(desk.join("report.docx")).unwrap(), "mine");
        assert!(!fence.join("report (2).docx").exists() && fence.join("report.docx").exists());
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn undo_never_overwrites_or_fails_on_what_changed_since() {
        let d = tmp("changed");
        let (desk, fence) = (d.join("desk"), d.join("fence"));
        fs::create_dir_all(&desk).unwrap();
        for n in ["same.txt", "gone.txt", "busy.txt"] {
            fs::write(desk.join(n), "old").unwrap();
        }
        let ops: Vec<Op> = ["same.txt", "gone.txt", "busy.txt"].iter().map(|n| moved(&desk.join(n), &fence)).collect();
        fs::write(desk.join("same.txt"), "new").unwrap();
        fs::remove_file(fence.join("gone.txt")).unwrap();
        let hold = fs::OpenOptions::new().read(true).share_mode(0).open(fence.join("busy.txt")).unwrap();
        let errors = revert(&ops);
        assert_eq!(errors.len(), 1);
        assert!(errors[0].starts_with("busy.txt"));
        assert_eq!(fs::read_to_string(desk.join("same.txt")).unwrap(), "new");
        assert_eq!(fs::read_to_string(desk.join("same (2).txt")).unwrap(), "old");
        assert!(!desk.join("gone.txt").exists() && fence.join("busy.txt").exists());
        drop(hold);
        assert!(revert(&ops[2..]).is_empty() && desk.join("busy.txt").exists());
        assert!(revert(&[Op::Created(d.join("missing.lnk"), 0)]).is_empty());
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn file_operations_are_recorded_in_the_running_step() {
        assert!(!available());
        super::moved(Path::new("a"), Path::new("b"));
        assert!(!available());
        step(|| super::moved(Path::new("a"), Path::new("b")));
        assert!(!available());
        since(Config::default());
        assert!(HISTORY.with(|h| h.borrow_mut().pop()).is_some_and(|s| s.ops.is_empty()) && !available());
        assert!(HISTORY.with(|h| h.borrow_mut().begin(|| Some(Config::default()))));
        step(|| {
            super::moved(Path::new("a"), Path::new("b"));
            created(Path::new("c"));
        });
        assert!(!available());
        HISTORY.with(|h| h.borrow_mut().end(|| None));
        assert!(available());
        let ops = HISTORY.with(|h| h.borrow_mut().pop()).unwrap().ops;
        assert_eq!(ops, vec![Op::Moved("a".into(), "b".into()), Op::Created("c".into(), 0)]);
    }
}
