use super::{
    CLASS, paint,
    place::{beside, fit, root},
};
use crate::{
    layered::line_width,
    win::{Entry, entries, inst, scale, window_rect, work_area_at},
};
use std::cell::RefCell;
use windows::Win32::{Foundation::HWND, Graphics::Gdi::FW_NORMAL, UI::WindowsAndMessaging::*};

pub(super) const ROW: i32 = 26;
pub(super) const SEP: i32 = 7;
pub(super) const PAD: i32 = 4;
pub(super) const TEXT_X: i32 = 36;

pub(super) struct Level {
    pub win: HWND,
    pub items: Vec<Entry>,
    pub ys: Vec<(i32, i32)>,
    pub hot: Option<usize>,
    pub anchor: Option<usize>,
    pub scroll: i32,
    pub view: i32,
    pub full: i32,
    pub labels: Option<[crate::layered::Labels; 3]>,
}

#[derive(Default)]
pub(super) struct Levels {
    pub levels: Vec<Level>,
    pub rtl: bool,
}

thread_local! {
    pub(super) static LEVELS: RefCell<Levels> = RefCell::new(Levels::default());
}

pub(super) enum Spot {
    Point((i32, i32), bool),
    Beside(usize, usize),
}

pub(super) fn rows(items: &[Entry], s: impl Fn(i32) -> i32) -> Vec<(i32, i32)> {
    let mut y = s(PAD);
    items
        .iter()
        .map(|e| {
            let h = s(if e.sep { SEP } else { ROW });
            y += h;
            (y - h, y)
        })
        .collect()
}

pub(super) fn open(owner: HWND, m: HMENU, at: Spot) -> Option<HWND> {
    let items = entries(m);
    if items.is_empty() {
        return None;
    }
    let ex = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
    let probe = match at {
        Spot::Point(p, _) => p,
        Spot::Beside(l, _) => LEVELS.with_borrow(|s| s.levels.get(l).map(|lv| window_rect(lv.win))).map_or((0, 0), |r| (r.right, r.top)),
    };
    let win = unsafe { CreateWindowExW(ex, CLASS, None, WS_POPUP, probe.0, probe.1, 1, 1, Some(owner), None, Some(inst()), None) }.ok()?;
    let s = |v| scale(win, v);
    let font = crate::app::with(|a| a.font(s(13), FW_NORMAL.0));
    let widest = font.map_or(0, |f| items.iter().map(|e| line_width(f, &e.text.encode_utf16().collect::<Vec<u16>>())).max().unwrap_or(0));
    let ys = rows(&items, s);
    let (w, full) = ((widest + s(TEXT_X + 40)).max(s(180)), ys.last().map_or(0, |y| y.1) + s(PAD));
    let area = work_area_at(probe);
    let h = fit(full, area);
    let (x, y) = match at {
        Spot::Point(p, rtl) => root(p, (w, h), area, rtl),
        Spot::Beside(l, i) => {
            let (parent, top, rtl) = LEVELS.with_borrow(|s| {
                let lv = &s.levels[l];
                let r = window_rect(lv.win);
                (r, r.top + lv.ys[i].0 - lv.scroll, s.rtl)
            });
            beside(parent, top - s(PAD), (w, h), area, (s(4), rtl))
        }
    };
    let _ = unsafe { SetWindowPos(win, Some(HWND_TOPMOST), x, y, w, h, SWP_NOACTIVATE) };
    LEVELS.with_borrow_mut(|s| s.levels.push(Level { win, items, ys, hot: None, anchor: None, scroll: 0, view: h, full, labels: None }));
    paint::render(win);
    let _ = unsafe { ShowWindow(win, SW_SHOWNOACTIVATE) };
    #[cfg(debug_assertions)]
    map();
    Some(win)
}

pub(super) fn close_after(l: usize) {
    let (gone, parent): (Vec<HWND>, Option<HWND>) = LEVELS.with_borrow_mut(|s| {
        let gone: Vec<HWND> = s.levels.drain(l.min(s.levels.len())..).map(|lv| lv.win).collect();
        let parent = l.checked_sub(1).and_then(|p| s.levels.get_mut(p)).filter(|_| !gone.is_empty()).map(|lv| {
            lv.anchor = None;
            lv.win
        });
        (gone, parent)
    });
    for w in &gone {
        let _ = unsafe { DestroyWindow(*w) };
    }
    parent.into_iter().for_each(paint::render);
    #[cfg(debug_assertions)]
    if !gone.is_empty() {
        map();
    }
}

pub(super) fn hit((x, y): (i32, i32)) -> Option<(usize, Option<usize>)> {
    LEVELS.with_borrow(|s| {
        s.levels.iter().enumerate().rev().find_map(|(l, lv)| {
            let r = window_rect(lv.win);
            let inside = (r.left..r.right).contains(&x) && (r.top..r.bottom).contains(&y);
            inside.then(|| (l, lv.ys.iter().position(|&(a, b)| (a..b).contains(&(y - r.top + lv.scroll)))))
        })
    })
}

#[cfg(debug_assertions)]
pub(super) fn map() {
    let lines = LEVELS.with_borrow(|s| {
        let mut out = vec![];
        for (l, lv) in s.levels.iter().enumerate() {
            let r = window_rect(lv.win);
            let seen = |&(a, b): &(i32, i32)| a >= lv.scroll && b <= lv.scroll + lv.view;
            for (i, (e, &(a, b))) in lv.items.iter().zip(&lv.ys).enumerate().filter(|(_, (e, y))| !e.sep && seen(y)) {
                let (a, b) = (a - lv.scroll, b - lv.scroll);
                let lit = lv.hot == Some(i) || (lv.hot.is_none() && lv.anchor == Some(i));
                let flags =
                    [(e.sub.is_some(), 's'), (e.check, 'c'), (lit, 'h')].map(|(on, c)| if on { c } else { '-' }).iter().collect::<String>();
                out.push(format!("{l}\t{}\t{}\t{}\t{}\t{flags}\t{}", r.left, r.top + a, r.right, r.top + b, e.text));
            }
        }
        out.join("\n")
    });
    let _ = std::fs::write(crate::store::root().join("menu.items"), lines);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn separators_are_thin_rows() {
        let e = |sep| Entry { id: 1, text: "a".into(), glyph: None, check: false, sub: None, sep, off: false };
        assert_eq!(
            rows(&[e(false), e(true), e(false)], |v| v),
            [(PAD, PAD + ROW), (PAD + ROW, PAD + ROW + SEP), (PAD + ROW + SEP, PAD + 2 * ROW + SEP)]
        );
    }
}
