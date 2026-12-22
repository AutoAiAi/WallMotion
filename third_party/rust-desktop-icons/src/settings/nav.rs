use super::pages::target;
use crate::{app::App, i18n::T, layered::glyph as g};
use std::ops::Range;

pub const GROUPS: [(T, char); 2] = [(T::LookMenu, g::TINT), (T::Behavior, g::MOUSE)];

pub const PAGES: [(T, char, Option<usize>); 11] = [
    (T::General, g::SETTINGS, None),
    (T::Fences, g::COLOR, Some(0)),
    (T::IconsPage, g::SIZE, Some(0)),
    (T::TitleBar, g::TAB, Some(0)),
    (T::Fences, g::HEIGHT, Some(1)),
    (T::Opening, g::OPEN, Some(1)),
    (T::ItemMenu, g::LABEL, Some(1)),
    (T::Desktop, g::PC, Some(1)),
    (T::Rules, g::SYNC, Some(1)),
    (T::Shortcuts, g::KEYBOARD, None),
    (T::Privacy, g::HIDE, None),
];

pub(super) const OWN: Range<usize> = 1..6;
pub(super) const ICONS: usize = 2;
pub(super) const OPENING: usize = 5;

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Nav {
    Page(usize),
    Group(usize),
}

pub fn entries(pages: &[usize]) -> Vec<Nav> {
    let mut out = vec![];
    for (k, &p) in pages.iter().enumerate() {
        let group = PAGES[p].2;
        if let Some(g) = group.filter(|_| k == 0 || PAGES[pages[k - 1]].2 != group) {
            out.push(Nav::Group(g));
        }
        out.push(Nav::Page(p));
    }
    out
}

pub fn breaks(list: &[Nav]) -> Vec<bool> {
    let section = |e: &Nav| match *e {
        Nav::Page(p) => PAGES[p].2,
        Nav::Group(g) => Some(g),
    };
    (0..list.len()).map(|i| i > 0 && (matches!(list[i], Nav::Group(_)) || section(&list[i]) != section(&list[i - 1]))).collect()
}

pub fn allowed(a: &App) -> Vec<usize> {
    match target(a) {
        Some(f) => OWN.filter(|p| f.holds_items() || ![ICONS, OPENING].contains(p)).collect(),
        None => (0..PAGES.len()).collect(),
    }
}

pub fn current(a: &App) -> usize {
    let (pages, page) = (allowed(a), a.panel.as_ref().map_or(0, |p| p.page));
    if pages.contains(&page) { page } else { pages[0] }
}

pub fn sidebar(a: &App) -> Vec<Nav> {
    entries(&allowed(a))
}
