use super::super::layout;
use crate::{
    app::{App, note_font, with},
    domain::note::{self as nt, Block, Doc, Layout, Line, Metrics, Row, Shape, Style, fonts},
    layered,
    win::scale,
};
use std::{
    cell::RefCell,
    collections::HashMap,
    hash::{DefaultHasher, Hash, Hasher},
};
use windows::Win32::{
    Foundation::HWND,
    Graphics::Gdi::{FW_BOLD, FW_NORMAL, FW_SEMIBOLD, HFONT},
};

pub(in crate::fence) const PAD: i32 = 10;
const INDENT: i32 = 22;
const GAP: i32 = 3;

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
struct Key {
    block: Block,
    style: Style,
}

pub(in crate::fence) struct Body {
    pub doc: Doc,
    pub layout: Layout,
    pub origin: (i32, i32),
    pub indent: i32,
    pub numbers: Vec<usize>,
    pub editing: bool,
    pub glyphs: HFONT,
    pub line_h: i32,
    pub base_px: i32,
    pub base_pt: u8,
    fonts: Vec<(Key, HFONT, (i32, i32))>,
}

thread_local! {
    static SHAPES: RefCell<(usize, HashMap<u64, Shape>)> = RefCell::default();
}

const CACHED: usize = 500_000;

fn key(l: &Line, s: Style) -> Key {
    let block = if l.block.size() > 0 || l.block == Block::Task(true) { l.block } else { Block::Text };
    Key { block, style: Style { color: None, ..s } }
}

fn make(a: &mut App, h: HWND, doc: &Doc, base: i32, k: Key) -> HFONT {
    let name = k.style.font.or(doc.font).map(fonts::name);
    let px = k.style.size.map_or_else(|| k.block.scaled(base), |pt| scale(h, fonts::px(pt)));
    let weight = match (k.style.bold, k.block.size() > 0) {
        (true, _) => FW_BOLD.0,
        (_, true) => FW_SEMIBOLD.0,
        _ => FW_NORMAL.0,
    };
    let flags = k.style.italic as u32 | (k.style.underline as u32) << 1 | ((k.block == Block::Task(true)) as u32) << 2;
    a.typeface(name.as_deref().unwrap_or(note_font()), px, weight, flags)
}

fn utf16(text: &[char]) -> (Vec<u16>, Vec<usize>) {
    let (mut wide, mut ends) = (vec![], vec![]);
    for c in text {
        wide.extend_from_slice(c.encode_utf16(&mut [0; 2]));
        ends.push(wide.len());
    }
    (wide, ends)
}

impl Body {
    fn find(&self, line: &Line, s: Style) -> &(Key, HFONT, (i32, i32)) {
        let k = key(line, s);
        self.fonts.iter().find(|f| f.0 == k).unwrap_or(&self.fonts[0])
    }

    pub fn font(&self, line: &Line, s: Style) -> HFONT {
        self.find(line, s).1
    }

    pub fn ascent(&self, line: &Line, s: Style) -> i32 {
        self.find(line, s).2.0
    }

    fn shape(&self, l: &Line) -> Shape {
        let mut k = DefaultHasher::new();
        (l, self.base_px, self.doc.font, self.doc.size).hash(&mut k);
        let key = k.finish();
        if let Some(v) = SHAPES.with(|c| c.borrow().1.get(&key).cloned()) {
            return v;
        }
        let out = self.measure(l);
        SHAPES.with(|c| {
            let mut c = c.borrow_mut();
            if c.0 + out.adv.len() > CACHED {
                *c = Default::default();
            }
            c.0 += out.adv.len();
            c.1.insert(key, out.clone());
        });
        out
    }

