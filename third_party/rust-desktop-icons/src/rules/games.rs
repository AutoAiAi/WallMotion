use super::{batch::Batch, movable};
use crate::{
    app::with,
    domain::kind::{Kind, candidates, is_game, known},
    i18n::T,
    keep, report, shell, store,
};
use std::{
    cell::{OnceCell, RefCell},
    collections::HashSet,
    path::{Path, PathBuf},
};

const KEPT: usize = 500;

thread_local! {
    static WAITING: RefCell<HashSet<PathBuf>> = RefCell::new(HashSet::new());
}

pub type Known = OnceCell<Vec<String>>;

pub fn kinds(p: &Path, games: &Known) -> Vec<Kind> {
    let link = shell::link_info(p);
    let exe = link.as_ref().and_then(|(_, e)| e.as_deref()).filter(|e| !e.is_empty());
    let game = link.as_ref().is_some_and(|(t, _)| is_game(t)) || exe.is_some_and(|e| known(e, games.get_or_init(shell::games)));
    let via = exe.and_then(|e| match Path::new(e).extension().and_then(|x| x.to_str()) {
        Some(x) => Kind::of(Some(x), false),
        None => (!crate::shell::remote(e) && Path::new(e).is_dir()).then_some(Kind::Folders),
    });
    candidates(p.extension().and_then(|e| e.to_str()), p.is_dir(), game, via)
}

pub fn wait(p: &Path, kinds: &[Kind]) {
    let link = p.extension().is_some_and(|e| e.eq_ignore_ascii_case("lnk") || e.eq_ignore_ascii_case("url"));
    if link && !kinds.contains(&Kind::Games) {
        WAITING.with(|w| {
            let mut w = w.borrow_mut();
            if w.len() < KEPT {
                w.insert(p.to_path_buf());
            }
        });
    }
}

pub fn forget(p: &Path) {
    WAITING.with(|w| w.borrow_mut().remove(p));
}

pub fn recheck() {
    let waiting: HashSet<PathBuf> = WAITING.with(|w| w.borrow_mut().drain().collect());
    let Some(cfg) = with(|a| a.cfg.clone()).filter(|c| c.auto_sort && !waiting.is_empty()) else { return };
    let (keep, games, pinned) = (cfg.keep_on_desktop && keep::live(), Known::new(), cfg.pin_keys());
    let (mut batch, mut errors) = (Batch::new(keep), vec![]);
    let user = shell::desktop();
    for p in super::loose(waiting, |p| keep || p.parent() == user.as_deref(), &pinned, |p| p.exists() && movable(p)) {
        let kinds = kinds(&p, &games);
        match kinds.contains(&Kind::Games).then(|| cfg.target_for(&store::name(&p), &kinds)).flatten() {
            Some(ft) => {
                if let Err((e, _)) = batch.put(&cfg, &p, ft) {
                    errors.push(e);
                }
            }
            None => wait(&p, &kinds),
        }
    }
    errors.extend(batch.finish());
    report::failures(T::ErrMove, &errors);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_shortcut_no_rule_takes_waits_without_panicking_and_the_list_is_capped() {
        for i in 0..KEPT + 20 {
            wait(Path::new(&format!(r"C:\Desk\App {i}.lnk")), &[Kind::Apps]);
        }
        wait(Path::new(r"C:\Desk\App 0.lnk"), &[Kind::Apps]);
        wait(Path::new(r"C:\Desk\Game.lnk"), &[Kind::Games]);
        wait(Path::new(r"C:\Desk\notes.txt"), &[Kind::Documents]);
        let waiting = WAITING.with(|w| w.borrow().clone());
        assert_eq!(waiting.len(), KEPT);
        assert!(waiting.iter().all(|p| p.extension().is_some_and(|e| e == "lnk")) && !waiting.contains(Path::new(r"C:\Desk\Game.lnk")));
    }

    #[test]
    fn a_shortcut_the_user_put_back_on_the_desktop_is_no_longer_waiting() {
        let (put, kept) = (PathBuf::from(r"C:\Desk\Put back.lnk"), PathBuf::from(r"C:\Desk\Left alone.lnk"));
        WAITING.with(|w| w.borrow_mut().clear());
        wait(&put, &[Kind::Apps]);
        wait(&kept, &[Kind::Apps]);
        super::super::expect(put.clone(), &put);
        super::super::ignore(kept.clone());
        let waiting = WAITING.with(|w| w.borrow().clone());
        assert!(waiting.is_empty(), "a shortcut the user placed is never sorted by the hourly check ({waiting:?})");
    }
}
