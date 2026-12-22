use super::{active, begin, body, changed, editing, pick, store, toolbar, values};
use crate::{
    app::{Note, with},
    domain::{
        note::{Doc, Pos, fonts},
        side::Geo,
    },
    fence::{layout, render, to_client, view},
    win::{cursor_pos, scale, window_rect},
};
use windows::Win32::{
    Foundation::{HWND, RECT},
    UI::{
        Input::KeyboardAndMouse::*,
        WindowsAndMessaging::{IDC_IBEAM, LoadCursorW, SetCursor},
    },
};

enum Hit {
    Tool(toolbar::Tool, toolbar::Rect),
    Check(usize),
    Text(Pos),
}

fn within((x0, y0, x1, y1): toolbar::Rect, (x, y): (i32, i32)) -> bool {
    (x0..x1).contains(&x) && (y0..y1).contains(&y)
}

fn tool_at(h: HWND, g: &Geo, p: (i32, i32)) -> Option<Option<(usize, toolbar::Tool, toolbar::Rect)>> {
    let (hx0, hy0, hx1, _) = g.head_rect();
    if super::head(h).is_none() || !within(g.head_rect(), p) {
        return None;
    }
    let palette = view(h, |v| v.note.as_ref().is_some_and(|n| n.palette)).unwrap_or(false);
    Some(toolbar::hit(hx1 - hx0, palette, (p.0 - hx0, p.1 - hy0), &|v| scale(h, v)))
}

fn hit(h: HWND, p: (i32, i32)) -> Option<Hit> {
    let g = layout::geo_now(h);
    let s = |v| scale(h, v);
    if let Some(t) = tool_at(h, &g, p) {
        return t.map(|(_, t, r)| Hit::Tool(t, r));
    }
    if !within(g.rows(), p) {
        return None;
    }
    with(|a| {
        let b = body(a, h, g.rows())?;
        let c = b.to_content(p, a.view(h)?.scroll);
        Some(b.check_at(c, s(3)).map_or_else(|| Hit::Text(b.layout.hit(c)), Hit::Check))
    })
    .flatten()
}

pub(super) fn note(h: HWND, f: impl FnOnce(&mut Note) -> bool) -> Option<bool> {
    view(h, |v| v.note.as_mut().map(f)).flatten()
}

fn check(h: HWND, line: usize) {
    if note(h, |n| n.ed.check(line)).is_some() {
        return changed(h, true);
    }
    let Some((tab, text)) = super::active_note(h) else { return };
    let mut ed = crate::domain::note::Editor::new(Doc::parse(&text));
    if ed.check(line) {
        store(h, tab, &ed.doc);
    }
}

pub(super) fn choose(h: HWND, kind: pick::Kind, value: &str) {
    let edited = note(h, |n| match kind {
        pick::Kind::Font => n.ed.set_font(fonts::id(value)),
        pick::Kind::Size => fonts::size(value).is_some_and(|pt| n.ed.set_size(pt)),
    });
    changed(h, edited == Some(true));
}

fn drop_down(h: HWND, k: pick::Kind, r: toolbar::Rect) {
    let g = layout::geo_now(h);
    let ((hx, hy, _, _), wr) = (g.head_rect(), window_rect(h));
    let (x, y) = (wr.left + hx, wr.top + hy);
    let anchor = RECT { left: x + r.0, top: y + r.1, right: x + r.2, bottom: y + r.3 };
    let current = with(|a| {
        let b = body(a, h, g.rows())?;
        let (font, size) = values(a.view(h)?.note.as_ref()?, &b);
        if k == pick::Kind::Font { font } else { size.map(|s| s.to_string()) }
    });
    pick::open(h, k, anchor, current.flatten());
    render(h);
}

