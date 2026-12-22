mod follow;
pub mod journal;
mod slots;

use super::{Config, Tab};
pub use follow::{GRACE_MS, Listing, Missing};
use serde::{Deserialize, Serialize};
pub use slots::{Wall, clear_spot, corner_slot, covered, free_slots};
use std::{
    collections::HashSet,
    path::{Path, PathBuf},
};

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Pin {
    pub path: PathBuf,
    pub id: u64,
}

pub fn key(p: &Path) -> String {
    p.to_string_lossy().to_lowercase()
}

pub fn keys<'a>(paths: impl IntoIterator<Item = &'a PathBuf>) -> HashSet<String> {
    paths.into_iter().map(|p| key(p)).collect()
}

impl Tab {
    pub fn pin_keys(&self) -> HashSet<String> {
        keys(self.pins.iter().map(|p| &p.path))
    }
}

impl Config {
    pub fn pinned(&self) -> Vec<PathBuf> {
        self.fences.iter().flat_map(|f| &f.tabs).flat_map(|t| &t.pins).map(|p| p.path.clone()).collect()
    }

    pub fn pin_keys(&self) -> HashSet<String> {
        self.fences.iter().flat_map(|f| &f.tabs).flat_map(|t| &t.pins).map(|p| key(&p.path)).collect()
    }

    pub fn unpin(&mut self, paths: &[PathBuf]) {
        let gone = keys(paths);
        for t in self.fences.iter_mut().flat_map(|f| f.tabs.iter_mut()) {
            t.pins.retain(|p| !gone.contains(&key(&p.path)));
        }
    }

    pub fn repin(&mut self, from: &Path, to: &Path) -> bool {
        let k = key(from);
        let mut hit = false;
        for p in self.fences.iter_mut().flat_map(|f| f.tabs.iter_mut()).flat_map(|t| t.pins.iter_mut()).filter(|p| key(&p.path) == k) {
            (p.path, hit) = (to.to_path_buf(), true);
        }
        hit
    }

    pub fn pin(&mut self, fence: u64, tab: u64, pins: Vec<Pin>) {
        let paths: Vec<PathBuf> = pins.iter().map(|p| p.path.clone()).collect();
        self.unpin(&paths);
        if let Some(t) = self.tab_mut(fence, tab) {
            t.pins.extend(pins);
        }
    }
}

#[cfg(test)]
fn pin(p: &str, id: u64) -> Pin {
    Pin { path: p.into(), id }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn is_pinned(c: &Config, p: &Path) -> bool {
        c.pin_keys().contains(&key(p))
    }
    use crate::domain::{Fence, Look};

    #[test]
    fn pins_move_between_tabs() {
        let mut a = Fence::new(1, "A", (0, 0, 200, 200), Look::default());
        a.tabs.push(Tab { id: 5, ..Tab::default() });
        let mut c = Config { fences: vec![a], ..Config::default() };
        c.pin(1, 1, vec![pin("D:\\a.txt", 1), pin("D:\\b.txt", 2)]);
        c.pin(1, 5, vec![pin("d:\\A.txt", 1)]);
        assert_eq!(c.tab(1, 1).unwrap().pins, vec![pin("D:\\b.txt", 2)]);
        assert!(c.tab(1, 5).unwrap().pin_keys().contains(&key(Path::new("D:\\a.txt"))) && is_pinned(&c, Path::new("D:\\B.TXT")));
        c.unpin(&["D:\\b.txt".into()]);
        assert_eq!(c.pinned(), vec![PathBuf::from("d:\\A.txt")]);
        let json = serde_json::to_string(&c).unwrap();
        assert_eq!(serde_json::from_str::<Config>(&json).unwrap().sanitized().pinned(), c.pinned());
    }

    #[test]
    fn a_renamed_pinned_icon_keeps_its_pin() {
        let mut c = Config { fences: vec![Fence::new(1, "A", (0, 0, 9, 9), Look::default())], ..Config::default() };
        c.fences[0].tabs[0].pins.push(Pin { path: "D:\\Desk\\a.txt".into(), id: 3 });
        assert!(c.repin(Path::new("d:\\desk\\A.TXT"), Path::new("D:\\Desk\\b.txt")));
        assert_eq!(c.fences[0].tabs[0].pins, vec![Pin { path: "D:\\Desk\\b.txt".into(), id: 3 }]);
        assert!(!c.repin(Path::new("D:\\Desk\\a.txt"), Path::new("D:\\x")));
    }

    #[test]
    fn pins_are_found_only_where_they_are() {
        let mut c = Config { fences: vec![Fence::new(1, "A", (0, 0, 9, 9), Look::default())], ..Config::default() };
        c.fences[0].tabs[0].pins = vec![pin("D:\\a.txt", 1), pin("D:\\Été.txt", 2)];
        assert!(is_pinned(&c, Path::new("d:\\A.TXT")) && !is_pinned(&c, Path::new("D:\\b.txt")));
        assert!(is_pinned(&c, Path::new("d:\\éTÉ.txt")) && !Tab::default().pin_keys().contains(&key(Path::new("D:\\a.txt"))));
        let set = c.pin_keys();
        assert!(set.contains(&key(Path::new("D:\\A.TXT"))) && set.contains("d:\\été.txt") && set.len() == 2);
        assert_eq!(keys(&[PathBuf::from("X:\\A"), PathBuf::from("x:\\a")]).len(), 1);
    }
}
