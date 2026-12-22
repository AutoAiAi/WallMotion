#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct List {
    pub len: usize,
    pub rows: usize,
    pub top: usize,
    pub hot: usize,
}

impl List {
    pub fn new(len: usize, rows: usize, hot: usize) -> List {
        let mut l = List { len, rows: rows.max(1), top: 0, hot: hot.min(len.saturating_sub(1)) };
        l.top = l.hot.saturating_sub(l.rows / 2).min(l.max_top());
        l
    }

    pub fn picked(&self) -> Option<usize> {
        (self.hot < self.len).then_some(self.hot)
    }

    pub fn shown(&self) -> usize {
        self.rows.min(self.len)
    }

    fn max_top(&self) -> usize {
        self.len.saturating_sub(self.rows)
    }

    pub fn step(&mut self, by: isize) {
        if self.len == 0 {
            return;
        }
        self.hot = self.hot.saturating_add_signed(by).min(self.len - 1);
        if self.hot < self.top {
            self.top = self.hot;
        } else if self.hot >= self.top + self.rows {
            self.top = self.hot + 1 - self.rows;
        }
    }

    pub fn go(&mut self, i: usize) {
        self.step(i as isize - self.hot as isize);
    }

    pub fn scroll(&mut self, by: isize) {
        self.top = self.top.saturating_add_signed(by).min(self.max_top());
    }

    pub fn at(&self, row: usize) -> Option<usize> {
        let i = self.top + row;
        (row < self.rows && i < self.len).then_some(i)
    }

    pub fn wheel(&mut self, rest: &mut i32, delta: i32, per_row: i32) {
        *rest += delta;
        let rows = *rest / per_row;
        *rest -= rows * per_row;
        self.scroll(-rows as isize);
    }

    pub fn drag(&mut self, thumb_top: i32, track: i32, thumb: i32) {
        let free = (track - thumb).max(1) as i64;
        self.top = ((thumb_top.clamp(0, free as i32) as i64 * self.max_top() as i64 + free / 2) / free) as usize;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_chosen_item_opens_in_view_and_keys_keep_the_hot_item_visible() {
        let mut l = List::new(100, 10, 50);
        assert_eq!((l.top, l.hot, l.shown()), (45, 50, 10));
        assert_eq!(List::new(100, 10, 99).top, 90);
        assert_eq!(List::new(3, 10, 9), List { len: 3, rows: 10, top: 0, hot: 2 });
        l.step(-10);
        assert_eq!((l.top, l.hot), (40, 40));
        l.step(15);
        assert_eq!((l.top, l.hot), (46, 55));
        l.step(-1000);
        assert_eq!((l.top, l.hot), (0, 0));
        l.go(99);
        assert_eq!((l.top, l.hot), (90, 99));
        let mut empty = List::new(0, 10, 0);
        empty.step(1);
        assert_eq!((empty.hot, empty.at(0), empty.picked()), (0, None, None), "an empty list has nothing to pick");
        assert_eq!(List::new(3, 10, 1).picked(), Some(1));
    }

    #[test]
    fn wheel_rows_and_the_thumb_move_the_view_only() {
        let mut l = List::new(100, 10, 0);
        l.scroll(3);
        assert_eq!((l.top, l.hot, l.at(2), l.at(10)), (3, 0, Some(5), None));
        l.scroll(500);
        assert_eq!((l.top, l.at(9), List::new(5, 10, 0).at(5)), (90, Some(99), None));
        l.drag(0, 200, 20);
        assert_eq!(l.top, 0);
        l.drag(90, 200, 20);
        assert_eq!(l.top, 45);
        l.drag(999, 200, 20);
        assert_eq!(l.top, 90);
    }

    #[test]
    fn small_touchpad_wheel_steps_add_up() {
        let (mut l, mut rest) = (List::new(100, 10, 0), 0);
        l.scroll(50);
        (0..12).for_each(|_| l.wheel(&mut rest, 10, 40));
        assert_eq!((l.top, rest), (47, 0), "twelve steps of 10 scroll three rows up");
        l.wheel(&mut rest, -120, 40);
        assert_eq!(l.top, 50);
    }
}
