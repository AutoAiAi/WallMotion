use super::*;

fn click(h: HWND, p: (i32, i32)) {
    let close = popup::close_rect(h);
    let act = if inside(&close, p) {
        with(|a| a.dialog.as_ref().map(|d| d.spec.dismiss)).flatten()
    } else {
        let i = hit(&current(h).buttons, p);
        with(|a| Some(a.dialog.as_ref()?.spec.buttons.get(i?)?.act)).flatten()
    };
    if let Some(act) = act {
        act();
    }
}

pub(super) unsafe extern "system" fn proc(h: HWND, m: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    match m {
        WM_NCHITTEST => return popup::hit(h, lp, HEAD),
        WM_MOUSEMOVE => track(h, xy(lp)),
        WM_MOUSELEAVE => {
            with(|a| a.dialog.as_mut().map(|d| (d.hover, d.close_hot) = (None, false)));
            paint::render(h, &current(h));
        }
        WM_LBUTTONDOWN | WM_LBUTTONDBLCLK => _ = with(|a| a.dialog.as_mut().map(|d| d.pressed = m == WM_LBUTTONDOWN)),
        WM_LBUTTONUP if with(|a| a.dialog.as_mut().map(|d| std::mem::take(&mut d.pressed))).flatten() == Some(true) => click(h, xy(lp)),
        WM_MOUSEWHEEL => scroll_by(h, wheel(wp) * scale(h, 60) / 120),
        WM_KEYDOWN if matches!(VIRTUAL_KEY(wp.0 as u16), VK_DOWN | VK_UP | VK_NEXT | VK_PRIOR | VK_HOME | VK_END) => {
            let page = scale(h, 300);
            scroll_by(
                h,
                match VIRTUAL_KEY(wp.0 as u16) {
                    VK_DOWN => -scale(h, 40),
                    VK_UP => scale(h, 40),
                    VK_NEXT => -page,
                    VK_PRIOR => page,
                    VK_HOME => i32::MAX / 2,
                    _ => -i32::MAX / 2,
                },
            );
        }
        WM_TIMER if wp.0 == ANIM => {
            with(|a| a.dialog.as_mut().map(|d| d.phase = d.phase.wrapping_add(1)));
            paint::spin(h, &current(h));
        }
        WM_KEYDOWN | WM_CLOSE if m == WM_CLOSE || wp.0 as u16 == VK_ESCAPE.0 => {
            if let Some(f) = with(|a| a.dialog.as_ref().map(|d| d.spec.dismiss)).flatten() {
                f();
            }
        }
        WM_DPICHANGED => {
            popup::follow_dpi(h, lp);
            refresh(h);
        }
        WM_EXITSIZEMOVE | WM_DISPLAYCHANGE => refresh(h),
        WM_DESTROY => {
            with(|a| a.dialog = None);
        }
        _ => return unsafe { DefWindowProcW(h, m, wp, lp) },
    }
    LRESULT(0)
}
