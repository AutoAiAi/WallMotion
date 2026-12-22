use super::{body, changed, editing, finish, input::note};
use crate::{
    app::with,
    domain::note::{Flag, Pos},
    fence::layout,
    i18n::T,
    report,
    shell::clip,
    win::key_down,
};
use std::cell::Cell;
use windows::Win32::{
    Foundation::{HWND, WPARAM},
    System::Diagnostics::Debug::MessageBeep,
    UI::{Input::KeyboardAndMouse::*, WindowsAndMessaging::MB_OK},
};

enum Act {
    Finish,
    Copy(String),
    Cut(String),
    Paste,
    Changed(bool),
}

fn fit(ok: bool) -> bool {
    if !ok {
        let _ = unsafe { MessageBeep(MB_OK) };
    }
    ok
}

fn act(h: HWND, k: VIRTUAL_KEY, (ctrl, shift): (bool, bool)) -> Option<Act> {
    let g = layout::geo_now(h);
    let view_h = g.rows().3 - g.rows().1;
    let moves = matches!(k, VK_UP | VK_DOWN | VK_HOME | VK_END | VK_PRIOR | VK_NEXT);
    with(|a| {
        let b = if moves { Some(body(a, h, g.rows())?) } else { None };
        let n = a.view(h)?.note.as_mut()?;
        let e = &mut n.ed;
        let (x, y, _) = b.as_ref().map_or((0, 0, 0), |b| b.layout.caret(e.caret));
        let b = || b.as_ref().map(|b| &b.layout);
        let mut goal = None;
        let edited = match k {
            VK_ESCAPE => return Some(Act::Finish),
            VK_RETURN if ctrl => return Some(Act::Finish),
            VK_RETURN => fit(e.enter()),
            VK_BACK => e.backspace(ctrl),
            VK_DELETE => e.delete(ctrl),
            VK_LEFT | VK_RIGHT => {
                e.step(k == VK_RIGHT, ctrl, shift);
                false
            }
            VK_UP | VK_DOWN => {
                let gx = n.goal.unwrap_or(x);
                let edge = if k == VK_UP { Pos::default() } else { e.end() };
                e.go(b()?.vertical(e.caret, gx, k == VK_DOWN).unwrap_or(edge), shift);
                goal = Some(gx);
                false
            }
            VK_HOME | VK_END => {
                let p = match (k == VK_HOME, ctrl) {
                    (true, true) => Pos::default(),
                    (true, false) => b()?.home(e.caret),
                    (false, true) => e.end(),
                    (false, false) => b()?.end(e.caret),
                };
                e.go(p, shift);
                false
            }
            VK_PRIOR | VK_NEXT => {
                e.go(b()?.hit((x, if k == VK_PRIOR { y - view_h } else { y + view_h })), shift);
                false
            }
            VK_A if ctrl => {
                e.select_all();
                false
            }
            VK_C if ctrl => return Some(Act::Copy(e.selected())),
            VK_X if ctrl => return Some(Act::Cut(e.selected())),
            VK_V if ctrl => return Some(Act::Paste),
            VK_Y if ctrl => e.redo(),
            VK_Z if ctrl && shift => e.redo(),
            VK_Z if ctrl => e.undo(),
            VK_B if ctrl => e.toggle(Flag::Bold),
            VK_I if ctrl => e.toggle(Flag::Italic),
            VK_U if ctrl => e.toggle(Flag::Underline),
            _ => return None,
        };
        n.goal = goal;
        Some(Act::Changed(edited))
    })
    .flatten()
}

pub(in crate::fence) fn key(h: HWND, vk: u16) -> bool {
    if !editing(h) {
        return false;
    }
    if super::pick::key(h, vk) {
        return true;
    }
    let (k, ctrl) = (VIRTUAL_KEY(vk), key_down(VK_CONTROL) && !key_down(VK_MENU));
    if ctrl && k == VK_TAB {
        finish(h);
        return false;
    }
    match act(h, k, (ctrl, key_down(VK_SHIFT))) {
        Some(Act::Finish) => finish(h),
        Some(Act::Copy(t)) => {
            copy(h, &t);
        }
        Some(Act::Cut(t)) => {
            if copy(h, &t) && note(h, |n| n.ed.cut()) == Some(true) {
                changed(h, true);
            }
        }
        Some(Act::Paste) => {
            if let Some(t) = clip::text(h)
                && fit(note(h, |n| n.ed.insert(&t)) == Some(true))
            {
                changed(h, true);
            }
        }
        Some(Act::Changed(edited)) => changed(h, edited),
        None => {}
    }
    true
}

fn copy(h: HWND, t: &str) -> bool {
    let ok = !t.is_empty() && clip::set_text(h, t);
    if !t.is_empty() && !ok {
        report::alert(T::ErrClipboard, "");
    }
    ok
}

thread_local! {
    static HIGH: Cell<u16> = const { Cell::new(0) };
}

pub(in crate::fence) fn typed(h: HWND, wp: WPARAM) -> bool {
    if !editing(h) {
        return false;
    }
    let u = wp.0 as u16;
    if (0xD800..0xDC00).contains(&u) {
        HIGH.with(|c| c.set(u));
        return true;
    }
    let c = if (0xDC00..0xE000).contains(&u) {
        char::decode_utf16([HIGH.with(|c| c.take()), u]).next().and_then(|r| r.ok())
    } else {
        crate::win::typed(wp)
    };
    if c.is_some_and(|c| super::pick::typed(h, c)) {
        return true;
    }
    if let Some(c) = c
        && fit(note(h, |n| n.ed.insert(&c.to_string())) == Some(true))
    {
        changed(h, true);
    }
    true
}
