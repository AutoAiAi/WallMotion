mod parts;
mod text;

use super::{layout, rows};
use crate::{
    i18n::T,
    layered::{chrome, popup},
    render::{flat, premul},
    win::*,
};
use parts::{SOFT, TINT, chip, pill, swatch, toggle};
use std::hash::{Hash, Hasher};
use windows::Win32::{Foundation::*, Graphics::Gdi::*};

pub(super) struct Geo {
    s: Box<dyn Fn(i32) -> i32>,
    key: u64,
    w: i32,
    ht: i32,
    top: i32,
    side: i32,
    x0: i32,
    x1: i32,
    x_end: i32,
    x_label: i32,
    width: i32,
    now: usize,
    heading: String,
    close: RECT,
    list: Vec<rows::Nav>,
    pages: Vec<(i32, i32)>,
    rows: Vec<rows::Row>,
    layout: Vec<(i32, i32)>,
    chips: Vec<Option<(i32, i32)>>,
}

impl Geo {
    fn first_line(&self, r: &rows::Row, y: i32, hh: i32) -> (i32, i32) {
        if r.desc.is_empty() && r.reset.is_none() { (y, y + hh) } else { (y + (self.s)(10), y + (self.s)(rows::SECOND_LINE)) }
    }

    fn chip(&self, r: &rows::Row) -> Option<(i32, i32)> {
        self.rows.iter().position(|x| std::ptr::eq(x, r)).and_then(|i| self.chips[i])
    }

    fn link(&self, r: &rows::Row, y: i32) -> Option<(i32, i32, i32, i32)> {
        let s = &self.s;
        rows::link(r).map(|(lx0, ly0, lx1, ly1)| (self.side + s(lx0), y + s(ly0), self.side + s(lx1), y + s(ly1)))
    }
}

fn key(parts: impl Hash) -> u64 {
    let mut h = std::hash::DefaultHasher::new();
    parts.hash(&mut h);
    h.finish()
}

