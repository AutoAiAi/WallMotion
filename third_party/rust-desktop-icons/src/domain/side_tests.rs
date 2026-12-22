use super::*;

fn geo(side: Side) -> Geo {
    Geo { side, size: (300, 200), bar: 30, gap: 4, head: 0, over: false }
}

#[test]
fn a_header_sits_between_the_bar_and_the_rows() {
    let g = |side| Geo { head: 20, ..geo(side) };
    assert_eq!((g(Side::Top).head_rect(), g(Side::Top).rows(), g(Side::Top).view_h()), ((0, 34, 300, 54), (0, 54, 300, 200), 146));
    assert_eq!((g(Side::Bottom).head_rect(), g(Side::Bottom).rows()), ((0, 146, 300, 166), (0, 0, 300, 146)));
    assert_eq!((g(Side::Left).head_rect(), g(Side::Left).rows(), g(Side::Left).view_h()), ((34, 0, 300, 20), (30, 20, 300, 200), 180));
    assert_eq!((g(Side::Right).head_rect(), g(Side::Right).rows()), ((0, 0, 266, 20), (0, 20, 270, 200)));
    assert_eq!((geo(Side::Top).rows(), geo(Side::Top).head_rect()), (geo(Side::Top).body(), (0, 34, 300, 34)));
    for side in [Side::Top, Side::Bottom, Side::Left, Side::Right] {
        assert_eq!(g(side).to_content(g(side).to_window((7, 9))), (7, 9));
        assert_eq!(g(side).to_content(g(side).to_window((7, -5))).1, -5);
    }
}

#[test]
fn bar_and_body_split_the_window() {
    assert_eq!((geo(Side::Top).bar_rect(), geo(Side::Top).body()), ((0, 0, 300, 30), (0, 30, 300, 200)));
    assert_eq!((geo(Side::Bottom).bar_rect(), geo(Side::Bottom).body()), ((0, 170, 300, 200), (0, 0, 300, 170)));
    assert_eq!((geo(Side::Left).bar_rect(), geo(Side::Left).body()), ((0, 0, 30, 200), (30, 0, 300, 200)));
    assert_eq!((geo(Side::Right).bar_rect(), geo(Side::Right).body()), ((270, 0, 300, 200), (0, 0, 270, 200)));
    assert_eq!((geo(Side::Left).length(), geo(Side::Left).grid_w(), geo(Side::Left).view_h()), (200, 266, 200));
    assert_eq!((geo(Side::Top).length(), geo(Side::Top).grid_w(), geo(Side::Top).view_h()), (300, 300, 166));
}

#[test]
fn content_round_trips_and_hugs_the_bar() {
    for side in [Side::Top, Side::Bottom, Side::Left, Side::Right] {
        let g = geo(side);
        for p in [(0, 0), (17, 42), (120, 90)] {
            assert_eq!(g.to_content(g.to_window(p)), p, "{side:?}");
        }
    }
    assert_eq!(geo(Side::Bottom).cell((0, 0), (50, 50)), (0, 116));
    assert_eq!(geo(Side::Right).cell((0, 0), (50, 50)), (216, 0));
    assert_eq!(geo(Side::Left).cell((50, 50), (50, 50)), (84, 50));
    assert_eq!(geo(Side::Top).rect((0, 0, 10, 10)), (0, 34, 10, 44));
}

#[test]
fn an_overlaid_bar_takes_no_room() {
    for side in [Side::Top, Side::Bottom, Side::Left, Side::Right] {
        let (g, hidden) = (Geo { over: true, ..geo(side) }, Geo { over: true, bar: 0, ..geo(side) });
        assert_eq!((g.body(), hidden.body()), ((0, 0, 300, 200), (0, 0, 300, 200)), "{side:?}");
        let (x0, y0, ..) = g.bar_rect();
        assert_eq!(
            (g.bar_rect(), g.along_bar((x0 + 5, y0 + 5)).is_some(), hidden.along_bar((x0 + 5, y0 + 5))),
            (geo(side).bar_rect(), true, None)
        );
    }
    assert_eq!(Geo { over: true, ..geo(Side::Top) }.rect((0, 0, 10, 10)), (0, 4, 10, 14));
}

#[test]
fn tabs_follow_the_bar() {
    assert_eq!(geo(Side::Top).along_bar((120, 10)), Some(120));
    assert_eq!(geo(Side::Top).along_bar((120, 40)), None);
    assert_eq!(geo(Side::Bottom).along_bar((5, 185)), Some(5));
    assert_eq!(geo(Side::Left).along_bar((10, 150)), Some(150));
    assert_eq!(geo(Side::Right).along_bar((280, 20)), Some(20));
    assert_eq!(geo(Side::Right).along_bar((10, 20)), None);
}

