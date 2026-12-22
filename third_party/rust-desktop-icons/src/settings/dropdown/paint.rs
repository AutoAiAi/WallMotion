use super::{DROP, PAD, ROW};
use crate::{
    layered::{chrome, glyph, popup},
    render::{flat, premul},
    win::scale,
};
use windows::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::{DT_CENTER, DT_END_ELLIPSIS, DT_LEFT, DT_SINGLELINE, DT_VCENTER, FW_NORMAL, FW_SEMIBOLD},
};

pub(super) fn render(win: HWND) {
    let s = |v| scale(win, v);
    popup::paint(win, "dropdown", |frame, a| {
        let (plain, strong, icons) = (a.font(s(13), FW_NORMAL.0), a.font(s(13), FW_SEMIBOLD.0), a.icon_font(s(12)));
        DROP.with_borrow(|d| {
            let d = d.as_ref()?;
            let (w, ht, ui, rh) = (frame.w, frame.h, chrome::palette(), s(ROW));
            let all = (0, ht);
            let bar = crate::domain::scroll::thumb(ht - 2 * s(PAD), d.list.len as i32 * rh, d.list.top as i32 * rh, s(24));
            let right = w - s(PAD) - if bar.is_some() { s(8) } else { 0 };
            let shown: Vec<(usize, i32)> =
                (0..d.list.shown()).filter_map(|row| Some((d.list.at(row)?, s(PAD) + row as i32 * rh))).collect();
            let mut c = frame.canvas();
            c.rrect((0, 0, w, ht), s(10) as f32, flat(premul(ui.card, 255)), all, false);
            c.rrect((0, 0, w, ht), s(10) as f32, flat(premul(ui.ink, 30)), all, true);
            for &(i, y) in &shown {
                let r = (s(PAD), y + s(1), right, y + rh - s(1));
                if d.items[i].1 {
                    c.rrect(r, s(7) as f32, flat(premul(ui.tint, if i == d.list.hot { 64 } else { 41 })), all, false);
                } else if i == d.list.hot {
                    c.rrect(r, s(7) as f32, flat(premul(ui.ink, 16)), all, false);
                }
            }
            if let Some((top, len)) = bar {
                let x = w - s(PAD) - s(5);
                c.rrect((x, s(PAD) + top, x + s(3), s(PAD) + top + len), s(2) as f32, flat(premul(ui.ink, 70)), all, false);
            }
            let line = |y: i32, l: i32, r: i32| RECT { left: l, top: y, right: r, bottom: y + rh };
            let left = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS;
            for &(i, y) in shown.iter().filter(|(i, _)| !d.items[*i].1) {
                frame.text(plain, &d.items[i].0, line(y, s(PAD) + s(12), right - s(8)), left);
            }
            frame.flush();
            frame.text_layers(ui.text, ui.shade, s(1), all);
            frame.clear_mask();
            for &(i, y) in shown.iter().filter(|(i, _)| d.items[*i].1) {
                frame.text(strong, &d.items[i].0, line(y, s(PAD) + s(12), right - s(30)), left);
                frame.text(icons, &glyph::CHECK.to_string(), line(y, right - s(28), right - s(8)), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            frame.flush();
            frame.text_layers(ui.link, ui.shade, s(1), all);
            Some(())
        })
    });
}