    fn measure(&self, l: &Line) -> Shape {
        let mut out = Shape { adv: vec![0], asc: vec![], desc: vec![] };
        for (a, z, s) in l.runs(0, l.len()) {
            let (_, font, (asc, desc)) = *self.find(l, s);
            let (wide, ends) = utf16(&l.text[a..z]);
            let (dx, x) = (layered::extents(font, &wide), *out.adv.last().unwrap_or(&0));
            out.adv.extend(ends.into_iter().map(|e| x + dx[e - 1]));
            out.asc.extend(std::iter::repeat_n(asc, z - a));
            out.desc.extend(std::iter::repeat_n(desc, z - a));
        }
        let (asc, desc) = self.find(l, l.styles.last().copied().unwrap_or_default()).2;
        out.asc.push(asc);
        out.desc.push(desc);
        out
    }

    pub fn wide(&self, l: &Line, (a, z): (usize, usize)) -> Vec<u16> {
        utf16(&l.text[a..z]).0
    }

    pub fn check_box(&self, r: &Row) -> (i32, i32, i32, i32) {
        let b = (self.line_h * 3 / 4).max(8);
        let (x, y) = ((self.indent - b) / 2 - b / 6, r.y + (r.h - b) / 2);
        (x, y, x + b, y + b)
    }

    pub fn check_at(&self, (x, y): (i32, i32), slack: i32) -> Option<usize> {
        let mut tasks = self.layout.rows.iter().filter(|r| r.start == 0 && matches!(self.doc.lines[r.line].block, Block::Task(_)));
        tasks
            .find(|r| {
                let (x0, y0, x1, y1) = self.check_box(r);
                (x0 - slack..x1 + slack).contains(&x) && (y0 - slack..y1 + slack).contains(&y)
            })
            .map(|r| r.line)
    }

    pub fn to_content(&self, (x, y): (i32, i32), scroll: i32) -> (i32, i32) {
        (x - self.origin.0, y - self.origin.1 + scroll)
    }
}

pub(in crate::fence) fn doc(a: &mut App, h: HWND) -> Option<(Doc, bool)> {
    let tab = a.fence_of(h)?.active();
    let (text, id) = (tab.note.clone()?, tab.id);
    match a.view(h)?.note.as_ref().filter(|n| n.tab == id) {
        Some(n) => Some((n.ed.doc.clone(), true)),
        None => Some((Doc::parse(&text), false)),
    }
}

pub(in crate::fence) fn body(a: &mut App, h: HWND, (x0, y0, x1, _): (i32, i32, i32, i32)) -> Option<Body> {
    let (doc, editing) = doc(a, h)?;
    let base_pt = doc.size.unwrap_or(fonts::DEFAULT_PT);
    let base_px = scale(h, fonts::px(base_pt));
    let mut keys = vec![Key { block: Block::Text, style: Style::default() }];
    for l in &doc.lines {
        for s in l.styles.iter().copied().chain([Style::default()]) {
            let k = key(l, s);
            if !keys.contains(&k) {
                keys.push(k);
            }
        }
    }
    let fonts: Vec<(Key, HFONT, (i32, i32))> = keys
        .into_iter()
        .map(|k| {
            let f = make(a, h, &doc, base_px, k);
            (k, f, layered::ascent(f))
        })
        .collect();
    let line_h = fonts[0].2.0 + fonts[0].2.1;
    let m = Metrics { indent: scale(h, INDENT), gap: scale(h, GAP) };
    let pad = scale(h, PAD);
    let glyphs = a.icon_font((line_h * 3 / 4).max(8) * 3 / 4);
    let mut b = Body {
        numbers: doc.numbers(),
        doc,
        layout: Layout::default(),
        origin: (x0 + pad, y0 + pad),
        indent: m.indent,
        editing,
        glyphs,
        line_h,
        base_px,
        base_pt,
        fonts,
    };
    b.layout = nt::layout(&b.doc, (x1 - x0 - 2 * pad).max(1), &m, &mut |l: &Line| b.shape(l));
    Some(b)
}

pub(in crate::fence) fn height(h: HWND, w: i32) -> Option<i32> {
    let rows = layout::geo(h, (w, 100_000)).rows();
    with(|a| body(a, h, rows).map(|b| b.layout.height + 2 * scale(h, PAD))).flatten()
}
