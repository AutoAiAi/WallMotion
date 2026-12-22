use super::pick::Kind;
use crate::{
    app::App,
    domain::note::{Block, Flag, Style},
    layered::{ACCENT, Frame, glyph},
    render::{blend, flat, premul},
    win::scale,
};
use windows::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::{DT_CENTER, DT_END_ELLIPSIS, DT_LEFT, DT_SINGLELINE, DT_VCENTER, FW_BOLD, FW_NORMAL, FW_SEMIBOLD, HFONT},
};

pub(in crate::fence) type Rect = (i32, i32, i32, i32);

const ROW: i32 = 32;
const BUTTON: i32 = 26;
const SWATCH: i32 = 18;
const FONT_BOX: i32 = 118;
const SIZE_BOX: i32 = 46;

#[derive(Clone, Copy, PartialEq, Debug)]
pub(in crate::fence) enum Tool {
    Box(Kind),
    Flag(Flag),
    Block(Block),
    Color,
    Swatch(Option<u32>),
}

pub(in crate::fence) const PALETTE: [Option<u32>; 8] =
    [None, Some(0x5548E8), Some(0x0C63F7), Some(0x00B9FF), Some(0x0CC616), Some(0xD47800), Some(0xB86487), Some(0x969696)];

const GROUPS: [&[Tool]; 5] = [
    &[Tool::Flag(Flag::Bold), Tool::Flag(Flag::Italic), Tool::Flag(Flag::Underline)],
    &[Tool::Block(Block::Title), Tool::Block(Block::Subtitle)],
    &[Tool::Block(Block::Bullet), Tool::Block(Block::Number), Tool::Block(Block::Task(false))],
    &[Tool::Color],
    &[Tool::Box(Kind::Font), Tool::Box(Kind::Size)],
];

pub(in crate::fence) struct State {
    pub style: Style,
    pub block: Block,
    pub palette: bool,
    pub font: Option<String>,
    pub size: Option<u8>,
    pub open: Option<Kind>,
    pub hot: Option<usize>,
}

pub(in crate::fence) struct Fonts {
    plain: HFONT,
    bold: HFONT,
    italic: HFONT,
    underline: HFONT,
    head: HFONT,
    glyphs: HFONT,
    small: HFONT,
}

impl Fonts {
    pub fn new(a: &mut App, h: HWND) -> Self {
        let px = scale(h, 13);
        Fonts {
            plain: a.font(px, FW_NORMAL.0),
            bold: a.font(px, FW_BOLD.0),
            italic: a.styled(px, FW_NORMAL.0, 1),
            underline: a.styled(px, FW_NORMAL.0, 2),
            head: a.font(scale(h, 12), FW_SEMIBOLD.0),
            glyphs: a.icon_font(scale(h, 14)),
            small: a.icon_font(scale(h, 9)),
        }
    }
}

fn width(t: Tool, w: i32, s: &impl Fn(i32) -> i32) -> i32 {
    match t {
        Tool::Box(Kind::Font) => s(FONT_BOX).min(w - s(12) - s(SIZE_BOX) - s(4)).max(s(40)),
        Tool::Box(Kind::Size) => s(SIZE_BOX),
        _ => s(BUTTON),
    }
}

fn placed(w: i32, s: &impl Fn(i32) -> i32) -> (Vec<(Tool, Rect)>, i32) {
    let (pad, gap, row, b) = (s(6), s(8), s(ROW), s(BUTTON));
    let (mut out, mut x, mut line) = (vec![], pad, 0);
    for g in GROUPS {
        let sep = if matches!(g[0], Tool::Box(_)) { s(4) } else { 0 };
        let span = g.iter().map(|&t| width(t, w, s)).sum::<i32>() + sep * (g.len() as i32 - 1);
        if x > pad && x + span > w - pad {
            (x, line) = (pad, line + 1);
        }
        for &t in g {
            let (tw, y) = (width(t, w, s), line * row + (row - b) / 2);
            out.push((t, (x, y, x + tw, y + b)));
            x += tw + sep;
        }
        x += gap - sep;
    }
    (out, line + 1)
}

