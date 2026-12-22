mod paint;

use crate::{domain::pick::List, layered::line_width, win::*};
use std::cell::RefCell;
use windows::{
    Win32::{
        Foundation::*,
        Graphics::Gdi::FW_NORMAL,
        UI::{Input::KeyboardAndMouse::*, WindowsAndMessaging::*},
    },
    core::*,
};

struct Drop {
    items: Vec<(String, bool)>,
    list: List,
    rest: i32,
}

thread_local! {
    static DROP: RefCell<Option<Drop>> = const { RefCell::new(None) };
}

const CLASS: PCWSTR = w!("RustDesktopIcons.Drop");
const ROWS: usize = 10;
const ROW: i32 = 32;
const PAD: i32 = 6;

pub fn register_class() {
    register(CLASS, Some(proc));
}

unsafe extern "system" fn proc(h: HWND, m: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    match m {
        WM_MOUSEACTIVATE => LRESULT(MA_NOACTIVATE as isize),
        _ => unsafe { DefWindowProcW(h, m, wp, lp) },
    }
}

fn place(anchor: RECT, (w, h): (i32, i32), area: RECT, right: bool, gap: i32) -> (i32, i32) {
    let x = if right { anchor.right - w } else { anchor.left };
    let y = if anchor.bottom + gap + h <= area.bottom { anchor.bottom + gap } else { (anchor.top - gap - h).max(area.top) };
    (x.min(area.right - w).max(area.left), y)
}

fn row_at(win: HWND, (x, y): (i32, i32)) -> Option<usize> {
    let (r, s) = (client_rect(win), |v| scale(win, v));
    let inside = (0..r.right).contains(&x) && (s(PAD)..r.bottom - s(PAD)).contains(&y);
    let row = inside.then(|| ((y - s(PAD)) / s(ROW)) as usize)?;
    DROP.with_borrow(|d| d.as_ref()?.list.at(row))
}

fn wheeled(win: HWND, delta: i32) {
    let changed = DROP.with_borrow_mut(|d| {
        let d = d.as_mut()?;
        let before = d.list;
        d.list.wheel(&mut d.rest, delta, 40);
        Some(before != d.list)
    });
    if changed == Some(true) {
        paint::render(win);
    }
}

fn update(win: HWND, f: impl FnOnce(&mut List)) {
    let changed = DROP.with_borrow_mut(|d| {
        let d = d.as_mut()?;
        let before = d.list;
        f(&mut d.list);
        Some(before != d.list)
    });
    if changed == Some(true) {
        paint::render(win);
    }
}

pub fn choose(owner: HWND, anchor: Option<RECT>, items: Vec<(String, bool)>) -> Option<usize> {
    if items.is_empty() {
        return None;
    }
    let wr = window_rect(owner);
    let (cx, cy) = cursor_pos();
    let anchor = anchor
        .filter(|a| a.right > a.left)
        .map(|a| RECT { left: wr.left + a.left, top: wr.top + a.top, right: wr.left + a.right, bottom: wr.top + a.bottom })
        .unwrap_or(RECT { left: cx, top: cy, right: cx + 1, bottom: cy + 1 });
    let ex = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
    let win =
        unsafe { CreateWindowExW(ex, CLASS, None, WS_POPUP, anchor.left, anchor.bottom, 1, 1, Some(owner), None, Some(inst()), None) }
            .ok()?;
    let s = |v| scale(win, v);
    let current = items.iter().position(|i| i.1);
    let list = List::new(items.len(), ROWS, current.unwrap_or(0));
    let font = crate::app::with(|a| a.font(s(13), FW_NORMAL.0));
    let widest = font.map_or(0, |f| items.iter().map(|i| line_width(f, &i.0.encode_utf16().collect::<Vec<u16>>())).max().unwrap_or(0));
    let w = (widest + s(64)).max(anchor.right - anchor.left).max(s(150));
    let ht = s(ROW) * list.shown() as i32 + 2 * s(PAD);
    let right = anchor.left + (anchor.right - anchor.left) / 2 > wr.left + (wr.right - wr.left) / 2;
    let (x, y) = place(anchor, (w, ht), work_area_at((anchor.left, anchor.bottom)), right, s(4));
    let _ = unsafe { SetWindowPos(win, Some(HWND_TOPMOST), x, y, w, ht, SWP_NOACTIVATE) };
    DROP.with_borrow_mut(|d| *d = Some(Drop { items, list, rest: 0 }));
    paint::render(win);
    #[cfg(debug_assertions)]
    map(win, (x, y));
    unsafe {
        let _ = ShowWindow(win, SW_SHOWNOACTIVATE);
        SetCapture(win);
    }
    let out = run(unsafe { GetForegroundWindow() }, win);
    unsafe {
        let _ = ReleaseCapture();
        let _ = DestroyWindow(win);
    }
    DROP.with_borrow_mut(|d| *d = None);
    out
}

