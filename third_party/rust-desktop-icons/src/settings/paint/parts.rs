use crate::{
    layered::{WHITE, chrome::Palette},
    render::{Canvas, flat, premul},
};

pub(super) const TINT: u8 = 41;
pub(super) const SOFT: u8 = 26;

pub(super) fn toggle(c: &mut Canvas, (x1, cy): (i32, i32), on: bool, s: &impl Fn(i32) -> i32, (ui, clip): (&Palette, (i32, i32))) {
    let track = (x1 - s(42), cy - s(12), x1, cy + s(12));
    c.rrect(track, s(12) as f32, flat(premul(if on { ui.accent } else { ui.track }, 255)), clip, false);
    let kx = if on { x1 - s(21) } else { x1 - s(39) };
    c.rrect((kx, cy - s(8), kx + s(18), cy + s(10)), s(9) as f32, flat(premul(0, 50)), clip, false);
    c.rrect((kx, cy - s(9), kx + s(18), cy + s(9)), s(9) as f32, flat(premul(WHITE, 255)), clip, false);
}

pub(super) fn swatch(c: &mut Canvas, (x1, cy): (i32, i32), col: Option<u32>, s: &impl Fn(i32) -> i32, (ui, clip): (&Palette, (i32, i32))) {
    c.rrect((x1 - s(34), cy - s(17), x1, cy + s(17)), s(17) as f32, flat(premul(ui.ink, 51)), clip, true);
    let dot = (x1 - s(31), cy - s(14), x1 - s(3), cy + s(14));
    match col {
        Some(col) => c.rrect(dot, s(14) as f32, flat(premul(col, 255)), clip, false),
        None => c.rrect(dot, s(14) as f32, flat(premul(ui.ink, 40)), clip, true),
    }
}

pub(super) fn chip(x_end: i32, text_w: i32, s: &impl Fn(i32) -> i32) -> (i32, i32) {
    (x_end - text_w - s(super::super::rows::CHIP_PAD), x_end)
}

pub(super) fn pill(c: &mut Canvas, r: (i32, i32, i32, i32), color: u32, alpha: u8, s: &impl Fn(i32) -> i32, clip: (i32, i32)) {
    c.rrect(r, ((r.3 - r.1) / 2).max(s(1)) as f32, flat(premul(color, alpha)), clip, false);
}

#[cfg(debug_assertions)]
pub(super) fn pages(list: &[(String, (i32, i32))]) {
    let lines: Vec<String> = list.iter().map(|(label, (y0, y1))| format!("{y0}\t{y1}\t{label}")).collect();
    let _ = std::fs::write(crate::store::root().join("settings.pages"), lines.join("\n"));
}

#[cfg(debug_assertions)]
pub(super) fn map(rows: &[super::super::rows::Row], scroll: i32) {
    use super::super::rows;
    let lines: Vec<String> = rows::layout(rows)
        .iter()
        .zip(rows)
        .map(|((y, hh), r)| {
            let (lx, ly) = rows::link(r).map_or((0, 0), |(x0, y0, x1, y1)| (rows::SIDE + (x0 + x1) / 2, (y0 + y1) / 2));
            format!("{y}\t{hh}\t{}\t{lx}\t{ly}\t{}", if r.act.is_some() { "r" } else { "-" }, r.label)
        })
        .collect();
    let _ = std::fs::write(crate::store::root().join("settings.rows"), lines.join("\n"));
    let _ = std::fs::write(crate::store::root().join("settings.scroll"), scroll.to_string());
}
