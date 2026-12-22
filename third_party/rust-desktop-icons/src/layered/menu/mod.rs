mod level;
mod paint;
mod place;

use crate::win::*;
use level::{LEVELS, close_after, hit, open};
use windows::{
    Win32::{
        Foundation::*,
        UI::{Input::KeyboardAndMouse::*, WindowsAndMessaging::*},
    },
    core::*,
};

const CLASS: PCWSTR = w!("RustDesktopIcons.Menu");

pub fn register_class() {
    register(CLASS, Some(proc));
}

unsafe extern "system" fn proc(h: HWND, m: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    match m {
        WM_MOUSEACTIVATE => LRESULT(MA_NOACTIVATE as isize),
        _ => unsafe { DefWindowProcW(h, m, wp, lp) },
    }
}

pub fn track(owner: HWND, m: HMENU, at: (i32, i32), rtl: bool) -> usize {
    let _ = unsafe { SetForegroundWindow(owner) };
    let front = unsafe { GetForegroundWindow() };
    LEVELS.with_borrow_mut(|s| s.rtl = rtl);
    let out = open(owner, m, level::Spot::Point(at, rtl)).and_then(|root| {
        unsafe { SetCapture(root) };
        run((owner, front), root)
    });
    close_after(0);
    unsafe {
        let _ = ReleaseCapture();
        let _ = DestroyMenu(m);
        let _ = PostMessageW(Some(owner), WM_NULL, WPARAM(0), LPARAM(0));
    }
    out.unwrap_or(0)
}

fn hover(owner: HWND, p: (i32, i32)) {
    let Some((l, item)) = hit(p) else { return };
    let (redraw, wanted) = LEVELS.with_borrow_mut(|s| {
        let deeper = s.levels.len() > l + 1;
        let mut redraw = vec![];
        for up in s.levels[..l].iter_mut().filter(|up| up.anchor.is_some() && up.hot != up.anchor) {
            up.hot = up.anchor;
            redraw.push(up.win);
        }
        let lv = &mut s.levels[l];
        let item = item.filter(|&i| !lv.items[i].sep && !lv.items[i].off);
        if lv.hot != item {
            lv.hot = item;
            redraw.push(lv.win);
        }
        let wanted = item.filter(|&i| lv.anchor != Some(i) && (lv.items[i].sub.is_some() || deeper)).map(|i| (l, i));
        (redraw, wanted)
    });
    #[cfg(debug_assertions)]
    let lit = !redraw.is_empty();
    redraw.into_iter().for_each(paint::render);
    #[cfg(debug_assertions)]
    if lit {
        level::map();
    }
    if let Some((l, i)) = wanted {
        match LEVELS.with_borrow(|s| s.levels[l].items[i].sub.is_some()) {
            true => expand(owner, (l, i), false),
            false => close_after(l + 1),
        }
    }
}

fn expand(owner: HWND, (l, i): (usize, usize), select: bool) {
    if LEVELS.with_borrow(|s| s.levels.len() > l + 1 && s.levels[l].anchor == Some(i)) {
        if select {
            step(l + 1, 1);
        }
        return;
    }
    close_after(l + 1);
    let Some(sub) = LEVELS.with_borrow(|s| s.levels.get(l).and_then(|lv| lv.items.get(i)).and_then(|e| e.sub)) else { return };
    if open(owner, sub, level::Spot::Beside(l, i)).is_none() {
        return;
    }
    LEVELS.with_borrow_mut(|s| s.levels[l].anchor = Some(i));
    if select {
        step(l + 1, 1);
    }
}

fn step(l: usize, by: isize) {
    let win = LEVELS.with_borrow_mut(|s| {
        let lv = s.levels.get_mut(l)?;
        let ok: Vec<usize> = (0..lv.items.len()).filter(|&i| !lv.items[i].sep && !lv.items[i].off).collect();
        let at = lv.hot.and_then(|h| ok.iter().position(|&i| i == h));
        let n = ok.len() as isize;
        let next = match at {
            Some(p) => (p as isize + by).rem_euclid(n.max(1)),
            None if by < 0 => n - 1,
            None => 0,
        };
        lv.hot = ok.get(next as usize).copied();
        if let Some(h) = lv.hot {
            lv.scroll = place::reveal(lv.scroll, lv.ys[h], lv.view, lv.full);
        }
        Some(lv.win)
    });
    if let Some(w) = win {
        paint::render(w);
    }
}

