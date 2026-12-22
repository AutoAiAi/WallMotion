use super::{Config, Sort, Tab, kind::Kind};
use serde::{Deserialize, Serialize};
use std::path::PathBuf;

pub const AGES: [u32; 7] = [7, 14, 30, 60, 90, 180, 365];

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct NameRule {
    pub pattern: String,
    pub fence: u64,
    pub tab: u64,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Expire {
    pub days: u32,
    pub fence: u64,
    pub tab: u64,
}

pub fn patterns(text: &str) -> Vec<String> {
    let mut out: Vec<String> = vec![];
    for p in text.split([';', ',']).map(str::trim).filter(|p| !p.is_empty()) {
        if !out.iter().any(|o| o.to_lowercase() == p.to_lowercase()) {
            out.push(p.to_string());
        }
    }
    out
}

pub fn glob(pattern: &str, name: &str) -> bool {
    let (p, n): (Vec<char>, Vec<char>) = (pattern.to_lowercase().chars().collect(), name.to_lowercase().chars().collect());
    let (mut pi, mut ni, mut star, mut mark) = (0, 0, None, 0);
    while ni < n.len() {
        if pi < p.len() && (p[pi] == '?' || p[pi] == n[ni]) {
            (pi, ni) = (pi + 1, ni + 1);
        } else if pi < p.len() && p[pi] == '*' {
            (star, mark, pi) = (Some(pi), ni, pi + 1);
        } else if let Some(s) = star {
            (pi, mark, ni) = (s + 1, mark + 1, mark + 1);
        } else {
            return false;
        }
    }
    p[pi..].iter().all(|c| *c == '*')
}

pub fn expired(age_secs: u64, days: u32) -> bool {
    days > 0 && age_secs >= days as u64 * 86_400
}

impl Config {
    pub fn place_name(&self, fence: u64, tab: u64) -> String {
        self.fences.iter().find(|f| f.id == fence).map_or_else(String::new, |f| super::search::place(f, tab))
    }

    pub fn targets(&self) -> Vec<(u64, u64, String)> {
        self.fences
            .iter()
            .flat_map(|f| f.tabs.iter().filter(|t| t.files()).map(move |t| (f.id, t.id, super::search::place(f, t.id))))
            .collect()
    }

    pub fn target_for(&self, name: &str, kinds: &[Kind]) -> Option<(u64, u64)> {
        self.name_target(name).or_else(|| self.rule_for(kinds))
    }

    pub fn move_targets(&self, here: Option<(u64, u64)>) -> Vec<(u64, Tab, String)> {
        self.fences
            .iter()
            .flat_map(|f| f.tabs.iter().filter(|t| t.note.is_none()).map(move |t| (f.id, t.clone(), super::search::place(f, t.id))))
            .filter(|(f, t, _)| Some((*f, t.id)) != here)
            .collect()
    }

    pub fn name_target(&self, name: &str) -> Option<(u64, u64)> {
        self.name_rules.iter().find(|r| !r.pattern.trim().is_empty() && glob(r.pattern.trim(), name)).map(|r| (r.fence, r.tab))
    }

    pub fn expiring(&self) -> Vec<(u64, u64, Expire)> {
        self.fences
            .iter()
            .flat_map(|f| f.tabs.iter().filter_map(move |t| t.expire.map(|e| (f.id, t.id, e))))
            .filter(|(f, t, e)| (*f, *t) != (e.fence, e.tab) && self.tab(e.fence, e.tab).is_some())
            .collect()
    }

    pub fn due(&self) -> Vec<(u64, u64, Expire)> {
        self.expiring().into_iter().filter(|(f, ..)| self.fence(*f).is_some_and(|f| !f.lock_items)).collect()
    }

    pub fn loops_back(&self, src: (u64, u64), to: (u64, u64)) -> bool {
        let mut at = to;
        for _ in 0..=self.fences.iter().map(|f| f.tabs.len()).sum::<usize>() {
            if at == src {
                return true;
            }
            let Some(e) = self.tab(at.0, at.1).and_then(|t| t.expire) else { return false };
            at = (e.fence, e.tab);
        }
        false
    }

    pub(super) fn sanitize_rules(&mut self) {
        let exists = |c: &Config, f: u64, t: u64| c.tab(f, t).is_some_and(|t| t.files());
        let rules = std::mem::take(&mut self.name_rules);
        self.name_rules = rules.into_iter().filter(|r| exists(self, r.fence, r.tab)).collect();
        let valid: Vec<(u64, u64)> = self.targets().into_iter().map(|(f, t, _)| (f, t)).collect();
        for t in self.fences.iter_mut().flat_map(|f| f.tabs.iter_mut()) {
            t.expire = t.expire.filter(|e| e.days > 0 && t.files() && valid.contains(&(e.fence, e.tab)));
        }
        let ages: Vec<((u64, u64), (u64, u64))> = self.expiring().into_iter().map(|(f, t, e)| ((f, t), (e.fence, e.tab))).collect();
        for (src, to) in ages {
            if self.loops_back(src, to) {
                self.tab_mut(src.0, src.1).iter_mut().for_each(|t| t.expire = None);
            }
        }
    }
}

impl Tab {
    pub fn shows(&self, name: &str) -> bool {
        let pats = patterns(&self.filter);
        pats.is_empty() || pats.iter().any(|p| glob(p, name))
    }

    pub fn browsing(self, dir: PathBuf) -> Tab {
        let sort = if self.sort == Sort::Custom { Sort::Name } else { self.sort };
        Tab { portal: Some(dir), system: vec![], pins: vec![], order: vec![], sort, ..self }
    }
}

#[cfg(test)]
#[path = "matching_tests.rs"]
mod tests;
