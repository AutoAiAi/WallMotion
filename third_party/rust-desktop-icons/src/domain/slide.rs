use super::anim;
use std::{collections::HashMap, hash::Hash};

pub const MS: f32 = 160.;

pub struct Live<K> {
    pub moved: Vec<K>,
    pub orig: Vec<K>,
}

pub struct Slide<K> {
    pub from: HashMap<K, (i32, i32)>,
    pub start: f64,
}

impl<K: Eq + Hash> Slide<K> {
    pub fn progress(&self, now: f64) -> f32 {
        ((now - self.start) as f32 / MS).clamp(0., 1.)
    }

    pub fn done(&self, now: f64) -> bool {
        self.progress(now) >= 1.
    }

    pub fn at(&self, k: &K, to: (i32, i32), now: f64) -> (i32, i32) {
        let q = self.progress(now);
        self.from.get(k).map_or(to, |&(x, y)| (anim::between(x, to.0, q), anim::between(y, to.1, q)))
    }
}

fn changed(order: Vec<usize>) -> Option<Vec<usize>> {
    order.iter().enumerate().any(|(i, &k)| i != k).then_some(order)
}

pub fn live(n: usize, moved: &[usize], over: usize) -> Option<Vec<usize>> {
    if over >= n || moved.is_empty() || moved.contains(&over) {
        return None;
    }
    let mut picked = moved.to_vec();
    picked.sort_unstable();
    let mut rest: Vec<usize> = (0..n).filter(|i| picked.binary_search(i).is_err()).collect();
    let at = rest.iter().position(|&i| i == over)? + usize::from(over > picked[0]);
    rest.splice(at..at, picked);
    changed(rest)
}

pub fn restore<K: PartialEq>(now: &[K], orig: &[K]) -> Option<Vec<usize>> {
    let mut order: Vec<usize> = (0..now.len()).collect();
    order.sort_by_key(|&i| orig.iter().position(|o| *o == now[i]).unwrap_or(usize::MAX));
    changed(order)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dragging_thousands_of_icons_stays_fast() {
        let moved: Vec<usize> = (0..40_000).step_by(2).collect();
        let t = std::time::Instant::now();
        assert!(live(40_000, &moved, 1).is_some());
        assert!(t.elapsed().as_millis() < 1000, "one drag-over took {} ms", t.elapsed().as_millis());
    }

    #[test]
    fn the_dragged_item_takes_the_place_under_the_cursor() {
        assert_eq!(live(5, &[1], 3), Some(vec![0, 2, 3, 1, 4]));
        assert_eq!(live(5, &[3], 0), Some(vec![3, 0, 1, 2, 4]));
        assert_eq!(live(5, &[1], 2), Some(vec![0, 2, 1, 3, 4]));
        assert_eq!(live(5, &[4], 3), Some(vec![0, 1, 2, 4, 3]));
        let after = live(5, &[1], 3).unwrap();
        assert_eq!(after.iter().position(|&k| k == 1), Some(3), "it lands under the cursor, so the next move event changes nothing");
    }

    #[test]
    fn several_items_move_together_in_their_order() {
        assert_eq!(live(6, &[4, 0], 2), Some(vec![1, 2, 0, 4, 3, 5]));
        assert_eq!(live(6, &[3, 4], 0), Some(vec![3, 4, 0, 1, 2, 5]));
    }

    #[test]
    fn nothing_moves_over_a_dragged_item_or_outside() {
        assert_eq!(live(5, &[1], 1), None);
        assert_eq!(live(5, &[1], 9), None);
        assert_eq!(live(5, &[], 2), None);
        assert_eq!(live(1, &[0], 0), None);
    }

    #[test]
    fn a_cancelled_drag_restores_the_first_order() {
        let orig = ["a", "b", "c", "d"];
        assert_eq!(restore(&["b", "c", "a", "d"], &orig), Some(vec![2, 0, 1, 3]));
        assert_eq!(restore(&orig, &orig), None);
        assert_eq!(restore(&["x", "b", "a"], &orig), Some(vec![2, 1, 0]), "an item that came meanwhile goes last");
    }

    #[test]
    fn items_glide_from_where_they_were_drawn() {
        let s = Slide { from: HashMap::from([("a", (0, 0))]), start: 1000. };
        assert_eq!(s.at(&"a", (100, 40), 1000.), (0, 0));
        assert_eq!(s.at(&"a", (100, 40), 1000. + MS as f64 / 2.), (50, 20));
        assert_eq!(s.at(&"a", (100, 40), 5000.), (100, 40));
        assert_eq!(s.at(&"b", (7, 8), 1000.), (7, 8), "an item without a start is drawn in place");
        assert!(!s.done(1100.) && s.done(1000. + MS as f64));
    }
}
