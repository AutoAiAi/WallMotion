use windows::Win32::Foundation::RECT;

pub(super) fn root((x, y): (i32, i32), (w, h): (i32, i32), area: RECT, rtl: bool) -> (i32, i32) {
    let x = if rtl || x + w > area.right { x - w } else { x };
    let y = if y + h > area.bottom { y - h } else { y };
    (x.min(area.right - w).max(area.left), y.min(area.bottom - h).max(area.top))
}

pub(super) fn beside(parent: RECT, top: i32, (w, h): (i32, i32), area: RECT, (overlap, rtl): (i32, bool)) -> (i32, i32) {
    let (right, left) = (parent.right - overlap, parent.left + overlap - w);
    let x = match rtl {
        false if right + w <= area.right => right,
        false => left,
        true if left >= area.left => left,
        true => right,
    };
    (x.min(area.right - w).max(area.left), top.min(area.bottom - h).max(area.top))
}

pub(super) fn fit(full: i32, area: RECT) -> i32 {
    full.min(area.bottom - area.top).max(0)
}

pub(super) fn reveal(scroll: i32, (a, b): (i32, i32), view: i32, full: i32) -> i32 {
    let s = if a < scroll {
        a
    } else if b > scroll + view {
        b - view
    } else {
        scroll
    };
    s.clamp(0, (full - view).max(0))
}

pub(super) fn seen((a, b): (i32, i32), scroll: i32, view: i32) -> bool {
    a >= scroll && b <= scroll + view
}

pub(super) fn wheel(scroll: i32, delta: i32, row: i32, (view, full): (i32, i32)) -> i32 {
    (scroll - delta * 3 * row / 120).clamp(0, (full - view).max(0))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn menus_open_at_the_cursor_and_submenus_beside_their_entry() {
        let area = RECT { left: 0, top: 0, right: 1000, bottom: 800 };
        assert_eq!(root((100, 100), (220, 300), area, false), (100, 100), "the top left corner at the cursor");
        assert_eq!(root((900, 700), (220, 300), area, false), (680, 400), "flipped left and up near the screen edge");
        assert_eq!(root((500, 100), (220, 300), area, true), (280, 100), "right to left opens to the left");
        let parent = RECT { left: 100, top: 100, right: 320, bottom: 400 };
        assert_eq!(beside(parent, 160, (200, 150), area, (4, false)), (316, 160), "a submenu opens on the right of its entry");
        let edge = RECT { left: 700, right: 920, ..parent };
        assert_eq!(beside(edge, 160, (200, 150), area, (4, false)), (504, 160), "or on its left when the screen ends");
        assert_eq!(beside(parent, 760, (200, 150), area, (4, false)).1, 650, "and moves up to stay on screen");
        let mid = RECT { left: 500, right: 720, ..parent };
        assert_eq!(beside(mid, 160, (200, 150), area, (4, true)), (304, 160), "right to left opens submenus on the left");
        assert_eq!(beside(parent, 160, (200, 150), area, (4, true)), (316, 160), "or on the right when the screen ends");
    }

    #[test]
    fn a_menu_taller_than_the_screen_scrolls() {
        let area = RECT { left: 0, top: 40, right: 1000, bottom: 800 };
        assert_eq!((fit(300, area), fit(2000, area)), (300, 760), "a long menu is as tall as the screen");
        assert_eq!(reveal(0, (900, 926), 760, 2000), 166, "the selected entry scrolls into view");
        assert_eq!(reveal(500, (100, 126), 760, 2000), 100);
        assert_eq!(reveal(100, (300, 326), 760, 2000), 100, "a visible entry does not scroll");
        assert_eq!((wheel(0, -120, 26, (760, 2000)), wheel(0, 120, 26, (760, 2000))), (78, 0), "the wheel scrolls three rows");
        assert_eq!(wheel(1200, -120, 26, (760, 2000)), 1240, "never past the last entry");
        assert_eq!(wheel(0, -120, 26, (300, 300)), 0, "a short menu does not scroll");
        assert!(
            seen((100, 126), 100, 300) && !seen((90, 116), 100, 300) && !seen((390, 416), 100, 300),
            "an entry scrolled away is no longer lit"
        );
    }
}
