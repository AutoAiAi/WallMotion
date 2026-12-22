use super::super::{bar_font, cell, columns, detail, header, label_font, layout, metrics, note, title_font, wallpaper::Glass};
use super::{Sizes, marks};
use crate::{
    app::with,
    domain::{self, color, columns::Mode, grid},
    layered::{Dib, Frame},
    render::{Radii, blit_fit, fade, flat, frost, opaque_if_flat, premul, tint},
    shell,
    win::*,
};
use windows::Win32::{
    Foundation::*,
    Graphics::Gdi::{DT_CENTER, DT_END_ELLIPSIS, DT_SINGLELINE, DT_VCENTER, FW_NORMAL},
};

type Shape = ((i32, i32, i32, i32, i32, isize), (i32, i32, i32, i32));

fn labels_key(cells: &[(usize, i32, i32)], v: &crate::app::View, frame: Shape, extra: impl std::hash::Hash) -> u64 {
    use std::hash::{Hash, Hasher};
    let mut k = std::hash::DefaultHasher::new();
    (frame, extra).hash(&mut k);
    for &(i, x, y) in cells {
        (x, y, &v.items[i].name, &v.items[i].info).hash(&mut k);
    }
    k.finish()
}

pub(super) fn compose(h: HWND, f: &domain::Fence, ((w, ht), opened): Sizes, open: bool, frost: Option<&Glass>) -> Option<(Frame, u8)> {
    let s = |v| scale(h, v);
    let (cell, icon) = metrics(h);
    let Some((mut frame, mut icons)) = Frame::new(w, ht).zip(Dib::new(w, ht)) else {
        static TOLD: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
        if !TOLD.swap(true, std::sync::atomic::Ordering::Relaxed) {
            crate::report::log(&format!("cannot allocate a {w}x{ht} fence frame (out of GDI memory?)"));
        }
        return None;
    };
    let g = layout::geo(h, (w, ht));
    let opened = layout::geo(h, opened);
    let (bx0, by0, bx1, by1) = g.body();
    let gw = g.grid_w();
    let shape = super::super::shape(h, gw);
    let spans = if shape.mode == Mode::Details { super::super::modes::spans(h, gw) } else { vec![] };
    let (rows, head, sort) = (g.rows(), g.head_rect(), (f.active().sort, f.active().desc));
    let (rx0, ry0, rx1, ry1) = rows;
    let alpha = with(|a| {
        let pre = detail::Prefix { modified: a.t(crate::i18n::T::SortDate).into(), size: a.t(crate::i18n::T::SortSize).into() };
        let titles = spans.iter().map(|sp| a.t(crate::i18n::column(sp.0)).to_string()).collect();
        let header = columns::Header { spans: &spans, sort, titles };
        let (ft, fi, glyphs, empty) = (title_font(a, h), label_font(a, h), a.icon_font(s(13)), a.t(crate::i18n::T::FilterHint));
        let fq = bar_font(a, h, FW_NORMAL.0);
        let (unavailable, hint) = (a.t(crate::i18n::T::FolderUnavailable).to_owned(), a.t(crate::i18n::T::NoteHint).to_owned());
        let (peeking, lang) = (crate::visibility::peeking(), a.lang());
        let mask =
            a.view(h).map(|v| v.inside).map(|inside| a.cfg.privacy.mask(inside, crate::visibility::privacy::desktop_active(), peeking));
        let mask = mask.unwrap_or_default();
        let flow = layout::flow(a, h, gw, shape)?;
        let tail = (layout::tail(a, h, gw, (cell, icon)), layout::margin(a, h));
        let tools = a.view(h).is_some_and(|v| v.note.is_some()).then(|| note::ToolFonts::new(a, h));
        let rolled = !open && a.view(h)?.unroll == 0.;
        let note = (!rolled).then(|| note::body(a, h, rows)).flatten();
        let v = a.view(h)?;
        let view_h = if !open && v.unroll < 1. { opened.view_h() } else { g.view_h() };
        let max = match &note {
            _ if rolled => 0,
            Some(b) => domain::note::max_scroll(b.layout.height + 2 * s(note::PAD), view_h),
            None => grid::max_scroll(v.items.len(), shape.span(gw), view_h, cell, tail),
        };
        v.scroll = v.scroll.clamp(0, max);
        if !rolled {
            v.max_scroll = max;
        }
        let now = crate::win::now_ms();
        let cells: Vec<(usize, i32, i32)> = (0..if rolled { 0 } else { v.items.len() })
            .map(|i| (i, super::super::slide::at(v, i, flow.origin(i), now)))
            .map(|(i, (x, y))| (i, g.cell((x, y - v.scroll), (shape.w, shape.h))))
            .map(|(i, (x, y))| (i, x, y))
            .filter(|&(_, x, y)| y + shape.h > ry0 && y < ry1 && x + shape.w > rx0 && x < rx1)
            .collect();
        frame.clip(rows);
        let named = f.look.labels || !shape.icons();
        let blank = note.as_ref().is_some_and(|b| b.doc.is_empty() && !b.editing);
        let gone = (v.missing && v.items.is_empty() && !rolled).then(|| unavailable.encode_utf16().collect::<Vec<u16>>());
        let gone = gone.or_else(|| blank.then(|| hint.encode_utf16().collect()));
        let extra = (mask.names, shape.mode, &spans, sort, (&gone, lang), rows, note.as_ref().map(|b| (&b.doc, v.scroll)));
        let key = (named && (!mask.names || g.head > 0) || gone.is_some() || note.is_some())
            .then(|| labels_key(&cells, v, ((w, ht, cell, icon, s(100), fi.0 as isize), (bx0, by0, bx1, by1)), extra));
        let cached = key.and_then(|k| v.labels.take().filter(|l| l.key == k));
        let mut dims = vec![];
        for &(i, x, y) in cells.iter().filter(|_| key.is_some() && cached.is_none() && !mask.names) {
            frame.text_w(fi, &mut v.items[i].name, &mut cell::label_at((x, y), shape, icon, s), shape.flags());
            for (mut t, mut r, flags) in detail::lines(&v.items[i], (x, y), shape, icon, (&spans, &pre), s) {
                frame.text_w(fi, &mut t, &mut r, flags);
                dims.push((r.left.max(rx0), r.top.max(ry0), r.right.min(rx1), r.bottom.min(ry1)));
            }
        }
        if let Some(mut t) = gone.filter(|_| key.is_some() && cached.is_none()) {
            frame.text_w(
                fi,
                &mut t,
                &mut RECT { left: rx0, top: ry0, right: rx1, bottom: ry1 },
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS,
            );
            if blank {
                dims.push((rx0, ry0, rx1, ry1));
            }
        }
        if let Some(b) = note.as_ref().filter(|_| key.is_some() && cached.is_none() && !mask.names) {
            note::text(&frame, b, v.scroll, None, &s);
            dims.extend(note::done(b, v.scroll));
        }
        if g.head > 0 && note.is_none() && key.is_some() && cached.is_none() {
            frame.unclip();
            columns::text(&frame, (fi, glyphs), head, &header, s);
            frame.clip(rows);
        }
        frame.target(&icons);
        let thumb = |i: usize| v.items[i].thumb.as_ref().filter(|_| f.look.thumbs);
        let solid: Vec<(usize, i32, i32)> = cells.iter().copied().filter(|c| v.items[c.0].icon >= 0).collect();
        for &(i, x, y) in solid.iter().filter(|c| !mask.icons && thumb(c.0).is_none()) {
            shell::draw_icon(frame.dc(), v.items[i].icon, cell::icon_at((x, y), shape, icon, s), icon);
        }
        frame.target(&frame.mask);
        if cached.is_some() || key.is_none() {
            frame.sync()
        } else {
            frame.flush()
        }
        dims.iter().for_each(|r| frame.dim(*r, 150));
        for &(i, x, y) in solid.iter().filter(|_| !mask.icons) {
            let (ix, iy) = cell::icon_at((x, y), shape, icon, s);
            match thumb(i) {
                Some(t) => blit_fit(icons.px(), w, &t.px, (t.w, t.h), (ix, iy), icon),
                None => opaque_if_flat(icons.px(), w, (ix, iy, ix + icon, iy + icon)),
            }
        }
        if let Some(c) = f.look.tint {
            tint(icons.px(), c);
        }
        let under = f.look.color;
        let (body, (fg, shade), ink) = (f.look.alpha, color::text_on(under), color::ink(under));
        let bar = if g.over { g.bar > 0 } else { !(f.look.bar_hover && !f.rolled && !v.inside) };
        let (full, rad, all) = (if bar { (0, 0, w, ht) } else { (bx0, by0, bx1, by1) }, s(f.look.radius()) as f32, (0, ht));
        let round = Radii::px(f.look.radii(), s);
        let tone = |k, a: u8| premul(color::shade(f.look.color, k), a);
        let mut c = frame.canvas();
        if f.look.glass {
            match frost {
                Some((fr, (ox, oy))) => {
                    let k = frost::veil(body);
                    c.rrect_with(full, round, all, false, |x, y| fade(fr.at(x + ox, y + oy), k))
                }
                None => c.rrect(full, round, (tone(16, body), tone(0, (body as u32 * 3 / 5) as u8)), all, false),
            }
            if ink != 0 {
                c.rrect(full, round, flat(premul(0xFF_FFFF, 14)), all, false);
            }
        } else {
            c.rrect(full, round, (tone(10, body), tone(-14, body.saturating_add(20))), all, false);
        }
        if g.head > 0 && !rolled && note.is_none() {
            columns::shapes(&mut c, head, &spans, ink, s);
        }
        let glass = f.look.glass.then_some(ink == 0);
        let k = marks::Ctx { shape, icon, ink, rad, glass, rows: (ry0, ry1), s: &s };
        marks::highlights(&mut c, &cells, v, (fi, f.look.labels), &k);
        marks::masks(&mut c, &solid, mask, named, &k);
        marks::gaps(&mut c, &cells, v, &k);
        marks::band(&mut c, &g, v, &k);
        if let Some(b) = &note {
            note::under(&mut c, b, v.scroll, v.note.as_ref(), (ink, f.look.glass), (ry0, ry1));
        }
        c.layer(icons.px(), (0, 0), None, (ry0, ry1));
        let shown = if g.side.scrolls_up(false) && note.is_some() { max - v.scroll } else { v.scroll };
        marks::scrollbar(&mut c, &g, (shown, max, gw), &k);
        let labels = cached.or_else(|| key.map(|k| frame.labels(k, s(2))));
        let (lfg, lshade) = match f.look.glass {
            true => color::glass_text(under),
            false => (fg, (shade, 190)),
        };
        let lfg = f.look.label_color.unwrap_or(lfg);
        if let Some(l) = &labels {
            frame.layers_with(l, lfg, lshade, all);
        }
        if let Some(b) = note.as_ref().filter(|_| !mask.names) {
            super::notes(&mut frame, b, v, (lfg, lshade, ink), (head, (ry0, ry1)), tools.as_ref(), &s);
        }
        v.labels = labels.filter(|_| v.inside || v.filter.is_some() || v.note.is_some());
        let field = super::super::filter::field(h, v, empty);
        let hint = v
            .hover
            .filter(|_| !named && !mask.names)
            .and_then(|i| v.items.get(i))
            .map(|it| String::from_utf16_lossy(&it.name))
            .filter(|n| !n.is_empty());
        let hint =
            hint.or_else(|| v.browse.last().map(|p| format!("←  {}", if mask.names { "•••".into() } else { crate::store::name(p) })));
        if bar
            && g.over
            && let Some((fr, (ox, oy))) = frost
        {
            frame.canvas().rrect_with(g.bar_rect(), round, all, false, |x, y| fr.at(x + ox, y + oy));
        }
        if bar {
            let loupe = (v.inside && !rolled && f.active().portal.is_some()).then_some(!v.browse.is_empty());
            let hidden = mask.titles.then(|| {
                let mut m = f.clone();
                m.tabs.iter_mut().for_each(|t| t.title = "•••".into());
                m
            });
            let (hf, hint) = (hidden.as_ref().unwrap_or(f), hint.filter(|_| !mask.titles));
            let tabs = (!rolled).then_some(f.tab);
            header::paint(&mut frame, &g, (ft, fq, glyphs, loupe), (hf, hint.as_deref()), tabs, field.as_ref(), s);
        }
        let mut c = frame.canvas();
        if f.look.glass {
            let light = ink == 0;
            if light {
                c.rrect(full, round, flat(premul(0, 14)), all, true);
            }
            let top = (full.0 + round.0[0] as i32, full.1 + 1, full.2 - round.0[1] as i32, full.1 + 2);
            c.rrect(top, 0., flat(premul(0xFF_FFFF, if light { 150 } else { 18 })), all, false);
        } else {
            c.rrect(full, round, flat(premul(ink, 48)), all, true);
        }
        #[cfg(debug_assertions)]
        if !open {
            frame.dump(&f.id.to_string());
        }
        Some(domain::anim::opacity(v.glow))
    });
    alpha.flatten().map(|a| (frame, a))
}
