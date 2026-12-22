use super::{fence_of, layout, loader, render, update, view};
use crate::app::with;
use crate::domain::grid::Flow;
use crate::domain::inherit::Field;
use std::path::PathBuf;
use windows::Win32::Foundation::HWND;

pub fn reload(h: HWND) {
    let Some(f) = fence_of(h) else { return };
    if view(h, |v| v.desk_watch != super::tabs::desk_watch(&f.tabs)) == Some(true) {
        return super::bind(h);
    }
    loader::request(h, f.tabs);
}

pub(super) fn poll(h: HWND) {
    view(h, |v| v.blind.clone().into_iter().for_each(|i| _ = (!v.dirty.contains(&i)).then(|| v.dirty.push(i))));
    refresh(h);
}

pub(super) fn refresh(h: HWND) {
    let dirty = view(h, |v| std::mem::take(&mut v.dirty)).unwrap_or_default();
    if let Some(f) = fence_of(h) {
        loader::request(h, f.tabs.into_iter().enumerate().filter(|(i, _)| dirty.contains(i)).map(|(_, t)| t).collect());
    }
}

pub fn windows() -> Vec<HWND> {
    with(|a| a.views.iter().map(|v| v.hwnd).collect()).unwrap_or_default()
}

pub fn reload_all() {
    windows().into_iter().for_each(reload);
}

pub(super) fn set_icon(h: HWND, px: i32) {
    update(h, |f| f.set(Field::Icon, |l| l.icon = px));
    reload(h);
}

pub(super) fn index_at(h: HWND, p: (i32, i32)) -> Option<usize> {
    find(h, p, Flow::index_at)
}

pub(super) fn slot_at(h: HWND, p: (i32, i32)) -> Option<usize> {
    find(h, p, Flow::slot)
}

fn find(h: HWND, (x, y): (i32, i32), pick: fn(&Flow, (i32, i32)) -> Option<usize>) -> Option<usize> {
    let g = layout::geo_now(h);
    let shape = super::shape(h, g.grid_w());
    let (x0, y0, x1, y1) = g.rows();
    let (cx, cy) = g.to_content((x, y));
    with(|a| {
        let flow = layout::flow(a, h, g.grid_w(), shape)?;
        let v = a.view(h)?;
        ((x0..x1).contains(&x) && (y0..y1).contains(&y) && cy >= 0).then(|| pick(&flow, (cx, cy + v.scroll)))?
    })
    .flatten()
}

pub(super) fn item_at(h: HWND, p: (i32, i32)) -> Option<PathBuf> {
    let i = index_at(h, p)?;
    with(|a| a.view(h)?.items.get(i).map(|it| it.path.clone())).flatten()
}

pub(super) fn hover(h: HWND, i: Option<usize>) {
    if view(h, |v| std::mem::replace(&mut v.hover, i) != i) == Some(true) {
        render(h);
    }
}
