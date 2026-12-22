use super::{
    Look,
    columns::{self, Column, Mode},
    compat,
    inherit::Field,
    kind::Kind,
    matching::Expire,
    order::Sort,
    pins::Pin,
    screens::Rect,
    system::Sys,
};
use serde::{Deserialize, Serialize};
use std::path::PathBuf;

pub(super) fn clean(s: &str) -> String {
    s.chars().filter(|c| !c.is_control()).take(64).collect()
}

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Tab {
    pub id: u64,
    #[serde(deserialize_with = "compat::text")]
    pub title: String,
    pub portal: Option<PathBuf>,
    #[serde(deserialize_with = "compat::known")]
    pub kinds: Vec<Kind>,
    #[serde(deserialize_with = "compat::or_default")]
    pub sort: Sort,
    pub order: Vec<String>,
    #[serde(skip_serializing)]
    pub recycle: bool,
    #[serde(skip_serializing_if = "Vec::is_empty", deserialize_with = "compat::known")]
    pub system: Vec<Sys>,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    pub pins: Vec<Pin>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub expire: Option<Expire>,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub filter: String,
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    pub desc: bool,
    #[serde(skip_serializing_if = "Option::is_none", deserialize_with = "compat::or_default")]
    pub view: Option<Mode>,
    #[serde(skip_serializing_if = "Option::is_none", deserialize_with = "compat::some_known")]
    pub columns: Option<Vec<Column>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub note: Option<String>,
}

impl Tab {
    pub fn mode(&self, list: bool) -> Mode {
        self.view.unwrap_or(if list { Mode::List } else { Mode::Icons })
    }

