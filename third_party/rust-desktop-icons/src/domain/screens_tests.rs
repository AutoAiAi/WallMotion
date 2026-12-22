use super::*;
use crate::domain::Fence;

fn screen(full: Rect, taskbar: i32) -> Screen {
    Screen { full, work: [full[0], full[1], full[2], full[3] - taskbar] }
}

fn fence(id: u64, r: Rect) -> Fence {
    Fence { id, x: r[0], y: r[1], w: r[2], h: r[3], ..Fence::default() }
}

fn rects(c: &Config) -> Vec<Rect> {
    c.fences.iter().map(|f| [f.x, f.y, f.w, f.h]).collect()
}

#[test]
fn scales_into_the_matching_screen() {
    let big = [screen([0, 0, 3840, 2160], 0)];
    let laptop = [screen([0, 0, 1920, 1080], 0)];
    assert_eq!(scale([2000, 1000, 800, 600], &big, &laptop), [1000, 500, 400, 300]);
    assert_eq!(scale([100, 100, 300, 200], &laptop, &laptop), [100, 100, 300, 200]);
    assert_eq!(scale([3500, 100, 300, 200], &big, &laptop), [1750, 50, 150, 100]);
    let wide = [screen([0, 0, 1920, 1080], 0)];
    assert_eq!(scale([1800, 0, 600, 100], &[screen([0, 0, 1920, 1080], 0)], &[screen([0, 0, 1280, 1080], 0)]), [880, 0, 400, 100]);
    assert_eq!(scale([0, 0, 2000, 100], &wide, &[screen([0, 0, 1000, 1080], 0)]), [0, 0, 1000, 100]);
}

#[test]
fn unplugged_monitor_moves_its_fences_home() {
    let two = [screen([0, 0, 1920, 1080], 40), screen([1920, 0, 3840, 1080], 0)];
    let one = [screen([0, 0, 1920, 1080], 40)];
    assert_eq!(scale([2020, 100, 300, 200], &two, &one), [100, 96, 300, 192]);
    assert_eq!(scale([100, 100, 300, 200], &two, &one), [100, 100, 300, 200]);
    let moved = [screen([-1920, 0, 0, 1080], 0), screen([0, 0, 2560, 1440], 0)];
    assert_eq!(scale([100, 100, 300, 200], &one, &moved), [133, 138, 400, 276]);
}

#[test]
fn layouts_follow_the_setting() {
    let (home, away) = (vec![screen([0, 0, 3840, 2160], 0)], vec![screen([0, 0, 1920, 1080], 0)]);
    let mut c = Config { fences: vec![fence(1, [2000, 1000, 800, 600])], ..Config::default() };
    assert_eq!((c.adapt(&home), c.adapt(&home)), (Some(false), None));
    assert_eq!(c.adapt(&away), Some(true));
    assert_eq!(rects(&c), vec![[1000, 500, 400, 300]]);
    c.fences[0].x = 10;
    c.fences.push(fence(2, [0, 0, 200, 200]));
    assert_eq!(c.adapt(&home), Some(true));
    assert_eq!(rects(&c), vec![[2000, 1000, 800, 600], [0, 0, 400, 400]]);
    assert_eq!(c.adapt(&away), Some(true));
    assert_eq!(rects(&c), vec![[10, 500, 400, 300], [0, 0, 200, 200]]);
    assert_eq!(c.layouts.len(), 1);
    c.screen_adapt = Adapt::Scale;
    assert_eq!(c.adapt(&home), Some(true));
    assert_eq!(rects(&c)[0], [20, 1000, 800, 600]);
    assert_eq!(c.layouts.len(), 1, "scaling never forgets a remembered layout");
    c.screen_adapt = Adapt::Keep;
    assert_eq!(c.adapt(&away), Some(false));
    assert_eq!(rects(&c)[0], [20, 1000, 800, 600]);
    let back: Config = serde_json::from_str(&serde_json::to_string(&c).unwrap()).unwrap();
    assert_eq!((back.screens, back.screen_adapt), (away, Adapt::Keep));
}

#[test]
fn a_fence_left_on_a_missing_screen_comes_back() {
    let one = [screen([0, 0, 1920, 1080], 40)];
    let mut c = Config { fences: vec![fence(1, [2500, 300, 300, 200]), fence(2, [100, 100, 300, 200])], ..Config::default() };
    assert!(c.stranded(&one) && !c.stranded(&[]));
    c.reach(&one);
    assert_eq!(rects(&c), vec![[1620, 300, 300, 200], [100, 100, 300, 200]]);
    assert!(!c.stranded(&one));
}

