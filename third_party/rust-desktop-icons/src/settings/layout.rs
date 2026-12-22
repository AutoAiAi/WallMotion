use super::rows::{Ctl, Row};
use windows::Win32::UI::Input::KeyboardAndMouse::{VK_DOWN, VK_END, VK_HOME, VK_NEXT, VK_PRIOR, VK_UP};

pub const ITEM: i32 = 40;
pub const SIDE_TOP: i32 = 12;
const MIN_W: i32 = super::rows::SIDE + 400;
const TITLE: i32 = 50;
const HEADER: i32 = 38;
const GAP: i32 = 14;
const ROW: i32 = 52;
const NOTE: i32 = 40;
pub const NOTE_GAP: i32 = 12;
const DESCRIBED: i32 = 60;
const BOTTOM: i32 = 12;
const RESET_LINE: i32 = 30;
pub const PILL: i32 = 22;
pub const LINK_X: i32 = 78;
pub const CARD_X: i32 = 16;
pub const CARD_END: i32 = 22;

pub const TEXT_PAD: i32 = 116;
pub const CTL_W: i32 = 58;
pub const CHIP_PAD: i32 = 44;
pub const CHIP_TEXT: i32 = 240;

pub fn width(area: i32) -> i32 {
    super::rows::WIDTH.min(area - 24).max(MIN_W)
}

pub fn item(height: i32, n: usize) -> i32 {
    ITEM.min((height - super::rows::TOP - 2 * SIDE_TOP) / n.max(1) as i32).max(1)
}

pub fn text_w(r: &Row, width: i32) -> i32 {
    width - super::rows::SIDE - TEXT_PAD - r.ctl_w.max(if matches!(r.ctl, Ctl::Toggle(_) | Ctl::Swatch(_)) { CTL_W } else { 0 })
}

pub fn height(r: &Row) -> i32 {
    match r.ctl {
        Ctl::Title => TITLE,
        Ctl::Header if r.label.is_empty() => GAP,
        Ctl::Header => HEADER,
        Ctl::Note => NOTE.max(r.text_h + 22) + NOTE_GAP,
        _ if !r.desc.is_empty() || r.reset.is_some() => DESCRIBED.max(SECOND_LINE + r.text_h + r.reset.map_or(0, |_| RESET_LINE) + BOTTOM),
        _ => ROW,
    }
}

pub fn link(r: &Row) -> Option<(i32, i32, i32, i32)> {
    let y = SECOND_LINE + r.text_h + 6;
    r.reset.map(|_| (LINK_X, y, LINK_X + r.link_w + 20, y + PILL))
}

pub fn on_reset(r: &Row, (x, y): (i32, i32)) -> bool {
    link(r).is_some_and(|(x0, y0, x1, y1)| (x0..x1).contains(&x) && (y0..y1).contains(&y))
}

pub fn framed(r: &Row) -> bool {
    !matches!(r.ctl, Ctl::Title | Ctl::Header | Ctl::Note)
}

pub fn layout(rows: &[Row]) -> Vec<(i32, i32)> {
    rows.iter().scan(0, |y, r| Some((std::mem::replace(y, *y + height(r)), height(r)))).collect()
}

pub fn cards(rows: &[Row]) -> Vec<(usize, usize)> {
    let mut out = vec![];
    for (i, r) in rows.iter().enumerate() {
        match (!framed(r), out.last_mut()) {
            (true, _) => {}
            (false, Some((_, end))) if *end + 1 == i => *end = i,
            _ => out.push((i, i)),
        }
    }
    out
}

pub fn total(rows: &[Row]) -> i32 {
    rows.iter().map(height).sum()
}

pub const SECOND_LINE: i32 = 31;

pub fn hit(rows: &[Row], y: i32) -> Option<(usize, i32)> {
    let i = layout(rows).iter().position(|&(top, h)| (top..top + h).contains(&y)).filter(|&i| rows[i].act.is_some())?;
    Some((i, y - layout(rows)[i].0))
}

pub fn key_step(vk: u16, page: i32, line: i32) -> Option<i32> {
    let all = i32::MAX / 2;
    [(VK_HOME, all), (VK_END, -all), (VK_UP, line), (VK_DOWN, -line), (VK_PRIOR, page), (VK_NEXT, -page)]
        .into_iter()
        .find(|(k, _)| k.0 == vk)
        .map(|(_, step)| step)
}

pub fn entries(n: usize, height: i32, k: i32) -> Vec<(i32, i32)> {
    let s = |v: i32| v * k / 96;
    let (top, step) = (s(super::rows::TOP + SIDE_TOP), s(item(height * 96 / k, n)));
    (0..n as i32).map(|i| (top + i * step, top + (i + 1) * step)).collect()
}

