mod paint;

use crate::{
    app::installed_fonts,
    domain::{
        note::fonts::{self, SIZES},
        pick::List,
    },
    win::*,
};
use std::{cell::RefCell, collections::HashSet};
use windows::{
    Win32::{
        Foundation::*,
        UI::{Input::KeyboardAndMouse::*, WindowsAndMessaging::*},
    },
    core::*,
};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub(in crate::fence) enum Kind {
    Font,
    Size,
}

pub(super) struct Pick {
    win: HWND,
    fence: HWND,
    kind: Kind,
    items: Vec<String>,
    symbol: Vec<bool>,
    split: usize,
    list: List,
    current: Option<usize>,
    typed: (String, f64),
    drag: Option<i32>,
}

thread_local! {
    static PICK: RefCell<Option<Pick>> = const { RefCell::new(None) };
}

const CLASS: PCWSTR = w!("RdiNotePick");
const ROWS: usize = 12;
const PAD: i32 = 6;
const BAR: i32 = 8;

fn row_h(kind: Kind) -> i32 {
    if kind == Kind::Font { 28 } else { 24 }
}

pub fn register_class() {
    register(CLASS, Some(proc));
}

fn with<R>(f: impl FnOnce(&mut Pick) -> R) -> Option<R> {
    PICK.with(|p| p.try_borrow_mut().ok()?.as_mut().map(f))
}

pub(in crate::fence) fn opened(fence: HWND) -> Option<Kind> {
    with(|p| (p.fence == fence).then_some(p.kind)).flatten()
}

pub(in crate::fence) fn close() {
    if let Some(p) = PICK.with(|p| p.try_borrow_mut().ok().and_then(|mut p| p.take())) {
        let _ = unsafe { DestroyWindow(p.win) };
    }
}

fn items(kind: Kind) -> (Vec<String>, Vec<bool>, usize) {
    if kind == Kind::Size {
        return (SIZES.iter().map(|s| s.to_string()).collect(), vec![false; SIZES.len()], 0);
    }
    let all = installed_fonts();
    let symbols: HashSet<String> = all.iter().filter(|f| f.1).map(|f| f.0.to_lowercase()).collect();
    let (top, rest) = fonts::menu(&all.into_iter().map(|f| f.0).collect::<Vec<_>>());
    let split = top.len();
    let items = [top, rest].concat();
    let symbol = items.iter().map(|n| symbols.contains(&n.to_lowercase())).collect();
    (items, symbol, split)
}

pub(in crate::fence) fn open(fence: HWND, kind: Kind, anchor: RECT, current: Option<String>) {
    close();
    let (items, symbol, split) = items(kind);
    let current = current.and_then(|c| items.iter().position(|i| i.eq_ignore_ascii_case(&c)));
    let list = List::new(items.len(), ROWS, current.unwrap_or(0));
    let ex = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
    let Ok(win) =
        (unsafe { CreateWindowExW(ex, CLASS, None, WS_POPUP, anchor.left, anchor.bottom, 1, 1, Some(fence), None, Some(inst()), None) })
    else {
        return;
    };
    let s = |v| scale(win, v);
    let w = s(if kind == Kind::Font { 250 } else { 64 }).max(anchor.right - anchor.left);
    let ht = s(row_h(kind)) * list.shown() as i32 + 2 * s(PAD);
    let area = work_area_at((anchor.left, anchor.bottom));
    let y = if anchor.bottom + s(2) + ht > area.bottom { anchor.top - s(2) - ht } else { anchor.bottom + s(2) };
    let x = anchor.left.min(area.right - w).max(area.left);
    let _ = unsafe { SetWindowPos(win, Some(HWND_TOPMOST), x, y, w, ht, SWP_NOACTIVATE) };
    PICK.with(|p| {
        *p.borrow_mut() = Some(Pick { win, fence, kind, items, symbol, split, list, current, typed: (String::new(), 0.), drag: None })
    });
    paint::render(win);
    let _ = unsafe { ShowWindow(win, SW_SHOWNOACTIVATE) };
}

fn choose(i: Option<usize>, typed: bool) {
    let Some((fence, kind, value)) = with(|p| {
        let custom = (typed && p.kind == Kind::Size).then(|| fonts::size(&p.typed.0)).flatten().map(|s| s.to_string());
        Some((p.fence, p.kind, custom.or_else(|| p.items.get(i?).cloned())?))
    })
    .flatten() else {
        return close();
    };
    close();
    super::input::choose(fence, kind, &value);
}

