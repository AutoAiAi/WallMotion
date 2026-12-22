use super::*;

pub unsafe extern "system" fn proc(h: HWND, m: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    match m {
        WM_NCHITTEST => return LRESULT(layout::hit(h, lp) as isize),
        WM_MOUSEACTIVATE => return LRESULT(if (lp.0 & 0xFFFF) as u32 == HTCLIENT { MA_ACTIVATE } else { MA_NOACTIVATE } as isize),
        WM_KEYDOWN if note::key(h, wp.0 as u16) => {}
        WM_KEYDOWN if crate::undo::shortcut(wp.0 as u16) => crate::undo::undo(),
        WM_CHAR if note::typed(h, wp) || filter::typed(h, wp) => {}
        WM_SETFOCUS => {
            press::focused(h);
            filter::focus(h);
            note::focus(h);
        }
        WM_KILLFOCUS => {
            press::cancel(h);
            note::finish(h);
            filter::left(h);
            browse::left(h, HWND(wp.0 as _));
            select::left(h, HWND(wp.0 as _));
        }
        WM_KEYDOWN if crate::undo::step(|| keys::handle(h, wp.0 as u16)) => {}
        WM_SIZE if !layout::sizing(h) => render(h),
        WM_WINDOWPOSCHANGING if !top() && !crate::visibility::peeking() => keep_bottom(h, lp),
        WM_GETMINMAXINFO => {
            let i = unsafe { &mut *(lp.0 as *mut MINMAXINFO) };
            let (len, bar) = (scale(h, Fence::MIN.0), layout::bar(h));
            i.ptMinTrackSize = if read(h, |f| f.vertical) == Some(true) { POINT { x: bar, y: len } } else { POINT { x: len, y: bar } };
        }
        WM_ENTERSIZEMOVE => snap::begin(h),
        WM_EXITSIZEMOVE => crate::undo::step(|| {
            snap::end(h);
            layout::persist(h);
            wallpaper::moved(h);
        }),
        WM_DPICHANGED if view(h, |v| v.drag.is_some()) == Some(true) => crate::layered::popup::follow_dpi(h, lp),
        WM_DPICHANGED => layout::apply(h),
        WM_MOVING => {
            if with(|a| a.fence_of(h).map(|f| f.id).map(|id| a.cfg.immovable(id))).flatten() == Some(true) {
                unsafe { *(lp.0 as *mut RECT) = window_rect(h) };
            } else {
                snap::moving(h, lp);
            }
            return LRESULT(1);
        }
        WM_SIZING => {
            snap::sizing(h, wp, lp);
            return LRESULT(1);
        }
        WM_NCLBUTTONDOWN
            if wp.0 as u32 == HTCAPTION && (filter::bar_click(h, xy(lp)) || browse::bar_click(h, xy(lp)) || tabs::click(h, xy(lp))) => {}
        WM_NCLBUTTONDOWN => return snap::press(h, xy(lp), || unsafe { DefWindowProcW(h, m, wp, lp) }),
        WM_NCLBUTTONDBLCLK if wp.0 as u32 == HTCAPTION && (filter::on_loupe(h, xy(lp)) || filter::active(h)) => {}
        WM_NCLBUTTONDBLCLK if wp.0 as u32 == HTCAPTION && !browse::bar_double(h, xy(lp)) => crate::undo::step(|| peek::toggle(h)),
        WM_NCMOUSEMOVE => {
            track_nc_leave(h);
            peek::enter(h);
            peek::reveal(h, to_client(h, xy(lp)));
            tabs::hover(h, xy(lp));
        }
        WM_NCRBUTTONUP if wp.0 as u32 == HTCAPTION => peek::keep_open(h, || crate::undo::step(|| menu::context(h, false))),
        WM_LBUTTONDBLCLK if crate::undo::step(|| columns::down(h, xy(lp))) => {}
        WM_LBUTTONDBLCLK if note::double(h, xy(lp)) => {}
        WM_LBUTTONDBLCLK if !press::double(h, wp.0 & (MK_CONTROL | MK_SHIFT) != 0) => {}
        WM_LBUTTONDBLCLK => items::item_at(h, xy(lp)).iter().for_each(|p| browse::open(h, p, wp.0 & MK_CONTROL != 0)),
        WM_LBUTTONDOWN => crate::undo::step(|| {
            if !note::down(h, xy(lp), wp.0 & MK_SHIFT != 0) && !columns::down(h, xy(lp)) {
                select::down(h, xy(lp), wp.0 & MK_CONTROL != 0, wp.0 & MK_SHIFT != 0);
            }
        }),
        WM_LBUTTONUP | WM_CAPTURECHANGED if note::up(h) => {}
        WM_CAPTURECHANGED if select::drop_gap(h) => {}
        WM_LBUTTONUP | WM_CAPTURECHANGED if !columns::up(h) => crate::undo::step(|| select::up(h)),
        WM_SETCURSOR if (lp.0 & 0xFFFF) as u32 == HTCLIENT && (note::cursor(h) || columns::cursor(h)) => return LRESULT(1),
        WM_CONTEXTMENU if lp.0 == -1 && crate::undo::step(|| keys::handle(h, windows::Win32::UI::Input::KeyboardAndMouse::VK_APPS.0)) => {}
        WM_CONTEXTMENU => peek::keep_open(h, || crate::undo::step(|| menu::context(h, lp.0 == -1))),
        WM_MOUSEMOVE => {
            track_leave(h);
            tabs::off_bar(h);
            peek::enter(h);
            peek::reveal(h, xy(lp));
            if !note::track(h, xy(lp)) && !columns::track(h, xy(lp)) && !select::track(h, xy(lp)) {
                items::hover(h, items::index_at(h, xy(lp)));
            }
        }
        WM_MOUSELEAVE => {
            items::hover(h, None);
            peek::check(h);
        }
        WM_NCMOUSELEAVE => peek::check(h),
        WM_MOUSEWHEEL if note::pick_wheel(wheel(wp)) => {}
        WM_MOUSEWHEEL if wp.0 & MK_CONTROL != 0 => {
            if let Some(f) = fence_of(h) {
                crate::undo::step(|| items::set_icon(h, icons::step(f.look.icon, wheel(wp) > 0)));
            }
        }
        WM_MOUSEWHEEL => {
            let step = wheel(wp) * metrics(h).0 / 120 * if layout::side(h).scrolls_up(note::active(h)) { -1 } else { 1 };
            let moved = view(h, |v| {
                let to = (v.scroll - step).clamp(0, v.max_scroll);
                std::mem::replace(&mut v.scroll, to) != to
            });
            if moved == Some(true) {
                render(h);
            }
        }
        WM_CLOSE => {}
        WM_SYSCOMMAND if wp.0 & 0xFFF0 == SC_CLOSE as usize => {}
        WM_DESTROY => {
            pacer::leave(h);
            target::revoke(h);
            loader::discard(h);
            crate::settings::gone();
        }
        m if (WM_CHANGED..WM_CHANGED + TABS as u32).contains(&m) => {
            let i = (m - WM_CHANGED) as usize;
            view(h, |v| (!v.dirty.contains(&i)).then(|| v.dirty.push(i)));
            unsafe { SetTimer(Some(h), RELOAD, 150, None) };
        }
        loader::WM_LOADED => loader::receive(h, lp),
        WM_TIMER if wp.0 == RELOAD => {
            let _ = unsafe { KillTimer(Some(h), RELOAD) };
            items::refresh(h);
        }
        WM_TIMER if wp.0 == PEEK => peek::check(h),
        WM_TIMER if wp.0 == peek::REVEAL => peek::armed(h),
        pacer::WM_FRAME => {
            slide::tick(h);
            anim::tick(h)
        }
        WM_TIMER if wp.0 == PREPARE => paint::prepare(h),
        WM_TIMER if wp.0 == CARET && !note::blink(h) => filter::blink(h),
        WM_TIMER if wp.0 == note::SAVE => note::save(h),
        WM_TIMER if wp.0 == MISSING => loader::retry(h),
        WM_TIMER if wp.0 == press::RENAME => press::fire(h),
        WM_TIMER if wp.0 == POLL => items::poll(h),
        WM_COMMAND if (wp.0 >> 16) as u32 == EN_KILLFOCUS => edit::finish(h, true),
        _ => return unsafe { DefWindowProcW(h, m, wp, lp) },
    }
    LRESULT(0)
}