pub(super) fn render(h: HWND) {
    let s = move |v| scale(h, v);
    let close = popup::close_rect(h);
    popup::paint(h, "settings", |frame, a| {
        let (w, ht) = (frame.w, frame.h);
        let rows = rows::fitted(a, a.panel.as_ref()?.page);
        a.panel.as_mut()?.shown = Some(rows.clone());
        #[cfg(debug_assertions)]
        parts::map(&rows, a.panel.as_ref()?.scroll);
        let chips_font = a.font(s(13), FW_SEMIBOLD.0);
        let (list, now) = (rows::sidebar(a), rows::current(a));
        let pages = layout::entries(list.len(), ht, s(96));
        #[cfg(debug_assertions)]
        parts::pages(
            &list
                .iter()
                .zip(&pages)
                .filter_map(|(e, y)| if let rows::Nav::Page(i) = *e { Some((a.t(rows::PAGES[i].0).to_string(), *y)) } else { None })
                .collect::<Vec<_>>(),
        );
        let heading = match rows::target(a) {
            Some(f) if f.tabs.len() > 1 => format!("{} – ({})", a.t(T::CustomizeTabs), rows::name(f)),
            Some(f) => format!("{} · {}", a.t(T::Customize).trim_end_matches('…'), rows::name(f)),
            None => a.t(T::Settings).trim_end_matches('…').to_string(),
        };
        let ui = chrome::palette();
        let p = a.panel.as_ref()?;
        let (top, side) = (s(rows::TOP), s(rows::SIDE));
        let (x0, x1) = (side + s(rows::CARD_X), w - s(rows::CARD_END));
        let x_end = x1 - s(16);
        let layout: Vec<(i32, i32)> = rows::layout(&rows).iter().map(|&(y, hh)| (top + s(y) - p.scroll, s(hh))).collect();
        let chips = rows
            .iter()
            .map(|r| match &r.ctl {
                rows::Ctl::Value(v) => Some(chip(x_end, rows::sized(chips_font, None, v).min(s(rows::CHIP_TEXT)), &s)),
                _ => None,
            })
            .collect();
        let id = key((w, ht, s(96), p.scroll, now, &heading, format!("{rows:?}{list:?}"), ui.text, a.rtl()));
        let (width, scroll, hover, link_hot, page_hover, close_hot) = (p.width, p.scroll, p.hover, p.link_hot, p.page_hover, p.close_hot);
        let g = Geo {
            s: Box::new(s),
            key: id,
            w,
            ht,
            top,
            side,
            x0,
            x1,
            x_end,
            x_label: side + s(rows::LINK_X),
            width,
            now,
            heading,
            close,
            list,
            pages,
            rows,
            layout,
            chips,
        };
        let cached = a.panel.as_mut()?.labels.take().filter(|l| l[0].key == id);
        let labels = match cached {
            Some(l) => l,
            None => text::passes(frame, a, &g),
        };
        let (body, all) = ((top, ht), (0, ht));
        chrome::background(frame, (chrome::TOP, Some(close_hot)), s);
        let mut c = frame.canvas();
        for (i, _) in rows::breaks(&g.list).iter().enumerate().filter(|(i, b)| **b && matches!(g.list[*i], rows::Nav::Page(_))) {
            let y = g.pages[i].0;
            c.rrect((s(22), y, side - s(22), y + 1), 0., flat(premul(ui.ink, 18)), body, false);
        }
        for (i, &(y0, y1)) in g.pages.iter().enumerate() {
            let r = (s(10), y0 + s(2), side - s(10), y1 - s(2));
            if g.list[i] == rows::Nav::Page(now) {
                c.rrect(r, s(10) as f32, flat(premul(ui.tint, TINT)), body, false);
            } else if page_hover == Some(i) {
                c.rrect(r, s(10) as f32, flat(premul(ui.ink, 14)), body, false);
            }
        }
        for (first, last) in rows::cards(&g.rows) {
            let (y0, y1) = (g.layout[first].0, g.layout[last].0 + g.layout[last].1);
            c.rrect((x0, y0, x1, y1), s(14) as f32, flat(premul(ui.card, 252)), body, false);
            c.rrect((x0, y0, x1, y1), s(14) as f32, flat(premul(ui.ink, 13)), body, true);
            for &(y, _) in &g.layout[first + 1..=last] {
                c.rrect((g.x_label, y, x1 - s(16), y + 1), 0., flat(premul(ui.ink, 18)), body, false);
            }
        }
        let mut anchors = vec![RECT::default(); g.rows.len()];
        for (i, (r, &(y, hh))) in g.rows.iter().zip(&g.layout).enumerate() {
            let cy = y + hh / 2;
            anchors[i] = match g.chips[i] {
                Some((c0, c1)) => RECT { left: c0, top: cy - s(15), right: c1, bottom: cy + s(15) },
                None if matches!(r.ctl, rows::Ctl::Swatch(_)) => {
                    RECT { left: x_end - s(34), top: cy - s(17), right: x_end, bottom: cy + s(17) }
                }
                None => RECT { left: g.x_label, top: cy - s(15), right: g.x_label + s(200), bottom: cy + s(15) },
            };
            if r.ctl == rows::Ctl::Note {
                c.rrect((x0, y, x1, y + hh - s(rows::NOTE_GAP)), s(12) as f32, flat(premul(ui.tint, SOFT)), body, false);
                continue;
            }
            if matches!(r.ctl, rows::Ctl::Title | rows::Ctl::Header) {
                continue;
            }
            if hover == Some(i) {
                c.rrect((x0 + s(5), y + s(4), x1 - s(5), y + hh - s(4)), s(10) as f32, flat(premul(ui.ink, 10)), body, false);
            }
            c.rrect((x0 + s(16), cy - s(16), x0 + s(48), cy + s(16)), s(9) as f32, flat(premul(ui.tint, TINT)), body, false);
            if let Some(l) = g.link(r, y) {
                pill(&mut c, l, ui.tint, if hover == Some(i) && link_hot { 64 } else { SOFT }, &s, body);
            }
            match &r.ctl {
                rows::Ctl::Toggle(on) => toggle(&mut c, (x_end, cy), *on, &s, (ui, body)),
                rows::Ctl::Swatch(col) => swatch(&mut c, (x_end, cy), *col, &s, (ui, body)),
                _ => {}
            }
            if let Some((c0, c1)) = g.chips[i] {
                pill(&mut c, (c0, cy - s(15), c1, cy + s(15)), ui.ink, 18, &s, body);
            }
        }
        if let Some((ty, th)) = crate::domain::scroll::thumb(ht - top, s(rows::total(&g.rows) + 16), scroll, s(24)) {
            c.rrect((w - s(10), top + ty, w - s(6), top + ty + th), s(2) as f32, flat(premul(ui.ink, 64)), body, false);
        }
        frame.layers_with(&labels[0], ui.text, (ui.shade, 190), all);
        frame.layers_with(&labels[1], ui.dim, (ui.shade, 190), all);
        frame.layers_with(&labels[2], ui.link, (ui.shade, 190), body);
        if scroll < s(rows::TOP + 16) + s(rows::total(&g.rows)) - ht {
            chrome::fade(frame, (side, x1 + s(2)), ht - s(1), s);
        }
        chrome::outline(frame, s);
        let p = a.panel.as_mut()?;
        (p.anchors, p.labels) = (anchors, Some(labels));
        Some(())
    });
}