#[test]
fn hit_zones_map_back_to_screen_edges() {
    use Zone::*;
    let g = geo(Side::Right);
    assert_eq!(g.canonical((299, 10)), ((200, 300), (10, 0)));
    assert_eq!((Side::Right.zone(Top), Side::Right.zone(Bottom), Side::Right.zone(Left)), (Right, Left, Top));
    assert_eq!((Side::Left.zone(Top), Side::Left.zone(TopRight), Side::Left.zone(BottomLeft)), (Left, BottomLeft, TopRight));
    assert_eq!((Side::Bottom.zone(Top), Side::Bottom.zone(TopLeft), Side::Bottom.zone(Caption)), (Bottom, BottomLeft, Caption));
    assert_eq!(Side::Top.zone(TopRight), TopRight);
    assert_eq!(geo(Side::Bottom).canonical((5, 199)), ((300, 200), (5, 0)));
    assert_eq!(geo(Side::Left).canonical((3, 150)), ((200, 300), (150, 3)));
}

#[test]
fn opens_away_from_the_screen_edge() {
    assert!(!far(100, 34, 400, (0, 1040), 16));
    assert!(far(900, 34, 400, (0, 1040), 16));
    assert!(!far(900, 34, 100, (0, 1040), 16));
    assert!(!far(500, 34, 900, (0, 1040), 16));
    assert!(far(600, 34, 900, (0, 1040), 16));
    assert_eq!((Side::pick(false, true), Side::pick(true, true), Side::pick(true, false)), (Side::Bottom, Side::Right, Side::Left));
    assert!(Side::Bottom.flipped() && Side::Left.flipped() && !Side::Right.flipped() && Side::Right.far());
}

#[test]
fn far_also_works_on_a_screen_that_does_not_start_at_zero() {
    let area = (1000, 2040);
    assert!(far(1520, 34, 600, area, 16) && !far(1100, 34, 1000, area, 16));
    assert!(!far(1520, 34, 504, area, 16) && !far(1503, 34, 600, area, 16) && far(1520, 34, 520, area, 16));
    assert!(!Side::Top.far() && !Side::Left.far() && Side::Bottom.far());
}

#[test]
fn a_bar_shown_outside_needs_room_and_grows_the_window_away_from_the_icons() {
    let (rest, work) = ((100, 100, 400, 300), (0, 0, 1920, 1040));
    for side in [Side::Top, Side::Bottom, Side::Left, Side::Right] {
        assert!(side.room(rest, 30, work), "{side:?}");
        assert!(!side.room(rest, 30, (100, 100, 400, 300)), "{side:?}");
        let (x0, y0, x1, y1) = side.grow(rest, 30);
        assert_eq!((x1 - x0) * (y1 - y0), 300 * 200 + 30 * if side.vertical() { 200 } else { 300 }, "{side:?}");
        assert!(x0 <= rest.0 && y0 <= rest.1 && x1 >= rest.2 && y1 >= rest.3, "{side:?}");
        assert_eq!(side.strip(side.grow(rest, 30), 30), rest, "{side:?}");
        assert_eq!(side.strip(rest, 0), rest, "{side:?}");
    }
    assert_eq!(Side::Top.grow(rest, 30), (100, 70, 400, 300));
    assert_eq!(Side::Right.grow(rest, 30), (100, 100, 430, 300));
    assert!(Side::Top.room((0, 30, 10, 40), 30, work) && !Side::Top.room((0, 29, 10, 40), 30, work));
    assert!(Side::Top.glued((0, 0, 10, 40), work) && Side::Top.glued((0, -5, 10, 40), work) && !Side::Top.glued((0, 1, 10, 40), work));
    assert!(Side::Bottom.glued((0, 0, 10, 1040), work) && !Side::Bottom.glued((0, 0, 10, 1039), work));
    assert!(Side::Bottom.room((0, 0, 10, 1010), 30, work) && !Side::Bottom.room((0, 0, 10, 1011), 30, work));
}

#[test]
fn a_note_scrolls_down_with_the_wheel_on_every_bar_side() {
    assert!(Side::Bottom.scrolls_up(false) && !Side::Top.scrolls_up(false), "icons mirror under a bottom bar");
    assert!(!Side::Bottom.scrolls_up(true), "a note's text always runs top to bottom");
}

#[test]
fn a_side_bar_gets_the_screen_corners_once_turned() {
    let (w, t) = (6, 3);
    for side in [Side::Top, Side::Bottom, Side::Left, Side::Right] {
        let r = side.bar_radii([1, 2, 3, 4]);
        let mut bar = vec![0u32; (w * t) as usize];
        for (i, (x, y)) in [(0, 0), (w - 1, 0), (w - 1, t - 1), (0, t - 1)].into_iter().enumerate() {
            bar[(y * w + x) as usize] = r[i] as u32;
        }
        let (px, cw, ch) = if side.vertical() { (crate::render::rotate_cw(&bar, w, t), t, w) } else { (bar, w, t) };
        let at = |x: i32, y: i32| px[(y * cw + x) as usize];
        assert_eq!(
            [at(0, 0), at(cw - 1, 0), at(cw - 1, ch - 1), at(0, ch - 1)],
            [1, 2, 3, 4],
            "{side:?}: each corner shows on screen where it was set"
        );
    }
}
