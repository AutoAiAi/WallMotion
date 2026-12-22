use super::{BAR, Kind, PAD, PICK, row_h, thumb};
use crate::{
    app::res_font,
    layered::{chrome, has_glyphs, popup},
    render::{flat, premul},
    win::scale,
};
use windows::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::{DT_END_ELLIPSIS, DT_LEFT, DT_SINGLELINE, DT_VCENTER, DeleteObject, FW_NORMAL},
};

pub(super) fn render(win: HWND) {
    let s = |v| scale(win, v);
    popup::paint(win, "pick", |frame, a| {
        let plain = a.font(s(14), FW_NORMAL.0);
        PICK.with(|p| {
            let p = p.try_borrow().ok()?;
            let p = p.as_ref()?;
            let (w, ht, ui, rh) = (frame.w, frame.h, chrome::palette(), s(row_h(p.kind)));
            let bar = thumb(p);
            let right = w - s(PAD) - if bar.is_some() { s(BAR) } else { 0 };
            let mut c = frame.canvas();
            c.rrect((0, 0, w, ht), s(10) as f32, flat(premul(ui.card, 255)), (0, ht), false);
            c.rrect((0, 0, w, ht), s(10) as f32, flat(premul(ui.ink, 30)), (0, ht), true);
            for row in 0..p.list.shown() {
                let Some(i) = p.list.at(row) else { continue };
                let y = s(PAD) + row as i32 * rh;
                if i == p.list.hot {
                    c.rrect((s(PAD), y, right, y + rh), s(5) as f32, flat(premul(ui.tint, 41)), (0, ht), false);
                }
                if Some(i) == p.current {
                    c.rrect((s(PAD) + s(2), y + rh / 4, s(PAD) + s(5), y + rh - rh / 4), 1.5, flat(premul(ui.accent, 255)), (0, ht), false);
                }
                if p.split > 0 && i == p.split && row > 0 {
                    c.rrect((s(PAD + 6), y, right - s(6), y + 1), 0., flat(premul(ui.ink, 40)), (0, ht), false);
                }
            }
            if let Some((top, len)) = bar {
                let x = w - s(PAD) - s(BAR) / 2 - s(2);
                c.rrect((x, s(PAD) + top, x + s(4), s(PAD) + top + len), s(2) as f32, flat(premul(ui.ink, 90)), (0, ht), false);
            }
            for row in 0..p.list.shown() {
                let Some(i) = p.list.at(row) else { continue };
                let (name, y) = (&p.items[i], s(PAD) + row as i32 * rh);
                let wide: Vec<u16> = name.encode_utf16().collect();
                let own = (p.kind == Kind::Font && !p.symbol[i]).then(|| res_font(name, s(16), FW_NORMAL.0, 0));
                let font = own.filter(|f| has_glyphs(*f, &wide)).unwrap_or(plain);
                let area = RECT { left: s(PAD) + s(12), top: y, right: right - s(4), bottom: y + rh };
                frame.text(font, name, area, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                if let Some(f) = own {
                    let _ = unsafe { DeleteObject(f.into()) };
                }
            }
            frame.flush();
            frame.text_layers(ui.text, ui.shade, s(1), (0, ht));
            Some(())
        })
    });
}
