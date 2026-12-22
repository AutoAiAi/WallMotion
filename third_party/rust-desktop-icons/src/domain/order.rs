use serde::{Deserialize, Serialize};
use std::{cmp::Reverse, collections::HashMap};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash, Serialize, Deserialize)]
pub enum Sort {
    #[default]
    Name,
    Type,
    Date,
    Size,
    Custom,
    Created,
}

impl Sort {
    pub const ALL: [Sort; 6] = [Sort::Name, Sort::Type, Sort::Date, Sort::Created, Sort::Size, Sort::Custom];
}

#[derive(Clone, Debug, PartialEq)]
pub struct Meta {
    pub name: String,
    pub dir: bool,
    pub modified: u64,
    pub created: u64,
    pub size: u64,
}

impl Meta {
    fn key(&self) -> String {
        self.name.to_lowercase()
    }

    fn ext(&self) -> String {
        self.name.rsplit_once('.').map(|(_, e)| e.to_lowercase()).unwrap_or_default()
    }
}

pub fn arrange(items: &[Meta], (sort, desc): (Sort, bool), custom: &[String]) -> Vec<usize> {
    let mut idx: Vec<usize> = (0..items.len()).collect();
    idx.sort_by_cached_key(|&i| items[i].key());
    match sort {
        Sort::Name => {}
        Sort::Type => idx.sort_by_cached_key(|&i| (!items[i].dir, items[i].ext())),
        Sort::Date => idx.sort_by_key(|&i| Reverse(items[i].modified)),
        Sort::Created => idx.sort_by_key(|&i| Reverse(items[i].created)),
        Sort::Size => idx.sort_by_key(|&i| (items[i].dir, Reverse(items[i].size))),
        Sort::Custom => {
            let mut at = HashMap::with_capacity(custom.len());
            for (i, n) in custom.iter().enumerate() {
                at.entry(n.to_ascii_lowercase()).or_insert(i);
            }
            idx.sort_by_cached_key(|&i| at.get(&items[i].name.to_ascii_lowercase()).copied().unwrap_or(usize::MAX))
        }
    }
    if desc && sort != Sort::Custom {
        idx.reverse();
    }
    idx
}

pub fn rename(order: &mut [String], from: &str, to: &str) {
    order.iter_mut().filter(|n| n.eq_ignore_ascii_case(from)).for_each(|n| *n = to.to_string());
}

pub fn reorder(current: &[String], moved: &[String], before: Option<&str>) -> Vec<String> {
    let gone: std::collections::HashSet<String> = moved.iter().map(|m| m.to_ascii_lowercase()).collect();
    let has = |n: &str| gone.contains(&n.to_ascii_lowercase());
    let mut rest: Vec<String> = current.iter().filter(|n| !has(n)).cloned().collect();
    let at = before.filter(|b| !has(b)).and_then(|b| rest.iter().position(|n| n.eq_ignore_ascii_case(b))).unwrap_or(rest.len());
    rest.splice(at..at, moved.iter().cloned());
    rest
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Gap {
    Space,
    Line,
}

const SPACE: &str = "|space|";
const LINE: &str = "|line|";

pub fn gap(name: &str) -> Option<Gap> {
    let n = |p: &str| name.strip_prefix(p).is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit()));
    if n(SPACE) {
        Some(Gap::Space)
    } else if n(LINE) {
        Some(Gap::Line)
    } else {
        None
    }
}

pub fn gaps(order: &[String]) -> impl Iterator<Item = &String> {
    order.iter().filter(|n| gap(n).is_some())
}

pub fn add_gap(order: &[String], kind: Gap, before: Option<&str>) -> (Vec<String>, String) {
    let used: std::collections::HashSet<u64> = gaps(order).filter_map(|n| n.rsplit('|').next()?.parse().ok()).collect();
    let next = (1..).find(|n| !used.contains(n)).unwrap_or(0);
    let marker = format!("{}{next}", if kind == Gap::Space { SPACE } else { LINE });
    (reorder(order, std::slice::from_ref(&marker), before), marker)
}

pub fn insert_gap(saved: &[String], shown: Vec<String>, kind: Gap, before: Option<&str>) -> Vec<String> {
    add_gap(&keep_gaps(saved, shown), kind, before).0
}

pub fn keep_gaps(old: &[String], mut new: Vec<String>) -> Vec<String> {
    for (i, g) in old.iter().enumerate().filter(|(_, n)| gap(n).is_some()) {
        if new.contains(g) {
            continue;
        }
        let next = old[i + 1..].iter().find_map(|n| new.iter().position(|x| x.eq_ignore_ascii_case(n)));
        new.insert(next.unwrap_or(new.len()), g.clone());
    }
    new
}

#[cfg(test)]
mod tests {
    use super::*;

    fn m(name: &str, dir: bool, modified: u64) -> Meta {
        Meta { name: name.into(), dir, modified, created: 10 - modified, size: modified * 10 % 7 }
    }

    #[test]
    fn a_renamed_item_keeps_its_place() {
        let mut o: Vec<String> = ["a.txt", "B.txt", "c.txt"].map(String::from).to_vec();
        rename(&mut o, "b.TXT", "z.txt");
        assert_eq!(o, ["a.txt", "z.txt", "c.txt"]);
    }

