mod input;
mod keys;
mod paint;
mod pick;
mod shape;
mod toolbar;

use super::{CARET, layout, read, render, update_tab, view};
use crate::{
    app::{Note, note_font, with},
    domain::note::{Doc, Editor, clean, fonts},
    win::scale,
};
use windows::Win32::{
    Foundation::HWND,
    UI::{
        Input::KeyboardAndMouse::{GetFocus, SetFocus},
        WindowsAndMessaging::{CreateCaret, DestroyCaret, KillTimer, SetCaretPos, SetForegroundWindow, SetTimer},
    },
};

pub(super) use input::{cursor, double, down, track, up};
pub(super) use keys::{key, typed};
pub(super) use paint::{caret, checks, colors, done, text, under};
pub(super) use pick::{opened as opened_pick, register_class as register_pick, wheel as pick_wheel};
pub(super) use shape::{Body, PAD, body, height};
pub(super) use toolbar::{Fonts as ToolFonts, State as ToolState, paint as toolbar};

pub(super) const SAVE: usize = 8;
const SAVE_MS: u32 = 2_000;

pub(super) fn active(h: HWND) -> bool {
    read(h, |f| f.active().note.is_some()) == Some(true)
}

pub(super) fn editing(h: HWND) -> bool {
    view(h, |v| v.note.is_some()) == Some(true)
}

pub(super) fn head(h: HWND) -> Option<i32> {
    let palette = view(h, |v| v.note.as_ref().map(|n| n.palette)).flatten()?;
    (!layout::side(h).vertical()).then(|| toolbar::height(h, crate::win::client_rect(h).right, palette))
}

pub(super) fn values(n: &Note, b: &Body) -> (Option<String>, Option<u8>) {
    let font = n.ed.font().map(|f| f.or(b.doc.font).map(fonts::name).unwrap_or_else(|| note_font().into()));
    let size = n.ed.size().map(|s| s.unwrap_or_else(|| fonts::pt(n.ed.block().scaled(fonts::px(b.base_pt)))));
    (font, size)
}

pub(super) fn tool_state(n: &Note, b: &Body, open: Option<pick::Kind>) -> ToolState {
    let (font, size) = values(n, b);
    ToolState { style: n.ed.style(), block: n.ed.block(), palette: n.palette, font, size, open, hot: n.hot }
}

fn active_note(h: HWND) -> Option<(u64, String)> {
    read(h, |f| f.active().note.clone().map(|n| (f.active().id, n))).flatten()
}

pub(super) fn begin(h: HWND) {
    if !super::masked(h) {
        start(h);
    }
}

fn start(h: HWND) {
    let Some((tab, text)) = active_note(h) else { return };
    if view(h, |v| v.note.as_ref().is_some_and(|n| n.tab != tab)) == Some(true) {
        finish(h);
    }
    let before = (!editing(h)).then(crate::undo::snapshot).flatten();
    let fresh = view(h, |v| {
        if v.note.is_some() {
            return false;
        }
        let ed = Editor::new(Doc::parse(&text));
        v.note = Some(Note { ed, tab, caret: true, palette: false, drag: false, goal: None, hot: None, before });
        true
    });
    if fresh == Some(true) {
        unsafe {
            let _ = SetForegroundWindow(h);
            let _ = SetFocus(Some(h));
            let _ = CreateCaret(h, None, 1, scale(h, 16));
        }
    }
    changed(h, false);
}

fn put(h: HWND, tab: u64, doc: &Doc) {
    let text = clean(&doc.text());
    update_tab(h, tab, |t| {
        if t.note.as_ref().is_some_and(|n| *n != text) {
            t.note = Some(text)
        }
    });
}

pub(super) fn store(h: HWND, tab: u64, doc: &Doc) {
    crate::undo::step(|| put(h, tab, doc));
}

pub(super) fn save(h: HWND) {
    let _ = unsafe { KillTimer(Some(h), SAVE) };
    if let Some((tab, doc)) = view(h, |v| v.note.as_ref().map(|n| (n.tab, n.ed.doc.clone()))).flatten() {
        put(h, tab, &doc);
    }
}

pub fn save_all() {
    with(|a| a.views.iter().filter(|v| v.note.is_some()).map(|v| v.hwnd).collect::<Vec<_>>())
        .unwrap_or_default()
        .into_iter()
        .for_each(save);
}

pub fn edits() -> Vec<(crate::domain::Config, u64)> {
    if with(|a| a.views.iter().any(|v| v.note.is_some())) != Some(true) {
        return vec![];
    }
    let Some(now) = crate::undo::snapshot() else { return vec![] };
    let split = |n: &mut Note| n.before.replace(now.clone()).map(|b| (b, n.tab));
    with(|a| a.views.iter_mut().filter_map(|v| split(v.note.as_mut()?)).collect()).unwrap_or_default()
}

pub(super) fn finish(h: HWND) {
    pick::close();
    let Some(n) = view(h, |v| v.note.take()).flatten() else { return };
    unsafe {
        let _ = KillTimer(Some(h), SAVE);
        let _ = DestroyCaret();
    }
    put(h, n.tab, &n.ed.doc);
    if let Some(before) = n.before {
        crate::undo::note_since(before, n.tab);
    }
}

pub(super) fn focus(h: HWND) {
    if editing(h) {
        changed(h, false);
    }
}

pub(super) fn blink(h: HWND) -> bool {
    if !editing(h) {
        return false;
    }
    let focused = unsafe { GetFocus() } == h;
    view(h, |v| v.note.iter_mut().for_each(|n| n.caret = focused && !n.caret));
    if !focused {
        let _ = unsafe { KillTimer(Some(h), CARET) };
    }
    render(h);
    true
}

pub(super) fn changed(h: HWND, edited: bool) {
    if edited {
        unsafe { SetTimer(Some(h), SAVE, SAVE_MS, None) };
    }
    view(h, |v| v.note.iter_mut().for_each(|n| n.caret = true));
    super::wake(h);
    layout::apply(h);
    let g = layout::geo_now(h);
    let (rows, pad) = (g.rows(), scale(h, shape::PAD));
    let view_h = rows.3 - rows.1;
    let spot = with(|a| {
        let b = body(a, h, rows)?;
        let v = a.view(h)?;
        let (x, y, ht) = b.layout.caret(v.note.as_ref()?.ed.caret);
        let before = v.scroll;
        if y < v.scroll {
            v.scroll = y;
        } else if y + ht + 2 * pad > v.scroll + view_h {
            v.scroll = y + ht + 2 * pad - view_h;
        }
        Some((before != v.scroll, (b.origin.0 + x, b.origin.1 + y - v.scroll)))
    });
    if let Some((moved, (x, y))) = spot.flatten() {
        let _ = unsafe { SetCaretPos(x, y) };
        if moved {
            render(h);
        }
    }
}

pub fn open_new(id: u64) {
    if let Some(h) = super::window(id) {
        start(h);
    }
}