#[test]
fn taskbar_moves_keep_the_layout() {
    let mut c = Config { fences: vec![fence(1, [100, 100, 300, 200])], ..Config::default() };
    c.adapt(&[screen([0, 0, 1920, 1080], 40)]);
    assert_eq!(c.adapt(&[screen([0, 0, 1920, 1080], 60)]), Some(false));
    assert_eq!(rects(&c), vec![[100, 100, 300, 200]]);
}

#[test]
fn each_fence_follows_its_own_monitor() {
    let two = [screen([0, 0, 1920, 1080], 0), screen([1920, 0, 3840, 1080], 0)];
    let bigger = [screen([0, 0, 2560, 1440], 0), screen([2560, 0, 4480, 1080], 0)];
    assert_eq!(scale([2020, 100, 300, 200], &two, &bigger), [2660, 100, 300, 200]);
    assert_eq!(scale([100, 100, 300, 200], &two, &bigger), [133, 133, 400, 266]);
    assert_eq!(scale([1800, 100, 300, 200], &two, &bigger), [2560, 100, 300, 200]);
    assert_eq!(scale([2000, 0, 2500, 100], &two, &bigger), [2560, 0, 1920, 100]);
    assert_eq!(scale([5000, 100, 300, 200], &two, &bigger), [4180, 100, 300, 200]);
    assert_eq!(scale([5000, 2000, 300, 200], &two, &bigger), [4180, 880, 300, 200]);
    assert_eq!(scale([-900, 2000, 300, 200], &two, &bigger), [0, 1174, 400, 266]);
}

#[test]
fn unchanged_and_primary_monitors_are_matched_first() {
    let two = [screen([0, 0, 1920, 1080], 0), screen([1920, 0, 3840, 1080], 0)];
    let swapped = [screen([1920, 0, 3840, 1080], 0), screen([0, 0, 1600, 900], 0)];
    assert_eq!(scale([2020, 100, 300, 200], &two, &swapped), [2020, 100, 300, 200]);
    let primary = [screen([0, 0, 800, 600], 0), screen([800, 0, 2720, 1080], 0)];
    assert_eq!(scale([100, 100, 300, 200], &two, &primary), [41, 55, 125, 111]);
}

#[test]
fn layouts_of_other_setups_are_kept() {
    let (a, b, d) = (vec![screen([0, 0, 3840, 2160], 0)], vec![screen([0, 0, 1920, 1080], 0)], vec![screen([0, 0, 2560, 1440], 0)]);
    let mut c = Config { fences: vec![fence(1, [100, 100, 300, 200])], ..Config::default() };
    c.adapt(&a);
    c.adapt(&b);
    c.adapt(&d);
    assert_eq!(c.layouts.iter().map(|l| l.screens.clone()).collect::<Vec<_>>(), vec![a, b]);
}

#[test]
fn damaged_screens_are_bounded() {
    let wild = Screen { full: [-2_000_000_000, 0, 2_000_000_000, -5], work: [9, 9, 1, 1] };
    let s = sanitized(vec![wild; 40]);
    assert_eq!((s.len(), s[0].full, s[0].work), (MONITORS, [-EDGE, 0, EDGE, 0], [9, 9, 9, 9]));
    let r = scale([20_000, 20_000, 10_000, 10_000], &s, &[screen([0, 0, 1920, 1080], 0)]);
    assert!(r[0] >= 0 && r[0] + r[2] <= 1920 && r[1] + r[3] <= 1080, "{r:?}");
}

#[test]
fn the_monitor_holding_most_of_a_fence_wins_over_the_nearest_center() {
    let tall = [screen([0, -2000, 1920, 1080], 0), screen([1920, 0, 3840, 1080], 0)];
    let now = [tall[0], screen([1920, 0, 4480, 1440], 0)];
    assert_eq!(scale([1400, 880, 800, 200], &tall, &now), [1400, 880, 800, 200]);
    let stacked = [screen([0, 0, 1920, 1080], 0), screen([0, 1080, 1920, 2160], 0)];
    let now = [stacked[0], screen([0, 1080, 2560, 2520], 0)];
    assert_eq!(scale([100, 3000, 300, 200], &stacked, &now), [133, 2254, 400, 266]);
}

#[test]
fn overlap_center_and_distance_measure_the_rects() {
    assert_eq!((overlap([0, 0, 10, 10], [5, 5, 20, 20]), overlap([0, 0, 10, 10], [5, 20, 15, 30])), (25, 0));
    assert_eq!((center([10, 20, 30, 60]), distance([0, 0, 2, 2], [4, 6, 6, 8])), ((20, 40), 52));
    let stacked = [screen([0, 0, 1920, 1080], 0), screen([0, 1080, 1920, 2160], 0)];
    assert_eq!(scale([100, 900, 100, 200], &stacked, &[screen([0, 0, 3840, 2160], 0)]), [200, 1760, 200, 400]);
}
