use super::super::note::{self, Body, ToolFonts};
use crate::{app::View, layered::Frame};

type Rect = (i32, i32, i32, i32);

pub(super) fn notes(
    frame: &mut Frame,
    b: &Body,
    v: &View,
    (fg, shade, ink): (u32, (u32, u8), u32),
    (head, rows): (Rect, (i32, i32)),
    tools: Option<&ToolFonts>,
    s: &impl Fn(i32) -> i32,
) {
    let all = (0, frame.h);
    for c in note::colors(b) {
        frame.clear_mask();
        note::text(frame, b, v.scroll, Some(c), s);
        frame.flush();
        frame.text_layers_with(c, shade, s(2), all);
    }
    frame.clear_mask();
    if note::checks(frame, b, v.scroll) {
        frame.flush();
        frame.text_layers_with(0xFF_FFFF, (0, 0), s(1), all);
    }
    let Some(n) = v.note.as_ref().filter(|_| b.editing) else { return };
    note::caret(&mut frame.canvas(), b, v.scroll, n, fg, rows);
    if let Some(t) = tools.filter(|_| head.3 > head.1) {
        frame.unclip();
        note::toolbar(frame, head, &note::tool_state(n, b, note::opened_pick(v.hwnd)), t, (fg, shade, ink), s);
    }
}