fn scrolled(p: (i32, i32), delta: i32) {
    let l = hit(p).map_or_else(deepest, |h| h.0);
    let win = LEVELS.with_borrow_mut(|s| {
        let lv = s.levels.get_mut(l)?;
        let to = place::wheel(lv.scroll, delta, scale(lv.win, level::ROW), (lv.view, lv.full));
        (to != lv.scroll).then(|| {
            lv.scroll = to;
            lv.hot = lv.hot.filter(|&i| place::seen(lv.ys[i], to, lv.view));
            lv.win
        })
    });
    if let Some(w) = win {
        close_after(l + 1);
        paint::render(w);
    }
}

fn deepest() -> usize {
    LEVELS.with_borrow(|s| s.levels.len().saturating_sub(1))
}

fn chosen(l: usize) -> Option<(usize, bool)> {
    LEVELS.with_borrow(|s| {
        let lv = s.levels.get(l)?;
        let e = lv.items.get(lv.hot?)?;
        Some((lv.hot?, e.sub.is_some()))
    })
}

fn id_at(l: usize, i: usize) -> Option<usize> {
    LEVELS.with_borrow(|s| s.levels.get(l)?.items.get(i).filter(|e| !e.sep && !e.off && e.sub.is_none()).map(|e| e.id))
}

fn run((owner, front): (HWND, HWND), root: HWND) -> Option<usize> {
    let (mut msg, mut last) = (MSG::default(), cursor_pos());
    loop {
        if unsafe { GetCapture() } != root || unsafe { GetForegroundWindow() } != front {
            return None;
        }
        if !unsafe { GetMessageW(&mut msg, None, 0, 0) }.as_bool() {
            unsafe { PostQuitMessage(msg.wParam.0 as i32) };
            return None;
        }
        let p = (msg.pt.x, msg.pt.y);
        match msg.message {
            WM_MOUSEMOVE if p != last => {
                last = p;
                hover(owner, p)
            }
            WM_MOUSEMOVE => {}
            WM_LBUTTONDOWN | WM_RBUTTONDOWN | WM_MBUTTONDOWN | WM_LBUTTONDBLCLK if hit(p).is_none() => return None,
            WM_LBUTTONUP | WM_RBUTTONUP => {
                if let Some((l, Some(i))) = hit(p) {
                    if let Some(id) = id_at(l, i) {
                        return Some(id);
                    }
                    if chosen(l).is_some_and(|c| c.1) {
                        expand(owner, (l, i), false);
                    }
                }
            }
            WM_MOUSEWHEEL => scrolled(p, wheel(msg.wParam)),
            WM_KEYDOWN | WM_SYSKEYDOWN => {
                let l = deepest();
                let rtl = LEVELS.with_borrow(|s| s.rtl);
                let (inward, outward) = if rtl { (VK_LEFT, VK_RIGHT) } else { (VK_RIGHT, VK_LEFT) };
                match VIRTUAL_KEY(msg.wParam.0 as u16) {
                    VK_UP => step(l, -1),
                    VK_DOWN => step(l, 1),
                    k if k == inward => {
                        if let Some((i, true)) = chosen(l) {
                            expand(owner, (l, i), true);
                        }
                    }
                    k if k == outward && l > 0 => close_after(l),
                    VK_ESCAPE if l > 0 => close_after(l),
                    VK_ESCAPE | VK_MENU | VK_TAB => return None,
                    VK_RETURN | VK_SPACE => match chosen(l) {
                        Some((i, true)) => expand(owner, (l, i), true),
                        Some((i, false)) => return id_at(l, i),
                        None => {}
                    },
                    _ => {}
                }
            }
            WM_KEYUP | WM_SYSKEYUP | WM_CHAR | WM_SYSCHAR | WM_LBUTTONDOWN | WM_RBUTTONDOWN | WM_MBUTTONDOWN | WM_LBUTTONDBLCLK => {}
            _ => unsafe {
                let _ = TranslateMessage(&msg);
                DispatchMessageW(&msg);
            },
        }
    }
}
