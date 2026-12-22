mod act;
mod dropdown;
pub use act::private;
mod layout;
mod nav;
mod pages;
mod paint;
mod rows;
mod rules;
mod style;

use crate::{
    app::with,
    layered::{chrome::inside, popup},
    win::*,
};
use crate::{domain::hotkey::Slot, visibility::hotkeys};
use windows::{
    Win32::{
        Foundation::*,
        UI::{Input::KeyboardAndMouse::VK_ESCAPE, WindowsAndMessaging::*},
    },
    core::*,
};

const CLASS: PCWSTR = w!("RustDesktopIcons.Settings");
const LINE: i32 = 60;

pub struct Panel {
    pub hwnd: HWND,
    pub hover: Option<usize>,
    pub link_hot: bool,
    pub page_hover: Option<usize>,
    pub page: usize,
    pub close_hot: bool,
    pub scroll: i32,
    pub capture: Option<Slot>,
    pub pressed: bool,
    pub fence: Option<u64>,
    pub width: i32,
    pub shown: Option<Vec<rows::Row>>,
    pub labels: Option<[crate::layered::Labels; 3]>,
    pub anchors: Vec<RECT>,
    pub clicked: Option<usize>,
}

impl Panel {
    #[cfg(test)]
    pub fn for_tests(fence: Option<u64>) -> Self {
        Panel {
            hwnd: HWND::default(),
            hover: None,
            link_hot: false,
            page_hover: None,
            page: 0,
            close_hot: false,
            scroll: 0,
            capture: None,
            pressed: false,
            fence,
            width: rows::WIDTH,
            shown: None,
            labels: None,
            anchors: vec![],
            clicked: None,
        }
    }
}

pub fn register_class() {
    register(CLASS, Some(proc));
    dropdown::register_class();
}

fn hwnd() -> Option<HWND> {
    with(|a| a.panel.as_ref().map(|p| p.hwnd)).flatten()
}

fn height(h: HWND) -> i32 {
    let area = work_area(&window_rect(h));
    let tallest = scale(h, (rows::TOP + 16 + with(rows::tallest).unwrap_or(0)).min(rows::HEIGHT));
    tallest.min(area.bottom - area.top - scale(h, 60))
}

pub fn refresh() {
    let Some(h) = hwnd() else { return };
    let (r, area) = (window_rect(h), work_area(&window_rect(h)));
    let width = layout::width(unscale(h, area.right - area.left));
    with(|a| a.panel.as_mut().map(|p| (p.width, p.shown) = (width, None)));
    let (w, ht) = (scale(h, width), height(h));
    let x = ((r.left + r.right - w) / 2).min(area.right - w).max(area.left);
    popup::resize(h, (w, ht), Some((x, r.top.min(area.bottom - ht).max(area.top))));
    scroll_by(h, 0);
    paint::render(h);
}

fn keyed(h: HWND, vk: u16) -> Option<()> {
    let page = client_rect(h).bottom - scale(h, rows::TOP + LINE);
    if scroll_by(h, layout::key_step(vk, page, scale(h, LINE))?) {
        paint::render(h);
    }
    Some(())
}

fn scroll_by(h: HWND, step: i32) -> bool {
    let max = (content(h) - client_rect(h).bottom).max(0);
    let moved = with(|a| {
        let p = a.panel.as_mut()?;
        let to = (p.scroll - step).clamp(0, max);
        Some(std::mem::replace(&mut p.scroll, to) != to)
    }) == Some(Some(true));
    if moved {
        let (r, (x, y)) = (window_rect(h), cursor_pos());
        let (under, link) = if inside(&r, (x, y)) { row_link(h, (x - r.left, y - r.top)) } else { (None, false) };
        with(|a| a.panel.as_mut().map(|p| (p.hover, p.link_hot) = (under, link)));
    }
    moved
}

fn shown<R>(f: impl FnOnce(&[rows::Row], &Panel) -> R) -> Option<R> {
    with(|a| {
        if a.panel.as_ref()?.shown.is_none() {
            let rows = rows::fitted(a, a.panel.as_ref()?.page);
            a.panel.as_mut()?.shown = Some(rows);
        }
        let p = a.panel.as_ref()?;
        Some(f(p.shown.as_deref()?, p))
    })
    .flatten()
}

pub fn open() {
    show(None);
}

pub fn customize(fence: u64) {
    show(Some(fence));
}

fn show(fence: Option<u64>) {
    if act::acting() {
        return;
    }
    crate::visibility::end_peek();
    if let Some(h) = hwnd() {
        if with(|a| a.panel.as_ref().map(|p| p.fence)).flatten() != Some(fence) {
            stop_capture();
            with(|a| a.panel.as_mut().map(|p| (p.fence, p.page, p.scroll, p.hover) = (fence, 0, 0, None)));
        }
        let _ = unsafe { SetForegroundWindow(h) };
        return refresh();
    }
    let Some(h) = popup::open(CLASS, WS_EX_LAYERED | WS_EX_APPWINDOW, rows::WIDTH, |a| a.top + sys_scale(60)) else { return };
    with(|a| {
        a.panel = Some(Panel {
            hwnd: h,
            hover: None,
            link_hot: false,
            page_hover: None,
            page: 0,
            close_hot: false,
            scroll: 0,
            capture: None,
            pressed: false,
            fence,
            width: rows::WIDTH,
            shown: None,
            labels: None,
            anchors: vec![],
            clicked: None,
        })
    });
    refresh();
    popup::show(h);
}

pub fn gone() {
    if with(|a| a.panel.as_ref().and_then(|p| p.fence).is_some_and(|id| a.cfg.fence(id).is_none())) == Some(true) {
        close();
    }
}