#[cfg(debug_assertions)]
fn map(win: HWND, (x, y): (i32, i32)) {
    let s = |v| scale(win, v);
    let text = DROP.with_borrow(|d| {
        let d = d.as_ref()?;
        let head = format!("{x}\t{y}\t{}\t{}\t{}", s(ROW), s(PAD), d.list.top);
        Some([head].into_iter().chain(d.items.iter().map(|i| i.0.clone())).collect::<Vec<_>>().join("\n"))
    });
    let _ = std::fs::write(crate::store::root().join("dropdown.items"), text.unwrap_or_default());
}

fn run(front: HWND, win: HWND) -> Option<usize> {
    let mut msg = MSG::default();
    let hot = || DROP.with_borrow(|d| d.as_ref().and_then(|d| d.list.picked()));
    loop {
        if unsafe { GetCapture() } != win || unsafe { GetForegroundWindow() } != front {
            return None;
        }
        if !unsafe { GetMessageW(&mut msg, None, 0, 0) }.as_bool() {
            unsafe { PostQuitMessage(msg.wParam.0 as i32) };
            return None;
        }
        match msg.message {
            WM_MOUSEMOVE => {
                if let Some(i) = row_at(win, xy(msg.lParam)) {
                    update(win, |l| l.hot = i);
                }
            }
            WM_LBUTTONDOWN | WM_RBUTTONDOWN | WM_MBUTTONDOWN if msg.hwnd != win || !inside(&client_rect(win), xy(msg.lParam)) => {
                return None;
            }
            WM_LBUTTONUP => {
                if let Some(i) = row_at(win, xy(msg.lParam)) {
                    return Some(i);
                }
            }
            WM_MOUSEWHEEL => wheeled(win, wheel(msg.wParam)),
            WM_KEYDOWN | WM_SYSKEYDOWN => {
                let vk = VIRTUAL_KEY(msg.wParam.0 as u16);
                let page = ROWS as isize - 1;
                match vk {
                    VK_RETURN | VK_SPACE => return hot(),
                    VK_ESCAPE | VK_TAB | VK_MENU => return None,
                    VK_UP => update(win, |l| l.step(-1)),
                    VK_DOWN => update(win, |l| l.step(1)),
                    VK_PRIOR => update(win, |l| l.step(-page)),
                    VK_NEXT => update(win, |l| l.step(page)),
                    VK_HOME => update(win, |l| l.go(0)),
                    VK_END => update(win, |l| l.go(usize::MAX / 2)),
                    _ => {}
                }
            }
            WM_KEYUP | WM_SYSKEYUP | WM_CHAR | WM_SYSCHAR | WM_LBUTTONDBLCLK | WM_RBUTTONUP | WM_MBUTTONUP | WM_LBUTTONDOWN => {}
            _ => unsafe {
                let _ = TranslateMessage(&msg);
                DispatchMessageW(&msg);
            },
        }
    }
}

fn inside(r: &RECT, (x, y): (i32, i32)) -> bool {
    (r.left..r.right).contains(&x) && (r.top..r.bottom).contains(&y)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_list_opens_under_its_selector_and_stays_on_screen() {
        let area = RECT { left: 0, top: 0, right: 1000, bottom: 800 };
        let chip = RECT { left: 700, top: 100, right: 820, bottom: 130 };
        assert_eq!(place(chip, (200, 300), area, true, 4), (620, 134), "under the selector, right edges aligned");
        assert_eq!(place(chip, (200, 300), area, false, 4), (700, 134), "left edges aligned for a selector on the left");
        let low = RECT { top: 700, bottom: 730, ..chip };
        assert_eq!(place(low, (200, 300), area, true, 4), (620, 396), "above it when there is no room below");
        let edge = RECT { left: 950, right: 990, ..chip };
        assert_eq!(place(edge, (200, 300), area, false, 4).0, 800, "never past the screen edge");
        assert_eq!(place(chip, (200, 900), area, true, 4).1, 0, "a list taller than the screen starts at its top");
    }
}