pub fn sidebar_at(n: usize, height: i32, k: i32, y: i32) -> Option<usize> {
    entries(n, height, k).iter().position(|&(a, b)| (a..b).contains(&y))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::settings::rows::{Act, header, note, row, title};

    #[test]
    fn row_layout() {
        let rows = vec![header("A"), row("b", Ctl::Button, Act::Check, 'x'), row("c", Ctl::Toggle(true), Act::AutoSort, 'x'), note("n")];
        assert_eq!(layout(&rows), vec![(0, HEADER), (HEADER, ROW), (HEADER + ROW, ROW), (HEADER + 2 * ROW, NOTE + NOTE_GAP)]);
        assert_eq!(total(&rows), HEADER + 2 * ROW + NOTE + NOTE_GAP);
        assert_eq!(hit(&rows, 5).map(|h| h.0), None);
        assert_eq!(hit(&rows, HEADER + 1).map(|h| h.0), Some(1));
        assert_eq!(hit(&rows, HEADER + ROW + ROW - 1).map(|h| h.0), Some(2));
        assert_eq!(hit(&rows, HEADER + 2 * ROW + 1).map(|h| h.0), None);
        assert_eq!(hit(&rows, total(&rows)).map(|h| h.0), None);
        assert_eq!((height(&title("T")), height(&header(""))), (TITLE, GAP), "a page title, and an empty header is a small gap");
    }

    #[test]
    fn rows_fit_their_text_and_reset_is_a_link_under_it() {
        let rows = vec![header("A"), row("b", Ctl::Value("v".into()), Act::Check, 'x').about("why")];
        assert_eq!(hit(&rows, HEADER + 5), Some((1, 5)));
        assert_eq!(layout(&rows)[1].1, DESCRIBED);
        let long = Row { text_h: 45, ..rows[1].clone() };
        assert_eq!(height(&long), SECOND_LINE + 45 + BOTTOM, "a third line of text makes the row taller");
        let reset = Row { reset: Some(Act::Check), text_h: 17, link_w: 150, ..rows[1].clone() };
        assert_eq!(height(&reset), SECOND_LINE + 17 + RESET_LINE + BOTTOM, "the reset link gets its own line under the text");
        let bare = Row { reset: Some(Act::Check), link_w: 150, ..row("k", Ctl::Value("v".into()), Act::Check, 'x') };
        assert!(
            height(&bare) > ROW && link(&bare).is_some_and(|l| l.1 >= SECOND_LINE),
            "a row without text still shows the link below its label"
        );
        let (x0, y0, x1, y1) = link(&reset).unwrap();
        assert!(y0 >= SECOND_LINE + 17 && y1 + 4 <= height(&reset) && x1 == LINK_X + 150 + 20 && y1 - y0 == PILL);
        assert!(on_reset(&reset, (x0, y0)) && on_reset(&reset, (x1 - 1, y1 - 1)));
        assert!(!on_reset(&reset, (x1, y0)) && !on_reset(&reset, (x0, y0 - 1)) && !on_reset(&reset, (x0 - 1, y0)), "only the link resets");
        assert!(link(&rows[1]).is_none() && !on_reset(&rows[1], (x0, y0)), "a row without its own value has no reset link");
        let n = note("n");
        assert_eq!(
            (height(&n), height(&Row { text_h: 40, ..n })),
            (NOTE + NOTE_GAP, 62 + NOTE_GAP),
            "a note is as tall as its text, then a gap"
        );
    }

    #[test]
    fn card_groups() {
        let r = |c| row("r", c, Act::Check, 'x');
        let rows = vec![title("P"), note("n"), header("A"), r(Ctl::Button), r(Ctl::Button), header("B"), r(Ctl::Toggle(false))];
        assert_eq!(cards(&rows), vec![(3, 4), (6, 6)], "titles, notes and headers sit outside the cards");
    }

    #[test]
    fn keys_scroll_like_the_wheel() {
        let step = |k: windows::Win32::UI::Input::KeyboardAndMouse::VIRTUAL_KEY| key_step(k.0, 500, 60);
        assert_eq!((step(VK_UP), step(VK_DOWN), step(VK_PRIOR), step(VK_NEXT)), (Some(60), Some(-60), Some(500), Some(-500)));
        assert!(step(VK_HOME).unwrap() > 1_000_000 && step(VK_END).unwrap() < -1_000_000);
        assert_eq!(key_step(b'A' as u16, 500, 60), None);
        assert_eq!((0 - step(VK_HOME).unwrap()).clamp(0, 300) + (0 - step(VK_END).unwrap()).clamp(0, 300), 300);
    }

    #[test]
    fn sidebar_pages() {
        let n = crate::settings::pages::PAGES.len();
        let top = crate::settings::rows::TOP + SIDE_TOP;
        let at = |y| sidebar_at(n, 600, 96, top + y);
        assert_eq!((at(-1), at(0), at(ITEM * 2 + 3), at(ITEM * n as i32)), (None, Some(0), Some(2), None));
        for k in [96, 120, 144, 168, 192] {
            for height in [438, 506, 569, 600] {
                let px = height * k / 96;
                for (i, &(a, b)) in entries(13, px, k).iter().enumerate() {
                    let hit = (sidebar_at(13, px, k, a), sidebar_at(13, px, k, b - 1));
                    assert_eq!(hit, (Some(i), Some(i)), "scale {k}, height {height}: a click anywhere on an entry opens that entry");
                }
            }
        }
    }

    #[test]
    fn the_sidebar_and_the_rows_fit_small_screens() {
        use crate::settings::rows::{HEIGHT, TOP, WIDTH};
        assert_eq!(item(HEIGHT, 13), ITEM, "the usual window keeps 40 px entries");
        for height in [300, 438, 506, 569] {
            let it = item(height, 13);
            assert!(TOP + 2 * SIDE_TOP + 13 * it <= height && it >= 1, "{height}: every entry is inside the window");
        }
        assert_eq!((width(1920), width(853), width(400)), (WIDTH, 829, MIN_W));
        let r = crate::settings::rows::row("r", Ctl::Toggle(true), crate::settings::rows::Act::Check, 'x');
        assert_eq!(text_w(&r, WIDTH) - text_w(&r, 829), WIDTH - 829, "descriptions are measured at the window's width");
        let value =
            Row { ctl_w: 150, ..crate::settings::rows::row("v", Ctl::Value("Large".into()), crate::settings::rows::Act::Check, 'x') };
        assert_eq!(text_w(&r, WIDTH) - text_w(&value, WIDTH), 150 - CTL_W, "a description stops before the selector beside it");
    }
}
