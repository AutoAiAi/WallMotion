use super::{super::rows, Geo};
use crate::{
    app::App,
    layered::{Frame, Labels, glyph},
};
use windows::Win32::{Foundation::RECT, Graphics::Gdi::*};

pub(super) fn passes(frame: &mut Frame, a: &mut App, g: &Geo) -> [Labels; 3] {
    let s = &g.s;
    let (heading, title, group, label, desc, note_font, strong, chips, icons, tiny, side_font) = (
        a.font(s(24), FW_SEMIBOLD.0),
        a.font(s(15), FW_SEMIBOLD.0),
        a.font(s(13), FW_SEMIBOLD.0),
        a.font(s(14), FW_NORMAL.0),
        a.font(s(12), FW_NORMAL.0),
        a.font(s(13), FW_NORMAL.0),
        a.font(s(12), FW_SEMIBOLD.0),
        a.font(s(13), FW_SEMIBOLD.0),
        a.icon_font(s(15)),
        a.icon_font(s(10)),
        a.font(s(13), FW_NORMAL.0),
    );
    crate::perf::mark("settings.text", 0, 0.);
    let left = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;
    let center = DT_CENTER | DT_VCENTER | DT_SINGLELINE;
    let (side, top, w, ht) = (g.side, g.top, g.w, g.ht);
    let content = (side, top, w, ht);
    frame.text(title, &g.heading, RECT { left: s(22), top: 0, right: w - s(60), bottom: top }, left);
    for (e, &(y0, y1)) in g.list.iter().zip(&g.pages) {
        if let rows::Nav::Page(i) = *e
            && i != g.now
        {
            frame.text(side_font, a.t(rows::PAGES[i].0), RECT { left: s(52), top: y0, right: side - s(14), bottom: y1 }, left);
        }
    }
    frame.clip(content);
    for (r, &(y, hh)) in g.rows.iter().zip(&g.layout) {
        let (ly0, ly1) = g.first_line(r, y, hh);
        let line = RECT { left: g.x_label, top: ly0, right: g.x_end, bottom: ly1 };
        match &r.ctl {
            rows::Ctl::Title => frame.text(heading, &r.label, RECT { left: g.x0 + s(4), top: y, right: g.x1, bottom: y + s(42) }, left),
            rows::Ctl::Header | rows::Ctl::Button => {}
            rows::Ctl::Note => {
                let at = RECT { left: g.x0 + s(46), top: y + s(11), right: g.x1 - s(16), bottom: y + hh - s(rows::NOTE_GAP) };
                frame.text(note_font, &r.label, at, DT_LEFT | DT_WORDBREAK);
            }
            rows::Ctl::Value(v) => {
                let Some((c0, _)) = g.chip(r) else { continue };
                let mid = y + hh / 2;
                frame.text(label, &r.label, RECT { right: c0 - s(12), ..line }, left);
                frame.text(chips, v, RECT { left: c0 + s(14), top: mid - s(15), right: g.x_end - s(26), bottom: mid + s(15) }, left);
            }
            _ => frame.text(label, &r.label, RECT { right: g.x_end - s(r.ctl_w), ..line }, left),
        }
    }
    frame.unclip();
    frame.flush();
    let main = frame.labels(g.key, s(1));
    frame.clear_mask();
    frame.text(icons, &glyph::CLOSE.to_string(), g.close, center);
    for (e, &(y0, y1)) in g.list.iter().zip(&g.pages) {
        match *e {
            rows::Nav::Group(k) => {
                let at = RECT { left: s(22), top: y0 + s(10), right: side - s(10), bottom: y1 };
                frame.text(strong, a.t(rows::GROUPS[k].0), at, left);
            }
            rows::Nav::Page(i) if i != g.now => {
                frame.text(icons, &rows::PAGES[i].1.to_string(), RECT { left: s(20), top: y0, right: s(44), bottom: y1 }, center);
            }
            _ => {}
        }
    }
    frame.clip(content);
    for (r, &(y, hh)) in g.rows.iter().zip(&g.layout) {
        match r.ctl {
            rows::Ctl::Header => frame.text(group, &r.label, RECT { left: g.x0 + s(6), top: y + s(16), right: g.x1, bottom: y + hh }, left),
            _ if !r.desc.is_empty() => {
                let right = g.x_label + s(super::layout::text_w(r, g.width));
                let at = RECT { left: g.x_label, top: y + s(rows::SECOND_LINE), right, bottom: y + hh - s(4) };
                frame.text(desc, &r.desc, at, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);
            }
            _ => {}
        }
        if g.chip(r).is_some() {
            let at = RECT { left: g.x_end - s(24), top: y + hh / 2 - s(15), right: g.x_end - s(10), bottom: y + hh / 2 + s(15) };
            frame.text(tiny, &glyph::CHEVRON_DOWN.to_string(), at, center);
        }
    }
    frame.unclip();
    frame.flush();
    let dim = frame.labels(g.key, s(1));
    frame.clear_mask();
    if let Some(&(y0, y1)) = g.list.iter().position(|e| *e == rows::Nav::Page(g.now)).and_then(|i| g.pages.get(i)) {
        frame.text(icons, &rows::PAGES[g.now].1.to_string(), RECT { left: s(20), top: y0, right: s(44), bottom: y1 }, center);
        frame.text(chips, a.t(rows::PAGES[g.now].0), RECT { left: s(52), top: y0, right: side - s(14), bottom: y1 }, left);
    }
    frame.clip(content);
    for (r, &(y, hh)) in g.rows.iter().zip(&g.layout) {
        let (ly0, ly1) = g.first_line(r, y, hh);
        match r.ctl {
            rows::Ctl::Title | rows::Ctl::Header => continue,
            rows::Ctl::Note => {
                let at = RECT { left: g.x0 + s(12), top: y + s(10), right: g.x0 + s(36), bottom: y + s(30) };
                frame.text(icons, &r.glyph.to_string(), at, center)
            }
            _ => {
                let at = RECT { left: g.x0 + s(16), top: y + hh / 2 - s(16), right: g.x0 + s(48), bottom: y + hh / 2 + s(16) };
                frame.text(icons, &r.glyph.to_string(), at, center)
            }
        }
        if r.ctl == rows::Ctl::Button {
            frame.text(label, &r.label, RECT { left: g.x_label, top: ly0, right: g.x_end, bottom: ly1 }, left);
        }
        if let Some((lx0, ly0, lx1, ly1)) = g.link(r, y) {
            frame.text(strong, &r.link, RECT { left: lx0 + s(10), top: ly0, right: lx1, bottom: ly1 }, left);
        }
    }
    frame.unclip();
    frame.flush();
    let link = frame.labels(g.key, s(1));
    frame.clear_mask();
    [main, dim, link]
}