    #[test]
    fn sorting() {
        let items = [m("b.txt", false, 3), m("A.png", false, 1), m("zeta", true, 2), m("c.png", false, 5)];
        assert_eq!(arrange(&items, (Sort::Name, false), &[]), vec![1, 0, 3, 2]);
        assert_eq!(arrange(&items, (Sort::Name, true), &[]), vec![2, 3, 0, 1]);
        assert_eq!(arrange(&items, (Sort::Created, false), &[]), vec![1, 2, 0, 3]);
        assert_eq!(arrange(&items, (Sort::Type, false), &[]), vec![2, 1, 3, 0]);
        assert_eq!(arrange(&items, (Sort::Date, false), &[]), vec![3, 0, 2, 1]);
        assert_eq!(arrange(&items, (Sort::Size, false), &[]), vec![1, 0, 3, 2]);
        let custom = ["c.png".to_string(), "zeta".into()];
        assert_eq!(arrange(&items, (Sort::Custom, false), &custom), vec![3, 2, 1, 0]);
        assert_eq!(arrange(&items, (Sort::Custom, true), &custom), vec![3, 2, 1, 0]);
        let dup = ["ZETA".to_string(), "b.TXT".into(), "zeta".into()];
        assert_eq!(arrange(&items, (Sort::Custom, false), &dup), vec![2, 0, 1, 3]);
    }

    #[test]
    fn reordering() {
        let cur: Vec<String> = ["a", "b", "c", "d"].map(String::from).to_vec();
        let mv = |m: &[&str], b| reorder(&cur, &m.iter().map(|s| s.to_string()).collect::<Vec<_>>(), b);
        assert_eq!(mv(&["d"], Some("b")), ["a", "d", "b", "c"]);
        assert_eq!(mv(&["a", "c"], Some("d")), ["b", "a", "c", "d"]);
        assert_eq!(mv(&["b"], None), ["a", "c", "d", "b"]);
        assert_eq!(mv(&["b"], Some("b")), ["a", "c", "d", "b"]);
        assert_eq!(mv(&["x"], Some("a")), ["x", "a", "b", "c", "d"]);
    }

    #[test]
    fn reordering_a_filtered_view_keeps_hidden_names() {
        let all: Vec<String> = ["a", "h1", "b", "h2", "c"].map(String::from).to_vec();
        let shown = |order: &[String]| order.iter().filter(|n| !n.starts_with('h')).cloned().collect::<Vec<_>>();
        let out = reorder(&all, &["c".into()], Some("b"));
        assert_eq!(out, ["a", "h1", "c", "b", "h2"]);
        assert_eq!(shown(&out), ["a", "c", "b"]);
        let out = reorder(&all, &["a".into()], None);
        assert_eq!(out.len(), all.len());
        assert_eq!(shown(&out), ["b", "c", "a"]);
    }

    #[test]
    fn a_gap_added_while_sorted_by_name_keeps_the_hidden_ones() {
        let saved: Vec<String> = ["a", "|space|1", "b"].map(String::from).to_vec();
        let shown: Vec<String> = ["a", "b"].map(String::from).to_vec();
        let out = insert_gap(&saved, shown, Gap::Space, Some("b"));
        assert_eq!(out, ["a", "|space|1", "|space|2", "b"], "the hidden gap keeps its place and the new one gets its own number");
    }

    #[test]
    fn gaps_are_names_no_file_can_have() {
        assert_eq!((gap("|space|1"), gap("|line|12")), (Some(Gap::Space), Some(Gap::Line)));
        assert!([gap("|space|"), gap("|space|x"), gap("space|1"), gap("a.txt"), gap("|line|-1")].iter().all(Option::is_none));
        let order: Vec<String> = ["a", "|space|1", "b"].map(String::from).to_vec();
        let (out, marker) = add_gap(&order, Gap::Line, Some("a"));
        assert_eq!((out, marker.as_str()), (["|line|2", "a", "|space|1", "b"].map(String::from).to_vec(), "|line|2"));
        let (out, _) = add_gap(&[], Gap::Space, None);
        assert_eq!(out, ["|space|1"]);
        let (out, _) = add_gap(&["|space|18446744073709551615".into()], Gap::Space, None);
        assert_eq!(out.len(), 2);
        let items = [m("a", false, 1), m("|space|1", false, 0), m("b", false, 2)];
        assert_eq!(arrange(&items, (Sort::Custom, false), &order), vec![0, 1, 2]);
    }

    #[test]
    fn a_sort_change_keeps_the_gaps_where_they_were() {
        let old: Vec<String> = ["a", "|space|1", "|line|2", "c", "b", "|space|3"].map(String::from).to_vec();
        let by_name: Vec<String> = ["a", "b", "c"].map(String::from).to_vec();
        let kept = keep_gaps(&old, by_name);
        assert_eq!(kept, ["a", "b", "|space|1", "|line|2", "c", "|space|3"]);
        assert_eq!(keep_gaps(&old, kept.clone()), kept);
        assert_eq!(keep_gaps(&["|space|1".into(), "gone".into()], vec!["x".into()]), ["x", "|space|1"]);
    }
}
