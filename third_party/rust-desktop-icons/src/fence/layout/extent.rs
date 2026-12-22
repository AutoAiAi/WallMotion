use super::super::{cell, label_font, metrics, view};
use super::{EDGE, GAP, MARGIN, bar, bare};
use crate::{
    app::{App, View, with},
    domain::{
        Fence,
        columns::Mode,
        grid,
        side::{Geo, Side},
    },
    win::*,
};
use windows::Win32::Foundation::*;

pub(in crate::fence) fn chrome(h: HWND, vertical: bool) -> i32 {
    (if bare(h) { 0 } else { bar(h) }) + scale(h, GAP + if vertical { 4 } else { EDGE })
}

pub(in crate::fence) fn tail(a: &mut App, h: HWND, w: i32, (cell, icon): (i32, i32)) -> i32 {
    let s = |v| scale(h, v);
    if a.fence_of(h).is_some_and(|f| f.mode() != Mode::Icons) {
        return cell + margin(a, h);
    }
    let font = a.fence_of(h).is_some_and(|f| f.look.labels).then(|| label_font(a, h));
    let square = cell::Cell::square(cell);
    let width = cell::label_width(square, s);
    let names: Vec<i32> = a.view(h).map_or(vec![], |v| {
        let row = grid::last_row(v.items.len(), w, cell);
        v.items[row].iter().map(|it| font.map_or(0, |f| crate::layered::measure(f, &it.name, width, cell::LABEL))).collect()
    });
    cell::content(square, icon, names.into_iter(), s) + margin(a, h)
}

pub(in crate::fence) fn margin(a: &mut App, h: HWND) -> i32 {
    scale(h, if a.fence_of(h).is_some_and(|f| f.mode() != Mode::Icons) { GAP } else { GAP + cell::TOP - EDGE })
}

pub(super) fn fit(h: HWND, f: &Fence, max: i32) -> i32 {
    match (f.vertical, f.auto_height()) {
        (true, _) => f.w,
        (false, false) => f.h,
        (false, true) => {
            let chrome = chrome(h, false) + super::super::modes::head(h);
            rows_fit(h, (f.w, f.w), chrome, (scale(h, Fence::MIN.1), max))
        }
    }
}

fn rows_fit(h: HWND, (window, w): (i32, i32), chrome: i32, range: (i32, i32)) -> i32 {
    if let Some(n) = super::super::note::height(h, window) {
        return (n + chrome).min(range.1).max(range.0);
    }
    let (n, m) = (view(h, |v| v.items.len()).unwrap_or(0), metrics(h));
    let tail = with(|a| tail(a, h, w, m)).unwrap_or(m.0);
    grid::fit(n, super::super::shape(h, w).span(w), (m.0, tail), chrome, range)
}

pub(super) fn length(h: HWND, f: &Fence) -> i32 {
    if !(f.vertical && f.auto_height()) {
        return f.h;
    }
    let open = Geo { side: Side::Left, size: (f.w, f.h), bar: bar(h), gap: scale(h, GAP), head: 0, over: bare(h) };
    let work = work_area(&RECT { left: f.x, top: f.y, right: f.x + bar(h), bottom: f.y + f.h });
    let fit = rows_fit(h, (f.w, open.grid_w()), 0, (scale(h, Fence::MIN.0), work.bottom - f.y - scale(h, MARGIN)));
    floored(h, f, fit, |v| v.inside, |v| &mut v.reach)
}

pub(super) fn floored(h: HWND, f: &Fence, fit: i32, hold: fn(&View) -> bool, floor: fn(&mut View) -> &mut i32) -> i32 {
    view(h, |v| {
        let keep = hold(v) || (f.rolled && v.unroll > 0.);
        grid::floored(keep, floor(v), fit)
    })
    .unwrap_or(fit)
}
