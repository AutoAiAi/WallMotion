use super::{Config, Fence, TABS, Tab};

impl Config {
    pub fn orphans(&self, dirs: &[u64]) -> Vec<u64> {
        let known: Vec<u64> = self.fences.iter().flat_map(|f| &f.tabs).filter(|t| t.files()).map(|t| t.id).collect();
        let mut out: Vec<u64> = dirs.iter().copied().filter(|d| *d > 0 && !known.contains(d)).collect();
        out.sort_unstable();
        out.dedup();
        out
    }

    pub fn recover(&mut self, dirs: &[u64], title: &str, at: (i32, i32)) -> Option<u64> {
        let name = |k: usize| if k == 0 { title.to_string() } else { format!("{title} {}", k + 1) };
        let tabs = self.orphans(dirs).into_iter().enumerate().map(|(k, d)| Tab { id: d, title: name(k), ..Tab::default() }).collect();
        self.gather(tabs, at)
    }

    pub fn gather(&mut self, tabs: Vec<Tab>, at: (i32, i32)) -> Option<u64> {
        let taken: Vec<u64> = tabs.iter().map(|t| t.id).collect();
        let mut ids = self.ids(&taken);
        let mut first = None;
        for (n, chunk) in tabs.chunks(TABS).enumerate() {
            let (id, shift) = (ids.take(), 24 * n as i32);
            let tabs = chunk.to_vec();
            let look = self.look.clone();
            self.fences.push(Fence { id, x: at.0 + shift, y: at.1 + shift, tabs, custom: Some(vec![]), look, ..Fence::default() });
            first.get_or_insert(id);
        }
        self.sanitize_ids();
        first
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn orphan_folders_come_back_in_one_fence() {
        let mut c = Config { fences: vec![Fence::new(1, "A", (0, 0, 300, 200), Default::default())], ..Config::default() };
        c.fences[0].tabs.push(Tab { id: 7, portal: Some("C:\\x".into()), ..Tab::default() });
        assert_eq!(c.orphans(&[1, 0]), Vec::<u64>::new());
        assert_eq!(c.recover(&[1], "Recovered", (10, 20)), None);
        assert_eq!(c.orphans(&[9, 7, 3, 9, 1]), vec![3, 7, 9]);
        let id = c.recover(&[9, 7, 3, 1], "Recovered", (10, 20)).unwrap();
        let f = c.fence(id).unwrap().clone();
        assert_eq!((id, f.x, f.y, f.look.clone()), (10, 10, 20, c.look.clone()));
        let tabs = f.tabs.iter().map(|t| (t.id, t.title.as_str())).collect::<Vec<_>>();
        assert_eq!(tabs, vec![(3, "Recovered"), (7, "Recovered 2"), (9, "Recovered 3")]);
        assert_eq!((c.fences[0].tabs[1].id, c.fences[0].tabs[1].portal.is_some()), (11, true));
        assert!(c.orphans(&[9, 7, 3, 1]).is_empty() && c.next_id(&[]) == 12);
        assert_eq!(c.clone().sanitized(), c);
    }

    #[test]
    fn many_orphans_fill_several_fences() {
        let mut c = Config::default();
        let dirs: Vec<u64> = (1..=100).chain([u64::MAX]).collect();
        let id = c.recover(&dirs, "R", (0, 0)).unwrap();
        let placed = c.fences.iter().map(|f| (f.id, f.tabs.len(), f.x, f.y)).collect::<Vec<_>>();
        assert_eq!(placed, vec![(id, TABS, 0, 0), (id + 1, 37, 24, 24)]);
        assert_eq!((id, c.fences[1].tabs[0].title.as_str()), (101, "R 65"));
        assert_eq!(c.clone().sanitized(), c);
    }

    #[test]
    fn the_recovered_fence_follows_the_default_look() {
        let mut c = Config::default();
        c.look.color = 0x123456;
        let id = c.recover(&[4], "R", (0, 0)).unwrap();
        assert_eq!(c.fence(id).unwrap().look.color, 0x123456);
    }
}
