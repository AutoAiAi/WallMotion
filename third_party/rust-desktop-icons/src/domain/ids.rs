use super::{Config, TABS, Tab};
use std::collections::HashSet;

pub struct Ids {
    used: HashSet<u64>,
    next: u64,
}

impl Ids {
    pub fn take(&mut self) -> u64 {
        loop {
            let id = self.next;
            self.next = self.next.checked_add(1).unwrap_or(1);
            if id > 0 && self.used.insert(id) {
                return id;
            }
        }
    }
}

impl Config {
    pub fn ids(&self, extra: &[u64]) -> Ids {
        let saved = self.layouts.iter().chain(self.snapshots.iter().map(|s| &s.layout)).flat_map(|l| l.fences.iter().map(|(id, _)| *id));
        let used: HashSet<u64> =
            self.fences.iter().flat_map(|f| f.tabs.iter().map(|t| t.id).chain([f.id])).chain(extra.iter().copied()).chain(saved).collect();
        let next = used.iter().max().map_or(1, |m| m.checked_add(1).unwrap_or(1));
        Ids { used, next }
    }

    pub fn remove_fence(&mut self, id: u64) {
        self.fences.retain(|f| f.id != id);
        self.sanitize_rules();
    }

    pub fn remove_tab(&mut self, fence: u64, tab: u64) {
        if let Some(f) = self.fences.iter_mut().find(|f| f.id == fence && f.tabs.len() > 1)
            && let Some(i) = f.tabs.iter().position(|t| t.id == tab)
        {
            f.tabs.remove(i);
            f.tab = if i < f.tab { f.tab - 1 } else { f.tab }.min(f.tabs.len() - 1);
        }
        self.sanitize_rules();
    }

    pub fn next_id(&self, taken: &[u64]) -> u64 {
        self.ids(taken).take()
    }

