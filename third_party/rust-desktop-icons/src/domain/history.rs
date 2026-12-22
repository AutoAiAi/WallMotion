use super::Config;
use std::path::PathBuf;

pub const CAP: usize = 20;

#[derive(Clone, Debug, PartialEq)]
pub enum Op {
    Moved(PathBuf, PathBuf),
    Created(PathBuf, u64),
}

#[derive(Clone, Debug, PartialEq)]
pub struct Step {
    pub before: Config,
    pub ops: Vec<Op>,
}

fn note(c: &Config, tab: u64) -> Option<&String> {
    c.fences.iter().flat_map(|f| &f.tabs).find(|t| t.id == tab)?.note.as_ref()
}

#[derive(Debug, Default)]
pub struct History {
    steps: Vec<Step>,
    open: Option<(Step, usize)>,
}

pub fn keep_tabs(mut before: Config, now: &Config) -> Config {
    for f in &mut before.fences {
        let shown = now.fences.iter().find(|n| n.id == f.id).map(|n| n.active().id);
        if let Some(i) = shown.and_then(|id| f.tabs.iter().position(|t| t.id == id)) {
            f.tab = i;
        }
    }
    before
}

fn changed(before: &Config, now: &Config) -> bool {
    if before == now {
        return false;
    }
    let mut same_tabs = before.clone();
    for (f, n) in same_tabs.fences.iter_mut().zip(&now.fences).filter(|(f, n)| f.id == n.id) {
        f.tab = n.tab;
    }
    same_tabs != *now
}

impl History {
    pub fn begin(&mut self, now: impl FnOnce() -> Option<Config>) -> bool {
        match &mut self.open {
            Some((_, depth)) => *depth += 1,
            None => match now() {
                Some(before) => self.open = Some((Step { before, ops: vec![] }, 1)),
                None => return false,
            },
        }
        true
    }

    pub fn suspend(&mut self) -> Option<(Step, usize)> {
        self.open.take()
    }

    pub fn resume(&mut self, held: Option<(Step, usize)>, recorded: bool, now: Option<Config>) {
        self.open = held.map(|(mut step, depth)| {
            if let Some(now) = now.filter(|_| recorded) {
                step.before = now;
            }
            (step, depth)
        });
    }

    pub fn note(&mut self, op: Op) {
        if let Some((step, _)) = &mut self.open {
            step.ops.push(op);
        }
    }

    pub fn end(&mut self, now: impl FnOnce() -> Option<Config>) -> bool {
        let Some((step, depth)) = self.open.take() else { return false };
        if depth > 1 {
            self.open = Some((step, depth - 1));
        } else if !step.ops.is_empty() || now().is_none_or(|now| changed(&step.before, &now)) {
            self.steps.push(step);
            self.trim();
            return true;
        }
        false
    }

    fn trim(&mut self) {
        let extra = self.steps.len().saturating_sub(CAP);
        self.steps.drain(..extra);
    }

    pub fn open(&self) -> bool {
        self.open.is_some()
    }

    pub fn under_open(&mut self, before: Config, tab: u64) {
        if self.open.as_ref().is_some_and(|(s, _)| note(&s.before, tab) != note(&before, tab)) {
            self.steps.push(Step { before, ops: vec![] });
            self.trim();
        }
    }

    pub fn under_last(&mut self, before: Config, tab: u64) {
        let Some(last) = self.steps.len().checked_sub(1) else { return };
        if note(&self.steps[last].before, tab) != note(&before, tab) {
            self.steps.insert(last, Step { before, ops: vec![] });
            self.trim();
        }
    }

    pub fn rebase(&mut self, now: &Config) {
        if let Some((step, _)) = &mut self.open {
            *step = Step { before: now.clone(), ops: vec![] };
        }
    }

    pub fn clear(&mut self, now: Option<&Config>) {
        self.steps.clear();
        match now {
            Some(c) => self.rebase(c),
            None => self.open = None,
        }
    }

    pub fn pop(&mut self) -> Option<Step> {
        self.steps.pop()
    }

    #[cfg(test)]
    pub fn held(&self) -> Option<&Config> {
        self.open.as_ref().map(|(s, _)| &s.before)
    }

    #[cfg(test)]
    pub fn count(&self) -> usize {
        self.steps.len()
    }