fn changed(f: impl FnOnce(&mut Pick)) {
    if let Some((win, true)) = with(|p| {
        let seen = |p: &Pick| (p.list.hot, p.list.top, p.typed.0.clone());
        let before = seen(p);
        f(p);
        (p.win, seen(p) != before)
    }) {
        paint::render(win);
    }
}

fn track(win: HWND) -> (i32, i32) {
    let r = client_rect(win);
    (scale(win, PAD), r.bottom - scale(win, PAD))
}

fn row_at(p: &Pick, y: i32) -> Option<usize> {
    let s = |v| scale(p.win, v);
    (y >= s(PAD)).then(|| p.list.at(((y - s(PAD)) / s(row_h(p.kind))) as usize)).flatten()
}

fn thumb(p: &Pick) -> Option<(i32, i32)> {
    let (t0, t1) = track(p.win);
    let rh = scale(p.win, row_h(p.kind));
    crate::domain::scroll::thumb(t1 - t0, p.list.len as i32 * rh, p.list.top as i32 * rh, scale(p.win, 24))
}

fn down(win: HWND, (x, y): (i32, i32)) {
    let on_bar = with(|p| {
        let (t0, _) = track(win);
        let w = client_rect(win).right;
        thumb(p).filter(|_| x >= w - scale(win, BAR + PAD)).map(|(top, len)| {
            let at = y - t0;
            let grab = if (top..top + len).contains(&at) { at - top } else { len / 2 };
            p.drag = Some(grab);
            p.list.drag(at - grab, track(win).1 - t0, len);
        })
    })
    .flatten();
    if on_bar.is_some() {
        unsafe { SetCapture(win) };
        return paint::render(win);
    }
    choose(with(|p| row_at(p, y)).flatten(), false);
}

fn moved(win: HWND, (_, y): (i32, i32)) {
    changed(|p| match (p.drag, thumb(p)) {
        (Some(grab), Some((_, len))) => {
            let (t0, t1) = track(win);
            p.list.drag(y - t0 - grab, t1 - t0, len);
        }
        _ => {
            if let Some(i) = row_at(p, y) {
                p.list.hot = i;
            }
        }
    });
}

unsafe extern "system" fn proc(h: HWND, m: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    match m {
        WM_MOUSEACTIVATE => return LRESULT(MA_NOACTIVATE as isize),
        WM_LBUTTONDOWN => down(h, xy(lp)),
        WM_MOUSEMOVE => moved(h, xy(lp)),
        WM_LBUTTONUP => {
            with(|p| p.drag = None);
            let _ = unsafe { ReleaseCapture() };
        }
        WM_CAPTURECHANGED => _ = with(|p| p.drag = None),
        WM_MOUSEWHEEL => {
            wheel(crate::win::wheel(wp));
        }
        _ => return unsafe { DefWindowProcW(h, m, wp, lp) },
    }
    LRESULT(0)
}

pub(in crate::fence) fn wheel(raw: i32) -> bool {
    let open = with(|_| ()).is_some();
    changed(|p| p.list.scroll((-raw / 40) as isize));
    open
}

pub(in crate::fence) fn key(fence: HWND, vk: u16) -> bool {
    if opened(fence).is_none() {
        return false;
    }
    let page = ROWS as isize - 1;
    match VIRTUAL_KEY(vk) {
        VK_ESCAPE | VK_TAB => close(),
        VK_RETURN => {
            let hot = with(|p| p.list.hot);
            choose(hot, with(|p| !p.typed.0.is_empty()).unwrap_or(false));
        }
        VK_UP => changed(|p| p.list.step(-1)),
        VK_DOWN => changed(|p| p.list.step(1)),
        VK_PRIOR => changed(|p| p.list.step(-page)),
        VK_NEXT => changed(|p| p.list.step(page)),
        VK_HOME => changed(|p| p.list.go(0)),
        VK_END => changed(|p| p.list.go(p.list.len.saturating_sub(1))),
        VK_BACK => changed(|p| {
            p.typed.0.pop();
        }),
        _ => {}
    }
    true
}

pub(in crate::fence) fn typed(fence: HWND, c: char) -> bool {
    if opened(fence).is_none() {
        return false;
    }
    let now = now_ms();
    changed(|p| {
        if now - p.typed.1 > 1000. {
            p.typed.0.clear();
        }
        p.typed = (format!("{}{c}", p.typed.0), now);
        let from = if p.typed.0.chars().count() == 1 { p.list.hot + 1 } else { p.list.hot };
        if let Some(i) = fonts::seek(&p.items, &p.typed.0, from.min(p.items.len())) {
            p.list.go(i);
        }
    });
    true
}