pub(in crate::fence) fn height(h: HWND, w: i32, palette: bool) -> i32 {
    height_with(w, palette, &|v| scale(h, v))
}

fn height_with(w: i32, palette: bool, s: &impl Fn(i32) -> i32) -> i32 {
    s(ROW) * (placed(w, s).1 + if palette { swatch_rows(w, s) } else { 0 })
}

fn per_row(w: i32, s: &impl Fn(i32) -> i32) -> usize {
    ((w - s(10)) / (s(SWATCH) + s(10))).max(1) as usize
}

fn swatch_rows(w: i32, s: &impl Fn(i32) -> i32) -> i32 {
    PALETTE.len().div_ceil(per_row(w, s)) as i32
}

pub(in crate::fence) fn tools(w: i32, palette: bool, s: &impl Fn(i32) -> i32) -> Vec<(Tool, Rect)> {
    let (mut out, rows) = placed(w, s);
    if palette {
        let (d, per) = (s(SWATCH), per_row(w, s));
        for (i, c) in PALETTE.into_iter().enumerate() {
            let (col, line) = ((i % per) as i32, (rows + (i / per) as i32));
            let (x, y) = (s(10) + col * (d + s(10)), line * s(ROW) + (s(ROW) - d) / 2);
            out.push((Tool::Swatch(c), (x, y, x + d, y + d)));
        }
    }
    out
}

pub(in crate::fence) fn hit(w: i32, palette: bool, (x, y): (i32, i32), s: &impl Fn(i32) -> i32) -> Option<(usize, Tool, Rect)> {
    let slack = s(3);
    let found = tools(w, palette, s)
        .into_iter()
        .enumerate()
        .find(|(_, (_, (x0, y0, x1, y1)))| (x0 - slack..x1 + slack).contains(&x) && (y0 - slack..y1 + slack).contains(&y));
    found.map(|(i, (t, r))| (i, t, r))
}

fn on(t: Tool, st: &State) -> bool {
    match t {
        Tool::Box(k) => st.open == Some(k),
        Tool::Flag(f) => f.get(&st.style),
        Tool::Block(b) => st.block.kind() == b.kind(),
        Tool::Color => st.palette,
        Tool::Swatch(c) => st.style.color == c,
    }
}

fn label(t: Tool, f: &Fonts) -> Option<(HFONT, String)> {
    Some(match t {
        Tool::Flag(Flag::Bold) => (f.bold, "B".into()),
        Tool::Flag(Flag::Italic) => (f.italic, "I".into()),
        Tool::Flag(Flag::Underline) => (f.underline, "U".into()),
        Tool::Block(Block::Title) => (f.head, "H1".into()),
        Tool::Block(Block::Subtitle) => (f.head, "H2".into()),
        Tool::Block(Block::Bullet) => (f.glyphs, glyph::BULLETS.into()),
        Tool::Block(Block::Number) => (f.head, "1.".into()),
        Tool::Block(_) => (f.glyphs, glyph::TASKS.into()),
        Tool::Color => (f.bold, "A".into()),
        Tool::Swatch(None) => (f.plain, "A".into()),
        Tool::Swatch(Some(_)) | Tool::Box(_) => return None,
    })
}