fn tool(h: HWND, t: toolbar::Tool, r: toolbar::Rect, was: Option<pick::Kind>) {
    if let toolbar::Tool::Box(k) = t {
        return if was == Some(k) { render(h) } else { drop_down(h, k, r) };
    }
    let edited = note(h, |n| match t {
        toolbar::Tool::Flag(f) => n.ed.toggle(f),
        toolbar::Tool::Block(b) => n.ed.set_block(b),
        toolbar::Tool::Color => {
            n.palette ^= true;
            false
        }
        toolbar::Tool::Swatch(c) => {
            n.palette = false;
            n.ed.color(c)
        }
        toolbar::Tool::Box(_) => false,
    });
    changed(h, edited == Some(true));
}

pub(in crate::fence) fn down(h: HWND, p: (i32, i32), shift: bool) -> bool {
    if !active(h) {
        return false;
    }
    if crate::fence::masked(h) {
        return true;
    }
    let was = pick::opened(h);
    pick::close();
    match hit(h, p) {
        Some(Hit::Tool(t, r)) => tool(h, t, r, was),
        Some(Hit::Check(line)) => check(h, line),
        Some(Hit::Text(pos)) => {
            let extend = shift && editing(h);
            begin(h);
            note(h, |n| {
                n.ed.go(pos, extend);
                (n.drag, n.goal) = (true, None);
                true
            });
            unsafe { SetCapture(h) };
            changed(h, false);
        }
        None => return editing(h),
    }
    true
}

pub(in crate::fence) fn double(h: HWND, p: (i32, i32)) -> bool {
    match hit(h, p) {
        Some(Hit::Text(pos)) if editing(h) => {
            note(h, |n| {
                n.ed.word(pos);
                true
            });
            changed(h, false);
            true
        }
        _ => down(h, p, false),
    }
}

fn pin(v: i32, lo: i32, end: i32) -> i32 {
    v.clamp(lo, (end - 1).max(lo))
}

pub(in crate::fence) fn track(h: HWND, p: (i32, i32)) -> bool {
    if view(h, |v| v.note.as_ref().is_some_and(|n| n.drag)) == Some(true) {
        let g = layout::geo_now(h);
        let (x0, y0, x1, y1) = g.rows();
        let inside = (pin(p.0, x0, x1), pin(p.1, y0, y1));
        let pos = with(|a| body(a, h, g.rows()).and_then(|b| Some(b.layout.hit(b.to_content(inside, a.view(h)?.scroll))))).flatten();
        if let Some(pos) = pos {
            if p.1 < y0 || p.1 >= y1 {
                view(h, |v| v.scroll += if p.1 < y0 { -scale(h, 12) } else { scale(h, 12) });
            }
            note(h, |n| {
                n.ed.go(pos, true);
                true
            });
            changed(h, false);
        }
        return true;
    }
    if !editing(h) {
        return false;
    }
    let hot = tool_at(h, &layout::geo_now(h), p).flatten().map(|t| t.0);
    if note(h, |n| std::mem::replace(&mut n.hot, hot) != hot) == Some(true) {
        render(h);
    }
    false
}

pub(in crate::fence) fn up(h: HWND) -> bool {
    let was = note(h, |n| std::mem::take(&mut n.drag)) == Some(true);
    if was {
        let _ = unsafe { ReleaseCapture() };
    }
    was
}

pub(in crate::fence) fn cursor(h: HWND) -> bool {
    let text = active(h) && within(layout::geo_now(h).rows(), to_client(h, cursor_pos()));
    if text {
        unsafe { SetCursor(LoadCursorW(None, IDC_IBEAM).ok()) };
    }
    text
}

#[cfg(test)]
mod tests {
    #[test]
    fn a_note_with_no_room_for_rows_does_not_crash_while_selecting() {
        assert_eq!((super::pin(50, 10, 100), super::pin(-5, 10, 100), super::pin(500, 10, 100)), (50, 10, 99));
        assert_eq!(super::pin(40, 96, 80), 96, "the toolbar can be taller than the note");
    }
}
