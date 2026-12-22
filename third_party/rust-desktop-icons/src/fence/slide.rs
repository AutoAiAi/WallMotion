use super::{anim, layout, pacer, render, view};
use crate::{
    app::{View, with},
    domain::slide::{self, Live, Slide},
    win::now_ms,
};
use std::path::PathBuf;
use windows::Win32::Foundation::HWND;

pub(super) fn begin(h: HWND, moved: &[PathBuf]) {
    let ok = !moved.is_empty() && super::browse::current(h).is_none() && !super::press::locked(h);
    view(h, |v| {
        let ok = ok && v.filter.is_none() && moved.iter().all(|p| v.items.iter().any(|i| i.path == *p));
        v.live = ok.then(|| Live { moved: moved.to_vec(), orig: v.items.iter().map(|i| i.path.clone()).collect() });
    });
}

pub(super) fn over(h: HWND, at: (i32, i32)) {
    let Some(i) = super::items::slot_at(h, at) else { return };
    let Some(moved) = view(h, |v| v.live.as_ref().map(|l| l.moved.clone())).flatten() else { return };
    shuffle(h, |paths| {
        let at: std::collections::HashMap<_, usize> = paths.iter().enumerate().map(|(i, p)| (p, i)).collect();
        let picked: Vec<usize> = moved.iter().filter_map(|m| at.get(m).copied()).collect();
        (picked.len() == moved.len()).then(|| slide::live(paths.len(), &picked, i)).flatten()
    });
}

pub(super) fn cancel(h: HWND) {
    if let Some(orig) = view(h, |v| v.live.take().map(|l| l.orig)).flatten() {
        shuffle(h, |paths| slide::restore(paths, &orig));
    }
}

pub(super) fn commit(h: HWND) -> bool {
    let Some(live) = view(h, |v| v.live.take()).flatten() else { return false };
    if view(h, |v| v.items.iter().map(|i| &i.path).ne(live.orig.iter())) == Some(true) {
        super::arrange::keep(h);
    }
    true
}

fn shuffle(h: HWND, order: impl FnOnce(&[PathBuf]) -> Option<Vec<usize>>) {
    let g = layout::geo_now(h);
    let shape = super::shape(h, g.grid_w());
    let glide = with(|a| {
        let ms = a.cfg.roll_ms;
        let flow = layout::flow(a, h, g.grid_w(), shape)?;
        let v = a.view(h)?;
        let paths: Vec<PathBuf> = v.items.iter().map(|i| i.path.clone()).collect();
        let order = order(&paths)?;
        let now = now_ms();
        let from = v.items.iter().enumerate().map(|(i, it)| (it.path.clone(), at(v, i, flow.origin(i), now))).collect();
        let mut old: Vec<_> = std::mem::take(&mut v.items).into_iter().map(Some).collect();
        v.items = order.iter().filter_map(|&k| old.get_mut(k)?.take()).collect();
        v.items.extend(old.into_iter().flatten());
        v.hover = None;
        v.slide = (ms > 0).then_some(Slide { from, start: now });
        Some(ms > 0)
    })
    .flatten();
    if glide == Some(true) {
        pacer::join(h);
    }
    if glide.is_some() {
        render(h);
    }
}

pub(super) fn at(v: &View, i: usize, to: (i32, i32), now: f64) -> (i32, i32) {
    match (&v.slide, v.items.get(i)) {
        (Some(s), Some(it)) => s.at(&it.path, to, now),
        _ => to,
    }
}

pub(super) fn active(h: HWND) -> bool {
    view(h, |v| v.slide.is_some()) == Some(true)
}

pub(super) fn tick(h: HWND) {
    let Some(done) = view(h, |v| v.slide.as_ref().map(|s| s.done(now_ms()))).flatten() else { return };
    if done {
        view(h, |v| v.slide = None);
        if !anim::animating(h) {
            pacer::leave(h);
        }
    }
    render(h);
}