    pub(super) fn sanitize_ids(&mut self) {
        let mut kept = HashSet::new();
        for files in [true, false] {
            for f in &mut self.fences {
                f.tabs.retain_mut(|t| {
                    if t.files() != files {
                        return true;
                    }
                    let unique = t.id > 0 && kept.insert(t.id);
                    if !unique {
                        t.id = 0;
                    }
                    unique || !files
                });
            }
        }
        self.fences.iter_mut().for_each(|f| f.tabs.truncate(TABS));
        let mut ids = self.ids(&kept.iter().copied().collect::<Vec<_>>());
        for f in &mut self.fences {
            f.tabs.iter_mut().filter(|t| t.id == 0).for_each(|t| t.id = ids.take());
            if f.tabs.is_empty() {
                let id = if kept.insert(f.id) { f.id } else { ids.take() };
                f.tabs.push(Tab { id, ..Tab::default() });
            }
            f.tab = f.tab.min(f.tabs.len() - 1);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::domain::{
        Fence, Look,
        matching::{Expire, NameRule},
    };

    #[test]
    fn removing_a_fence_or_tab_drops_the_rules_that_target_it() {
        let mut a = Fence::new(1, "A", (0, 0, 100, 100), Look::default());
        a.tabs.push(Tab { id: 5, expire: Some(Expire { days: 30, fence: 2, tab: 2 }), ..Tab::default() });
        a.tabs.push(Tab { id: 6, ..Tab::default() });
        let rule = |f, t| NameRule { pattern: "facture*".into(), fence: f, tab: t };
        let mut c = Config {
            fences: vec![a, Fence::new(2, "B", (0, 0, 100, 100), Look::default())],
            name_rules: vec![rule(2, 2), rule(1, 6)],
            ..Config::default()
        };
        c.remove_tab(1, 6);
        assert_eq!((c.fences[0].tabs.len(), c.name_rules.len()), (2, 1));
        c.remove_fence(2);
        assert_eq!((c.name_rules.len(), c.fences[0].tabs[1].expire, c.next_id(&[])), (0, None, 6));
        c.remove_tab(1, 1);
        c.remove_tab(1, 5);
        assert_eq!(c.fences[0].tabs.len(), 1);
    }

    #[test]
    fn ids_kept_by_saved_layouts_are_never_reused() {
        let mut c = Config { fences: vec![fence(1, &[(2, "A")])], ..Config::default() };
        c.snapshots.push(crate::domain::layouts::Snapshot {
            name: "Work".into(),
            layout: crate::domain::layouts::Layout { screens: vec![], fences: vec![(9, [0, 0, 10, 10])] },
        });
        c.layouts.push(crate::domain::layouts::Layout { screens: vec![], fences: vec![(12, [0, 0, 10, 10])] });
        assert_eq!(c.next_id(&[]), 13);
    }

    #[test]
    fn a_note_or_portal_tab_sharing_an_id_gets_a_new_one() {
        let mut c =
            Config { fences: vec![fence(1, &[(2, "A")]), fence(3, &[(2, "Note"), (2, "Portal"), (2, "Files")])], ..Config::default() };
        c.fences[1].tabs[0].note = Some("milk".into());
        c.fences[1].tabs[1].portal = Some("D:\\Photos".into());
        c.sanitize_ids();
        let tabs = &c.fences[1].tabs;
        assert_eq!(tabs.iter().map(|t| t.title.as_str()).collect::<Vec<_>>(), ["Note", "Portal"]);
        assert!(tabs.iter().all(|t| t.id > 3) && tabs[0].id != tabs[1].id && tabs[0].note.as_deref() == Some("milk"));
    }

    #[test]
    fn a_files_tab_keeps_its_id_over_an_earlier_note_and_its_folder_is_never_orphaned() {
        let mut c = Config { fences: vec![fence(1, &[(2, "Note")]), fence(3, &[(2, "Files")])], ..Config::default() };
        c.fences[0].tabs[0].note = Some("milk".into());
        c.sanitize_ids();
        assert_eq!((c.fences[1].tabs[0].title.as_str(), c.fences[1].tabs[0].id), ("Files", 2));
        assert!(c.fences[0].tabs[0].id != 2 && c.fences[0].tabs[0].note.as_deref() == Some("milk"));
        let mut n = Config { fences: vec![fence(1, &[(2, "Note")])], ..Config::default() };
        n.fences[0].tabs[0].note = Some("x".into());
        assert_eq!(n.orphans(&[2]), [2]);
        n.recover(&[2], "R", (0, 0));
        let ids: Vec<u64> = n.fences.iter().flat_map(|f| &f.tabs).map(|t| t.id).collect();
        assert_eq!((ids.len(), ids.iter().collect::<HashSet<_>>().len(), n.fences[1].tabs[0].id), (2, 2, 2));
    }

    #[test]
    fn removing_a_tab_before_the_active_one_keeps_the_same_tab_active() {
        let mut c = Config { fences: vec![fence(1, &[(1, "A"), (2, "B"), (3, "C")])], ..Config::default() };
        c.fences[0].tab = 1;
        c.remove_tab(1, 1);
        assert_eq!(c.fences[0].active().id, 2);
        c.remove_tab(1, 3);
        assert_eq!(c.fences[0].active().id, 2);
        c.fences[0].tabs.push(Tab { id: 4, ..Tab::default() });
        c.fences[0].tab = 0;
        c.remove_tab(1, 4);
        assert_eq!((c.fences[0].tab, c.fences[0].active().id), (0, 2));
    }

    fn fence(id: u64, tabs: &[(u64, &str)]) -> Fence {
        let tabs = tabs.iter().map(|&(id, title)| Tab { id, title: title.into(), ..Tab::default() }).collect();
        Fence { id, tabs, ..Fence::default() }
    }

    fn tabs(c: &Config) -> Vec<(u64, Vec<u64>)> {
        c.fences.iter().map(|f| (f.id, f.tabs.iter().map(|t| t.id).collect())).collect()
    }

    #[test]
    fn an_emptied_fence_never_takes_a_later_fence_tab() {
        let c = Config { fences: vec![fence(1, &[(3, "")]), fence(2, &[(3, "")]), fence(4, &[(2, "Work")])], ..Config::default() };
        let c = c.sanitized();
        assert_eq!(tabs(&c), vec![(1, vec![3]), (2, vec![5]), (4, vec![2])]);
        assert_eq!(c.tab(4, 2).unwrap().title, "Work");
        assert_eq!(c.clone().sanitized(), c);
        let c = Config { fences: vec![fence(1, &[(3, "")]), fence(2, &[(3, "")])], ..Config::default() }.sanitized();
        assert_eq!(tabs(&c), vec![(1, vec![3]), (2, vec![2])]);
    }

    #[test]
    fn huge_ids_never_wrap_to_zero() {
        let c = Config { fences: vec![fence(u64::MAX, &[(u64::MAX - 1, "")]), fence(1, &[(1, "")])], ..Config::default() };
        assert_eq!(c.next_id(&[]), 2);
        let mut ids = c.ids(&[2, 3]);
        assert_eq!((ids.take(), ids.take()), (4, 5));
        let c = Config { fences: vec![fence(u64::MAX, &[(u64::MAX, ""), (u64::MAX, "")]), fence(9, &[(u64::MAX, "")])], ..c };
        let c = c.sanitized();
        assert_eq!(tabs(&c), vec![(u64::MAX, vec![u64::MAX]), (9, vec![9])]);
        assert_eq!(Config::default().next_id(&[]), 1);
    }

    #[test]
    fn a_fence_keeps_at_most_64_tabs() {
        let many: Vec<(u64, &str)> = (1..=80).map(|id| (id, "")).collect();
        let c = Config { fences: vec![fence(1, &many), Fence::new(100, "B", (0, 0, 300, 200), Look::default())], ..Config::default() };
        let c = c.sanitized();
        assert_eq!((c.fences[0].tabs.len(), c.fences[1].tabs.len()), (TABS, 1));
        assert_eq!(c.next_id(&[]), 101);
    }

    #[test]
    fn removing_the_active_last_tab_selects_the_new_last_one() {
        let mut c = Config { fences: vec![fence(1, &[(1, "a"), (2, "b"), (3, "c")])], ..Config::default() };
        c.fences[0].tab = 2;
        c.remove_tab(1, 3);
        assert_eq!(c.fences[0].tab, 1);
    }

    #[test]
    fn a_folder_left_on_disk_is_never_reused() {
        let mut c = Config { fences: vec![fence(1, &[(1, "A")])], ..Config::default() };
        assert_eq!((c.next_id(&[]), c.next_id(&[2, 3])), (2, 4), "fences/2 and fences/3 still hold files");
        let d = c.duplicate(1, [0, 0, 1000, 800], 10, &[2, 3]).unwrap();
        assert!(d.id > 3 && d.tabs.iter().all(|t| t.id > 3));
    }
}