    pub fn any(&self) -> bool {
        !self.steps.is_empty()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_timer_running_during_a_menu_gets_its_own_step() {
        let (a, b) = (Config::default(), Config { lang: Some("fr".into()), ..Config::default() });
        let mut h = History::default();
        assert!(h.begin(|| Some(a.clone())));
        let held = h.suspend();
        assert!(h.begin(|| Some(a.clone())) && h.end(|| Some(b.clone())), "the automatic sort is a step of its own");
        h.resume(held, true, Some(b.clone()));
        h.note(Op::Created("menu.lnk".into(), 0));
        assert!(h.end(|| Some(b.clone())));
        assert_eq!(h.steps.len(), 2, "Ctrl+Z undoes the menu action alone, then the sort");
        assert_eq!(h.steps[1].before, b, "undoing the menu action keeps what the sort changed");
    }

    #[test]
    fn undo_finds_the_shown_tab_by_its_id() {
        use crate::domain::{Fence, Look, Tab};
        let mut f = Fence::new(1, "A", (0, 0, 9, 9), Look::default());
        f.tabs.push(Tab { id: 2, title: "B".into(), ..Tab::default() });
        let before = Config { fences: vec![f], ..Config::default() };
        let mut now = before.clone();
        now.fences[0].tabs.swap(0, 1);
        now.fences[0].tab = 1;
        let back = keep_tabs(before, &now);
        assert_eq!(back.fences[0].active().id, 1, "the tab shown before and after the move stays shown");
    }

    #[test]
    fn undo_keeps_the_tab_each_fence_shows_now() {
        use crate::domain::{Fence, Look, Tab};
        let mut f = Fence::new(1, "A", (0, 0, 9, 9), Look::default());
        f.tabs.push(Tab { id: 2, title: "B".into(), ..Tab::default() });
        let before = Config { fences: vec![f], ..Config::default() };
        let mut now = before.clone();
        now.fences[0].tab = 1;
        now.fences[0].tabs[0].title = "Renamed".into();
        let back = keep_tabs(before, &now);
        assert_eq!((back.fences[0].tab, back.fences[0].tabs[0].title.as_str()), (1, "A"), "the rename is undone, the tab switch is not");
    }

    #[test]
    fn switching_tabs_is_not_an_undo_step() {
        use crate::domain::{Fence, Look, Tab};
        let mut f = Fence::new(1, "A", (0, 0, 9, 9), Look::default());
        f.tabs.push(Tab { id: 2, title: "B".into(), ..Tab::default() });
        let before = Config { fences: vec![f], ..Config::default() };
        let mut h = History::default();
        let mut switched = before.clone();
        switched.fences[0].tab = 1;
        assert!(h.begin(|| Some(before.clone())) && !h.end(|| Some(switched.clone())), "Ctrl+Tab records nothing");
        let mut renamed = switched.clone();
        renamed.fences[0].tabs[1].title = "C".into();
        assert!(h.begin(|| Some(before.clone())) && h.end(|| Some(renamed)), "a real change with a tab switch is recorded");
    }

    #[test]
    fn a_step_needs_a_real_snapshot() {
        let mut h = History::default();
        assert!(!h.begin(|| None));
        h.note(Op::Created("z".into(), 0));
        h.end(|| Some(Config::default()));
        assert!(!h.any());
        assert!(h.begin(|| Some(Config::default())) && h.begin(|| None));
        h.end(|| None);
        h.end(|| None);
        assert!(h.pop().is_some_and(|s| s.before == Config::default() && s.ops.is_empty()));
    }

    #[test]
    fn steps_keep_what_changed_and_nest() {
        let (a, b) = (Config::default(), Config { auto_sort: false, ..Config::default() });
        let mut h = History::default();
        h.begin(|| Some(a.clone()));
        h.end(|| Some(a.clone()));
        assert!(!h.any());
        h.begin(|| Some(a.clone()));
        h.begin(|| Some(a.clone()));
        h.note(Op::Moved("x".into(), "y".into()));
        h.end(|| Some(a.clone()));
        h.end(|| Some(b.clone()));
        let s = h.pop().unwrap();
        assert_eq!((s.before, s.ops), (a.clone(), vec![Op::Moved("x".into(), "y".into())]));
        h.note(Op::Created("z".into(), 0));
        assert!(!h.any());
        for _ in 0..CAP + 5 {
            h.begin(|| Some(a.clone()));
            h.end(|| Some(b.clone()));
        }
        assert_eq!(h.steps.len(), CAP);
        let mut h = History::default();
        h.begin(|| Some(a.clone()));
        h.note(Op::Created("z".into(), 0));
        h.rebase(&b);
        h.end(|| Some(b.clone()));
        assert!(!h.any());
    }

    #[test]
    fn an_edit_in_progress_is_split_from_the_steps_made_meanwhile() {
        let cfg = |roll_ms, text: &str| {
            let tab = crate::domain::Tab { id: 7, note: Some(text.into()), ..Default::default() };
            Config { roll_ms, fences: vec![crate::domain::Fence { id: 1, tabs: vec![tab], ..Default::default() }], ..Config::default() }
        };
        let mut h = History::default();
        h.begin(|| Some(cfg(1, "a")));
        assert!(h.end(|| Some(cfg(2, "a"))));
        h.under_last(cfg(0, ""), 7);
        h.under_last(cfg(5, "a"), 7);
        h.begin(|| Some(cfg(2, "ab")));
        h.under_open(cfg(3, "ab"), 7);
        h.under_open(cfg(4, "a"), 7);
        assert!(!h.end(|| Some(cfg(2, "ab"))));
        h.under_open(cfg(9, ""), 7);
        let befores: Vec<u32> = std::iter::from_fn(|| h.pop()).map(|s| s.before.roll_ms).collect();
        assert_eq!(befores, [4, 1, 0], "only a change of the note's own text makes a step, under the step made meanwhile");
        assert!(!h.open());
    }

    #[test]
    fn oldest_steps_go_first_and_undo_is_last_in_first_out() {
        let cfg = |roll_ms| Config { roll_ms, ..Config::default() };
        let mut h = History::default();
        h.end(|| Some(cfg(1)));
        h.rebase(&cfg(1));
        assert!(!h.any());
        for n in 0..CAP as u32 + 3 {
            h.begin(|| Some(cfg(n)));
            h.end(|| Some(cfg(n + 1)));
        }
        let befores: Vec<u32> = std::iter::from_fn(|| h.pop()).map(|s| s.before.roll_ms).collect();
        assert_eq!(befores, (3..CAP as u32 + 3).rev().collect::<Vec<_>>());
        h.begin(|| Some(cfg(1)));
        h.rebase(&cfg(5));
        h.note(Op::Created("a".into(), 0));
        h.end(|| Some(cfg(5)));
        assert_eq!(h.pop().map(|s| (s.before.roll_ms, s.ops.len())), Some((5, 1)));
    }

    #[test]
    fn clear_forgets_every_step_and_the_open_one() {
        let (a, b) = (Config::default(), Config { auto_sort: false, ..Config::default() });
        let mut h = History::default();
        h.begin(|| Some(a.clone()));
        h.end(|| Some(b.clone()));
        h.begin(|| Some(b.clone()));
        h.note(Op::Created("z".into(), 0));
        h.clear(Some(&a));
        h.end(|| Some(a.clone()));
        assert!(!h.any());
        h.begin(|| Some(b.clone()));
        h.clear(None);
        h.end(|| Some(a.clone()));
        assert!(!h.any(), "a clear without a snapshot drops the open step");
        h.begin(|| Some(a.clone()));
        h.end(|| Some(b.clone()));
        assert!(h.any(), "steps after a clear are recorded");
    }

    #[test]
    fn nested_steps_close_with_the_outermost_one() {
        let (c, mut h) = (Config::default(), History::default());
        assert!(!h.any());
        h.begin(|| Some(c.clone()));
        h.begin(|| Some(c.clone()));
        h.note(Op::Created("a".into(), 0));
        h.end(|| Some(c.clone()));
        assert!(!h.any());
        h.note(Op::Created("b".into(), 0));
        h.end(|| Some(c.clone()));
        assert!(h.any());
        assert_eq!(h.pop().unwrap().ops.len(), 2);
        h.end(|| Some(c.clone()));
        assert!(!h.any());
    }
}
