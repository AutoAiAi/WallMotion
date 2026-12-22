use super::{Kind, OPEN, layout};
use crate::{
    layered::{chrome, glyph, logo, popup},
    render::{blend, flat, premul},
    win::scale,
};
use windows::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::{DT_CENTER, DT_LEFT, DT_RIGHT, DT_RTLREADING, DT_SINGLELINE, DT_VCENTER, DT_WORDBREAK, FW_NORMAL, FW_SEMIBOLD},
};

pub(super) fn render(h: HWND) {
    let s = |v| scale(h, v);
    let close = popup::close_rect(h);
    popup::paint(h, "message", |frame, a| {
        let (title, body, bold, icons) =
            (a.font(s(14), FW_SEMIBOLD.0), a.font(s(13), FW_NORMAL.0), a.font(s(13), FW_SEMIBOLD.0), a.icon_font(s(16)));
        OPEN.with_borrow(|o| {
            let m = o.iter().find(|m| m.hwnd == h)?;
            let (w, ht, ui) = (frame.w, frame.h, chrome::palette());
            let all = (0, ht);
            let (head, mark) = (s(layout::HEAD), s(24));
            let center = DT_CENTER | DT_VCENTER | DT_SINGLELINE;
            let rect = |(l, t, r, b): (i32, i32, i32, i32)| RECT { left: l, top: t, right: r, bottom: b };
            let name = m.title.as_deref().unwrap_or("Rust Desktop Icons");
            frame.text(title, name, rect((s(54), 0, close.left - s(8), head)), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            super::form::texts(frame, a, m, &s);
            let text = rect((s(layout::TEXT_X), head + s(6), w - s(layout::PAD), head + s(6) + m.shown));
            frame.text(body, &m.text, text, DT_WORDBREAK | if m.rtl { DT_RIGHT | DT_RTLREADING } else { DT_LEFT });
            for (l, r) in m.labels.iter().zip(&m.buttons).skip(1) {
                frame.text(bold, l, rect(*r), center);
            }
            frame.flush();
            chrome::background(frame, (layout::HEAD, Some(m.close_hot)), s);
            let mut c = frame.canvas();
            if let Some(px) = logo::pixels(mark) {
                blend(&mut c.px[..], c.w, &px, mark, (s(20), (head - mark) / 2));
            }
            let pastille = (s(layout::PAD), head + s(4), s(layout::PAD) + s(32), head + s(36));
            c.rrect(pastille, s(9) as f32, flat(premul(ui.tint, 41)), all, false);
            for (i, r) in m.buttons.iter().enumerate() {
                let hot = m.hover == Some(i);
                let fill = if i == 0 { premul(ui.accent, if hot { 255 } else { 230 }) } else { premul(ui.ink, if hot { 30 } else { 18 }) };
                c.rrect(*r, ((r.3 - r.1) / 2) as f32, flat(fill), all, false);
            }
            super::form::shapes(&mut c, m, &s, all);
            frame.text_layers(ui.text, ui.shade, s(1), all);
            frame.clear_mask();
            if let (Some(l), Some(r)) = (m.labels.first(), m.buttons.first()) {
                frame.text(bold, l, rect(*r), center);
            }
            frame.flush();
            frame.text_layers(ui.on_accent, ui.shade, s(1), all);
            frame.clear_mask();
            frame.text(icons, &glyph::CLOSE.to_string(), close, center);
            super::form::dims(frame, a, m, &s, w);
            frame.flush();
            frame.text_layers(ui.dim, ui.shade, s(1), all);
            frame.clear_mask();
            let g = match m.kind {
                Kind::Info => glyph::INFO,
                Kind::Warning => glyph::WARN,
                Kind::Question => glyph::HELP,
                Kind::Edit(g) => g,
            };
            frame.text(icons, &g.to_string(), rect(pastille), center);
            frame.flush();
            frame.text_layers(ui.link, ui.shade, s(1), all);
            chrome::outline(frame, s);
            Some(())
        })
    });
}
