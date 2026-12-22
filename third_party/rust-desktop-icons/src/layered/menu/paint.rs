use super::level::{LEVELS, PAD, TEXT_X};
use crate::{
    layered::{Frame, Labels, chrome, glyph, popup},
    render::{flat, premul},
    win::{Entry, scale},
};
use std::hash::{Hash, Hasher};
use windows::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::{DT_CENTER, DT_END_ELLIPSIS, DT_LEFT, DT_RIGHT, DT_RTLREADING, DT_SINGLELINE, DT_VCENTER, FW_NORMAL, HFONT},
};

struct Look<'a> {
    rows: Vec<(&'a Entry, i32, i32)>,
    side: Box<dyn Fn(i32, i32) -> (i32, i32) + 'a>,
    label: (i32, i32),
    mark: (i32, i32),
    rtl: bool,
}

fn texts(frame: &mut Frame, l: &Look, (font, icons, small): (HFONT, HFONT, HFONT), s: &impl Fn(i32) -> i32, key: u64) -> [Labels; 3] {
    crate::perf::mark("menu.text", 0, 0.);
    let at = |y0: i32, y1: i32, (a, b): (i32, i32)| RECT { left: a, top: y0, right: b, bottom: y1 };
    let text = DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | if l.rtl { DT_RIGHT | DT_RTLREADING } else { DT_LEFT };
    let center = DT_CENTER | DT_VCENTER | DT_SINGLELINE;
    let arrow = if l.rtl { glyph::CHEVRON_LEFT } else { glyph::CHEVRON_RIGHT };
    for &(e, y0, y1) in l.rows.iter().filter(|(e, _, _)| !e.off) {
        frame.text(font, &e.text, at(y0, y1, l.label), text);
    }
    frame.flush();
    let main = frame.labels(key, s(1));
    frame.clear_mask();
    for &(e, y0, y1) in &l.rows {
        if e.off {
            frame.text(font, &e.text, at(y0, y1, l.label), text);
        }
        if e.sub.is_some() {
            frame.text(small, &arrow.to_string(), at(y0, y1, l.mark), center);
        }
    }
    frame.flush();
    let dim = frame.labels(key, s(1));
    frame.clear_mask();
    for &(e, y0, y1) in &l.rows {
        if let Some(g) = e.glyph {
            frame.text(icons, &g.to_string(), at(y0, y1, (l.side)(s(8), s(30))), center);
        }
        if e.check {
            frame.text(small, &glyph::CHECK.to_string(), at(y0, y1, l.mark), center);
        }
    }
    frame.flush();
    let accent = frame.labels(key, s(1));
    frame.clear_mask();
    [main, dim, accent]
}

pub(super) fn render(win: HWND) {
    let s = move |v| scale(win, v);
    popup::paint(win, "menu", |frame, a| {
        let fonts = (a.font(s(13), FW_NORMAL.0), a.icon_font(s(13)), a.icon_font(s(9)));
        LEVELS.with_borrow_mut(|st| {
            let rtl = st.rtl;
            let lv = st.levels.iter_mut().find(|l| l.win == win)?;
            let (w, ht, ui) = (frame.w, frame.h, chrome::palette());
            let all = (0, ht);
            let side = move |l: i32, r: i32| if rtl { (w - r, w - l) } else { (l, r) };
            let inset = s(if lv.items.iter().any(|e| e.glyph.is_some()) { TEXT_X } else { 14 });
            let shown: Vec<(usize, i32, i32)> = lv
                .ys
                .iter()
                .enumerate()
                .map(|(i, &(a, b))| (i, a - lv.scroll, b - lv.scroll))
                .filter(|&(_, a, b)| b > 0 && a < ht)
                .collect();
            let key = {
                let mut h = std::hash::DefaultHasher::new();
                (w, ht, lv.scroll, rtl, ui.text, s(96)).hash(&mut h);
                h.finish()
            };
            let cached = lv.labels.take().filter(|l| l[0].key == key);
            let labels = match cached {
                Some(l) => l,
                None => {
                    let rows = shown.iter().map(|&(i, y0, y1)| (&lv.items[i], y0, y1)).filter(|(e, _, _)| !e.sep).collect();
                    let look = Look { rows, side: Box::new(side), label: side(inset, w - s(30)), mark: side(w - s(26), w - s(8)), rtl };
                    texts(frame, &look, fonts, &s, key)
                }
            };
            let mut c = frame.canvas();
            c.rrect((0, 0, w, ht), s(8) as f32, flat(premul(ui.card, 255)), all, false);
            c.rrect((0, 0, w, ht), s(8) as f32, flat(premul(ui.ink, 30)), all, true);
            for &(i, y0, y1) in &shown {
                if lv.items[i].sep {
                    let y = (y0 + y1) / 2;
                    c.rrect((s(10), y, w - s(10), y + 1), 0., flat(premul(ui.ink, 26)), all, false);
                } else if lv.hot == Some(i) || (lv.hot.is_none() && lv.anchor == Some(i)) {
                    c.rrect((s(PAD), y0, w - s(PAD), y1), s(5) as f32, flat(premul(ui.ink, 16)), all, false);
                }
            }
            if let Some((top, len)) = crate::domain::scroll::thumb(ht, lv.full, lv.scroll, s(24)) {
                let x = if rtl { s(2) } else { w - s(5) };
                c.rrect((x, top, x + s(3), top + len), s(2) as f32, flat(premul(ui.ink, 70)), all, false);
            }
            frame.layers_with(&labels[0], ui.text, (ui.shade, 190), all);
            frame.layers_with(&labels[1], ui.dim, (ui.shade, 190), all);
            frame.layers_with(&labels[2], ui.link, (ui.shade, 190), all);
            lv.labels = Some(labels);
            Some(())
        })
    });
}