fn close() {
    if let Some(h) = hwnd() {
        unsafe { DestroyWindow(h).ok() };
    }
}

fn content(h: HWND) -> i32 {
    let total = shown(|r, _| rows::total(r)).unwrap_or(0);
    scale(h, rows::TOP + 16) + scale(h, total)
}

fn page_at(h: HWND, (x, y): (i32, i32)) -> Option<usize> {
    let list = with(|a| rows::sidebar(a)).unwrap_or_default();
    let i = (x < scale(h, rows::SIDE)).then(|| rows::sidebar_at(list.len(), client_rect(h).bottom, scale(h, 96), y)).flatten()?;
    matches!(list[i], rows::Nav::Page(_)).then_some(i)
}

fn row_hit(h: HWND, (x, y): (i32, i32)) -> Option<(usize, i32)> {
    let top = scale(h, rows::TOP);
    if y < top || x < scale(h, rows::SIDE) {
        return None;
    }
    shown(|r, p| rows::hit(r, unscale(h, y - top + p.scroll))).flatten()
}

fn row_link(h: HWND, p: (i32, i32)) -> (Option<usize>, bool) {
    let Some((i, dy)) = row_hit(h, p) else { return (None, false) };
    let at = (unscale(h, p.0) - rows::SIDE, dy);
    (Some(i), shown(|r, _| r.get(i).is_some_and(|r| rows::on_reset(r, at))) == Some(true))
}

fn track(h: HWND, p: (i32, i32)) {
    track_leave(h);
    let ((row, link), page, hot) = (row_link(h, p), page_at(h, p), inside(&popup::close_rect(h), p));
    let changed = with(|a| {
        let panel = a.panel.as_mut()?;
        let changed = (panel.hover, panel.link_hot, panel.page_hover, panel.close_hot) != (row, link, page, hot);
        (panel.hover, panel.link_hot, panel.page_hover, panel.close_hot) = (row, link, page, hot);
        Some(changed)
    });
    if changed.flatten() == Some(true) {
        paint::render(h);
    }
}

fn capturing() -> Option<Slot> {
    with(|a| a.panel.as_ref().and_then(|p| p.capture)).flatten()
}

pub(super) fn stop_capture() {
    if with(|a| a.panel.as_ref().is_some_and(|p| p.capture.is_some())) != Some(true) {
        return;
    }
    with(|a| a.panel.as_mut().map(|p| p.capture = None));
    hotkeys::register();
    refresh();
}

fn capture(vk: u16) {
    if vk == VK_ESCAPE.0 {
        return stop_capture();
    }
    if let (Some(s), Some(k)) = (capturing(), hotkeys::captured(vk)) {
        if crate::undo::step(|| hotkeys::set(s, k)) {
            stop_capture();
        } else {
            act::taken(s, k);
        }
    }
}

fn select(h: HWND, entry: usize) {
    stop_capture();
    with(|a| {
        let Some(rows::Nav::Page(page)) = rows::sidebar(a).get(entry).copied() else { return None };
        a.panel.as_mut().map(|p| (p.page, p.scroll, p.hover, p.shown) = (page, 0, None, None))
    });
    paint::render(h);
}

unsafe extern "system" fn proc(h: HWND, m: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    match m {
        WM_NCHITTEST => return popup::hit(h, lp, crate::layered::chrome::TOP),
        WM_MOUSEMOVE => track(h, xy(lp)),
        WM_MOUSELEAVE => {
            let was = with(|a| {
                let p = a.panel.as_mut()?;
                let was = (p.hover, p.page_hover, p.close_hot);
                (p.hover, p.link_hot, p.page_hover, p.close_hot) = (None, false, None, false);
                Some(was != (None, None, false))
            });
            if was == Some(Some(true)) {
                paint::render(h);
            }
        }
        WM_LBUTTONDOWN | WM_LBUTTONDBLCLK => _ = with(|a| a.panel.as_mut().map(|p| p.pressed = m == WM_LBUTTONDOWN)),
        WM_LBUTTONUP if with(|a| a.panel.as_mut().map(|p| std::mem::take(&mut p.pressed))).flatten() == Some(true) => {
            let p = xy(lp);
            if inside(&popup::close_rect(h), p) {
                close();
            } else if let Some(page) = page_at(h, p) {
                select(h, page);
            } else if let (Some(i), link) = row_link(h, p) {
                act::click(h, i, link);
            }
        }
        WM_MOUSEWHEEL if scroll_by(h, wheel(wp) * scale(h, LINE) / 120) => paint::render(h),
        WM_KEYDOWN | WM_SYSKEYDOWN if capturing().is_some() => capture(wp.0 as u16),
        WM_CHAR | WM_SYSCHAR if capturing().is_some() => {}
        WM_KEYDOWN if wp.0 as u16 == VK_ESCAPE.0 => close(),
        WM_KEYDOWN if keyed(h, wp.0 as u16).is_some() => {}
        WM_EXITSIZEMOVE | WM_DISPLAYCHANGE => refresh(),
        WM_KEYDOWN if crate::undo::shortcut(wp.0 as u16) => {
            crate::undo::undo();
            refresh();
        }
        WM_DPICHANGED => {
            popup::follow_dpi(h, lp);
            refresh();
        }
        WM_ACTIVATE if wp.0 & 0xFFFF == WA_INACTIVE as usize && capturing().is_some() => stop_capture(),
        WM_DESTROY => {
            let held = capturing().is_some();
            with(|a| a.panel = None);
            if held {
                hotkeys::register();
            }
        }
        _ => return unsafe { DefWindowProcW(h, m, wp, lp) },
    }
    LRESULT(0)
}