    pub fn columns(&self) -> Vec<Column> {
        self.columns.clone().unwrap_or_else(columns::defaults)
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Fence {
    pub id: u64,
    #[serde(skip_serializing_if = "String::is_empty", deserialize_with = "compat::text")]
    pub title: String,
    #[serde(deserialize_with = "compat::int")]
    pub x: i32,
    #[serde(deserialize_with = "compat::int")]
    pub y: i32,
    #[serde(deserialize_with = "compat::int")]
    pub w: i32,
    #[serde(deserialize_with = "compat::int")]
    pub h: i32,
    pub rolled: bool,
    pub locked: bool,
    pub lock_items: bool,
    pub vertical: bool,
    #[serde(flatten)]
    pub look: Look,
    pub tabs: Vec<Tab>,
    #[serde(deserialize_with = "compat::index")]
    pub tab: usize,
    #[serde(default, deserialize_with = "compat::some_known")]
    pub custom: Option<Vec<Field>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub group: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub desktop: Option<String>,
}

impl Default for Fence {
    fn default() -> Self {
        Self {
            id: 0,
            title: String::new(),
            x: 100,
            y: 100,
            w: 360,
            h: 240,
            rolled: false,
            locked: false,
            lock_items: false,
            vertical: false,
            look: Look::default(),
            tabs: vec![],
            tab: 0,
            custom: None,
            group: None,
            desktop: None,
        }
    }
}

pub const TABS: usize = 64;

impl Fence {
    pub fn unrolled(&self) -> f32 {
        if self.rolled { 0. } else { 1. }
    }

    pub const MIN: (i32, i32) = (120, 80);

    pub fn bounded([x, y, w, h]: Rect) -> Rect {
        [x.clamp(-20_000, 20_000), y.clamp(-20_000, 20_000), w.clamp(Self::MIN.0, 10_000), h.clamp(Self::MIN.1, 10_000)]
    }

    pub fn add_tab(&mut self, tab: Tab) -> bool {
        if self.tabs.len() >= TABS {
            return false;
        }
        self.tabs.push(tab);
        self.tab = self.tabs.len() - 1;
        true
    }

    pub fn new(id: u64, title: &str, (x, y, w, h): (i32, i32, i32, i32), look: Look) -> Self {
        let tabs = vec![Tab { id, title: title.into(), ..Tab::default() }];
        Self { id, x, y, w, h, look, tabs, custom: Some(vec![]), ..Self::default() }
    }

    pub fn active(&self) -> &Tab {
        &self.tabs[self.tab.min(self.tabs.len() - 1)]
    }

    pub fn mode(&self) -> Mode {
        self.active().mode(self.look.list)
    }

    pub fn holds_items(&self) -> bool {
        self.tabs.iter().any(|t| t.note.is_none())
    }

    pub fn auto_height(&self) -> bool {
        self.look.auto_height && (!self.vertical || self.mode() == Mode::Icons)
    }

    pub fn active_mut(&mut self) -> &mut Tab {
        let i = self.tab.min(self.tabs.len() - 1);
        &mut self.tabs[i]
    }

    pub(super) fn sanitized(mut self) -> Self {
        [self.x, self.y, self.w, self.h] = Self::bounded([self.x, self.y, self.w, self.h]);
        self.look = self.look.sanitized();
        if self.tabs.is_empty() {
            self.tabs.push(Tab { id: self.id, title: std::mem::take(&mut self.title), ..Tab::default() });
        }
        self.title.clear();
        for t in &mut self.tabs {
            t.title = clean(&t.title);
            let mut seen = Vec::new();
            t.kinds.retain(|k| {
                !seen.contains(k) && {
                    seen.push(*k);
                    true
                }
            });
            t.columns = t.columns.take().map(columns::sanitized);
        }
        self.tab = self.tab.min(self.tabs.len() - 1);
        self
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_stale_active_tab_falls_back_to_the_last_one() {
        let mut f = Fence::new(1, "A", (0, 0, 300, 200), Look::default());
        f.tabs.push(Tab { id: 2, title: "B".into(), ..Tab::default() });
        f.tab = 7;
        assert_eq!(f.active().id, 2);
        f.active_mut().title = "Bis".into();
        assert_eq!((f.tabs[1].title.as_str(), f.tabs[0].title.as_str()), ("Bis", "A"));
        let f = f.sanitized();
        assert_eq!((f.tab, f.active().id), (1, 2));
        let g = Fence { id: 3, title: "Old\ttitle".into(), w: 5, h: 5, x: 99_999, ..Fence::default() }.sanitized();
        assert_eq!((g.tabs.len(), g.tabs[0].id, g.tabs[0].title.as_str(), g.title.as_str()), (1, 3, "Oldtitle", ""));
        assert_eq!((g.w, g.h, g.x), (Fence::MIN.0, Fence::MIN.1, 20_000));
        let t = &g.tabs[0];
        assert_eq!((t.mode(false), t.mode(true), t.columns()), (Mode::Icons, Mode::List, columns::defaults()));
        let t = Tab { view: Some(Mode::Details), columns: Some(vec![]), ..Tab::default() };
        assert_eq!((t.mode(true), t.columns()), (Mode::Details, vec![]));
        let json = r#"{"id":1,"view":"Gallery","columns":[{"col":"Size","w":90},{"col":"Rating","w":50},{"col":"Size","w":3}]}"#;
        let f: Fence = serde_json::from_str(&format!(r#"{{"id":1,"tabs":[{json}]}}"#)).unwrap();
        let t = &f.sanitized().tabs[0];
        assert_eq!((t.view, t.columns.clone()), (None, Some(vec![Column { col: columns::Col::Size, w: 90 }])));
    }

    #[test]
    fn auto_height_skips_side_bars_in_list_views() {
        let mut f = Fence::new(1, "A", (0, 0, 100, 100), Look::default());
        assert!(f.auto_height());
        f.vertical = true;
        assert!(f.auto_height());
        f.tabs[0].view = Some(Mode::Details);
        assert!(!f.auto_height());
        f.vertical = false;
        assert!(f.auto_height());
        f.look.auto_height = false;
        assert!(!f.auto_height());
    }

    #[test]
    fn a_fence_of_notes_holds_no_items() {
        let mut f = Fence::new(1, "A", (0, 0, 100, 100), Look::default());
        assert!(f.holds_items());
        f.tabs[0].note = Some(String::new());
        assert!(!f.holds_items());
        f.tabs.push(Tab { id: 2, portal: Some("C:\\x".into()), ..Tab::default() });
        assert!(f.holds_items(), "a portal or files tab beside the notes still holds items");
    }

    #[test]
    fn tabs_stop_at_the_limit() {
        let mut f = Fence::new(1, "A", (0, 0, 300, 200), Look::default());
        for id in 2..=TABS as u64 {
            assert!(f.add_tab(Tab { id, ..Tab::default() }));
        }
        assert_eq!((f.tabs.len(), f.tab, f.active().id), (TABS, TABS - 1, TABS as u64));
        assert!(!f.add_tab(Tab { id: 999, ..Tab::default() }));
        assert_eq!((f.tabs.len(), f.tab), (TABS, TABS - 1));
    }

    #[test]
    fn odd_numbers_and_null_titles_do_not_reject_the_fence() {
        let json = r#"{"id":1,"x":3000000000,"y":-3000000000,"w":300.5,"h":"tall","tab":-2,"title":null,"tabs":[{"id":1,"title":null},{"id":2,"title":5}]}"#;
        let f: Fence = serde_json::from_str(json).unwrap();
        assert_eq!((f.x, f.y, f.w, f.h, f.tab, f.title.as_str()), (i32::MAX, i32::MIN, 301, 0, 0, ""));
        assert_eq!((f.tabs[0].title.as_str(), f.tabs[1].title.as_str()), ("", ""));
        let f = f.sanitized();
        assert_eq!((f.x, f.y, f.w, f.h), (20_000, -20_000, 301, Fence::MIN.1));
        let f: Fence = serde_json::from_str(r#"{"id":1,"tabs":[{"id":1}]}"#).unwrap();
        assert_eq!((f.x, f.y, f.w, f.h), (100, 100, 360, 240));
    }
}
