use super::Fence;

impl Fence {
    fn tab_after(&self, by: isize) -> Option<usize> {
        let i = self.tab.min(self.tabs.len().saturating_sub(1));
        i.checked_add_signed(by).filter(|j| *j < self.tabs.len())
    }

    pub fn can_move_tab(&self, by: isize) -> bool {
        self.tab_after(by).is_some()
    }

    pub fn move_tab(&mut self, by: isize) -> bool {
        let Some(j) = self.tab_after(by) else { return false };
        let i = self.tab.min(self.tabs.len() - 1);
        self.tabs.swap(i, j);
        self.tab = j;
        true
    }
}

#[cfg(test)]
mod tests {
    use crate::domain::{Fence, Look, Tab};

    fn three() -> Fence {
        let mut f = Fence::new(1, "A", (0, 0, 300, 200), Look::default());
        f.tabs.extend([2, 3].map(|id| Tab { id, title: id.to_string(), ..Tab::default() }));
        f
    }

    fn ids(f: &Fence) -> Vec<u64> {
        f.tabs.iter().map(|t| t.id).collect()
    }

    #[test]
    fn a_moved_tab_stays_shown_and_keeps_its_folder() {
        let mut f = three();
        f.tab = 1;
        assert!(f.move_tab(1));
        assert_eq!((ids(&f), f.active().id), (vec![1, 3, 2], 2));
        assert!(f.move_tab(-1) && f.move_tab(-1));
        assert_eq!((ids(&f), f.active().id), (vec![2, 1, 3], 2));
    }

    #[test]
    fn a_tab_never_moves_past_either_end() {
        let mut f = three();
        f.tab = 0;
        assert!(!f.can_move_tab(-1) && f.can_move_tab(1));
        assert!(!f.move_tab(-1));
        f.tab = 2;
        assert!(!f.can_move_tab(1) && !f.move_tab(1));
        f.tab = 9;
        assert!(f.can_move_tab(-1) && !f.can_move_tab(1));
        assert_eq!(ids(&f), vec![1, 2, 3]);
        let mut one = Fence::new(1, "A", (0, 0, 300, 200), Look::default());
        assert!(!one.can_move_tab(1) && !one.can_move_tab(-1) && !one.move_tab(1));
    }
}