fn boxed(tb: &Frame, r: Rect, text: &str, f: &Fonts, s: &impl Fn(i32) -> i32) {
    let arrow = s(16);
    let area = RECT { left: r.0 + s(7), top: r.1, right: r.2 - arrow, bottom: r.3 };
    tb.text(f.plain, text, area, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    let chevron = RECT { left: r.2 - arrow - s(2), top: r.1, right: r.2 - s(2), bottom: r.3 };
    tb.text(f.small, &glyph::DOWN.to_string(), chevron, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

pub(in crate::fence) fn paint(
    main: &mut Frame,
    (x0, y0, x1, y1): Rect,
    st: &State,
    fonts: &Fonts,
    (fg, shade, ink): (u32, (u32, u8), u32),
    s: &impl Fn(i32) -> i32,
) {
    let (w, ht) = (x1 - x0, y1 - y0);
    let Some(mut tb) = Frame::new(w, ht) else { return };
    let tools = tools(w, st.palette, s);
    let rad = s(5) as f32;
    for (i, &(t, r)) in tools.iter().enumerate() {
        let (cx, cy) = ((r.0 + r.2) / 2, (r.1 + r.3) / 2);
        match t {
            Tool::Swatch(c) => {
                let fill = c.map_or(premul(ink, 30), |c| premul(c, 255));
                tb.canvas().rrect(r, (r.2 - r.0) as f32 / 2., flat(fill), (0, ht), false);
                let ring = if on(t, st) { premul(ACCENT, 255) } else { premul(ink, if st.hot == Some(i) { 160 } else { 70 }) };
                tb.canvas().rrect(
                    (r.0 - s(2), r.1 - s(2), r.2 + s(2), r.3 + s(2)),
                    (r.2 - r.0) as f32 / 2. + 2.,
                    flat(ring),
                    (0, ht),
                    true,
                );
            }
            Tool::Box(k) => {
                let fill = if st.hot == Some(i) { 30 } else { 16 };
                tb.canvas().rrect(r, rad, flat(premul(ink, fill)), (0, ht), false);
                let ring = if on(t, st) { premul(ACCENT, 255) } else { premul(ink, 60) };
                tb.canvas().rrect(r, rad, flat(ring), (0, ht), true);
                let text = match k {
                    Kind::Font => st.font.clone().unwrap_or_default(),
                    Kind::Size => st.size.map(|p| p.to_string()).unwrap_or_default(),
                };
                boxed(&tb, r, &text, fonts, s);
            }
            _ if on(t, st) => tb.canvas().rrect(r, rad, flat(premul(ink, 44)), (0, ht), false),
            _ if st.hot == Some(i) => tb.canvas().rrect(r, rad, flat(premul(ink, 22)), (0, ht), false),
            _ => {}
        }
        if t == Tool::Color {
            let bar = (cx - s(6), r.3 - s(7), cx + s(6), r.3 - s(4));
            tb.canvas().rrect(bar, 1., flat(premul(st.style.color.unwrap_or(fg), 255)), (0, ht), false);
        }
        if let Some((font, text)) = label(t, fonts) {
            let lift = if t == Tool::Color { s(2) } else { 0 };
            let area = RECT { left: cx - s(14), top: cy - s(12) - lift, right: cx + s(14), bottom: cy + s(12) - lift };
            tb.text(font, &text, area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
    let line = ht - 1;
    tb.canvas().rrect((s(8), line, w - s(8), line + 1), 0., flat(premul(ink, 34)), (0, ht), false);
    tb.flush();
    tb.text_layers_with(fg, shade, s(1), (0, ht));
    let c = main.canvas();
    blend(c.px, c.w, tb.canvas.px(), w, (x0, y0));
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_color_swatch_fits_in_a_narrow_note() {
        let s = |v: i32| v;
        for w in [120, 160, 240, 400] {
            let swatches: Vec<Rect> =
                tools(w, true, &s).into_iter().filter(|(t, _)| matches!(t, Tool::Swatch(_))).map(|(_, r)| r).collect();
            assert_eq!(swatches.len(), PALETTE.len());
            assert!(swatches.iter().all(|r| r.2 <= w), "{w} px: {swatches:?}");
            let bottom = swatches.iter().map(|r| r.3).max().unwrap_or(0);
            assert!(bottom <= height_with(w, true, &s), "{w} px: the toolbar is tall enough for every row of swatches");
        }
    }
}
