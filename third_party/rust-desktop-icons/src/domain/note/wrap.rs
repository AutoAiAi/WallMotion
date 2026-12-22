use super::{Doc, Line, Pos};

pub struct Metrics {
    pub indent: i32,
    pub gap: i32,
}

#[derive(Clone)]
pub struct Shape {
    pub adv: Vec<i32>,
    pub asc: Vec<i32>,
    pub desc: Vec<i32>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct Row {
    pub line: usize,
    pub start: usize,
    pub end: usize,
    pub x: i32,
    pub y: i32,
    pub h: i32,
    pub base: i32,
    pub xs: Vec<i32>,
}

#[derive(Clone, Debug, PartialEq, Default)]
pub struct Layout {
    pub rows: Vec<Row>,
    pub height: i32,
}

fn breaks(adv: &[i32], text: &[char], width: i32) -> Vec<(usize, usize)> {
    let n = text.len();
    if n == 0 {
        return vec![(0, 0)];
    }
    let (mut out, mut start) = (vec![], 0);
    while start < n {
        let mut end = start + 1;
        while end < n && adv[end + 1] - adv[start] <= width {
            end += 1;
        }
        if end < n {
            if text[end] == ' ' {
                end += 1;
            } else if let Some(k) = (start + 1..=end).rev().find(|&k| text[k - 1] == ' ') {
                end = k;
            }
        }
        out.push((start, end));
        start = end;
    }
    out
}

pub fn layout(doc: &Doc, width: i32, m: &Metrics, shape: &mut impl FnMut(&Line) -> Shape) -> Layout {
    let (mut rows, mut y) = (vec![], 0);
    for (i, line) in doc.lines.iter().enumerate() {
        let x = if line.block.listed() { m.indent } else { 0 };
        let sh = shape(line);
        for (start, end) in breaks(&sh.adv, &line.text, (width - x).max(1)) {
            let span = if start == end { end..end + 1 } else { start..end };
            let top = |v: &[i32]| v.get(span.clone()).and_then(|v| v.iter().max().copied()).unwrap_or(0);
            let (base, h) = (top(&sh.asc), top(&sh.asc) + top(&sh.desc));
            let xs = sh.adv[start..=end].iter().map(|a| a - sh.adv[start]).collect();
            rows.push(Row { line: i, start, end, x, y, h, base, xs });
            y += h;
        }
        y += m.gap;
    }
    Layout { rows, height: (y - m.gap).max(0) }
}

impl Row {
    fn last(&self, layout: &Layout, k: usize) -> bool {
        layout.rows.get(k + 1).is_none_or(|r| r.line != self.line)
    }
}

impl Layout {
    pub fn row_of(&self, p: Pos) -> usize {
        let found = self.rows.iter().rposition(|r| r.line == p.line && r.start <= p.col);
        found.or_else(|| self.rows.iter().rposition(|r| r.line <= p.line)).unwrap_or(0)
    }

    pub fn caret(&self, p: Pos) -> (i32, i32, i32) {
        let Some(r) = self.rows.get(self.row_of(p)) else { return (0, 0, 0) };
        let k = p.col.clamp(r.start, r.end) - r.start;
        (r.x + r.xs[k], r.y, r.h)
    }

    fn col_in(&self, k: usize, x: i32) -> Pos {
        let r = &self.rows[k];
        let top = if r.last(self, k) { r.end } else { r.end.saturating_sub(1).max(r.start) };
        let x = x - r.x;
        let col = (r.start..=top).min_by_key(|&c| (r.xs[c - r.start] - x).abs()).unwrap_or(r.start);
        Pos { line: r.line, col }
    }

    pub fn hit(&self, (x, y): (i32, i32)) -> Pos {
        if self.rows.is_empty() {
            return Pos::default();
        }
        let k = self.rows.iter().position(|r| y < r.y + r.h).unwrap_or(self.rows.len() - 1);
        self.col_in(k, x)
    }

    pub fn vertical(&self, p: Pos, x: i32, down: bool) -> Option<Pos> {
        let k = self.row_of(p);
        let k = if down { k + 1 } else { k.checked_sub(1)? };
        (k < self.rows.len()).then(|| self.col_in(k, x))
    }

    pub fn home(&self, p: Pos) -> Pos {
        Pos { col: self.rows.get(self.row_of(p)).map_or(0, |r| r.start), ..p }
    }

    pub fn end(&self, p: Pos) -> Pos {
        let k = self.row_of(p);
        let Some(r) = self.rows.get(k) else { return p };
        let col = if r.last(self, k) { r.end } else { r.end.saturating_sub(1).max(r.start) };
        Pos { col, ..p }
    }

    pub fn spans(&self, (a, b): (Pos, Pos), tail: i32) -> Vec<(i32, i32, i32, i32)> {
        let mut out = vec![];
        for (k, r) in self.rows.iter().enumerate() {
            let (lo, hi) = (Pos { line: r.line, col: r.start }, Pos { line: r.line, col: r.end });
            if hi < a || lo > b || a == b {
                continue;
            }
            let from = if a > lo { a.col - r.start } else { 0 };
            let to = if b < hi { b.col - r.start } else { r.end - r.start };
            let extra = if b > hi && r.last(self, k) { tail } else { 0 };
            let (x0, x1) = (r.x + r.xs[from], r.x + r.xs[to] + extra);
            if x1 > x0 {
                out.push((x0, r.y, x1, r.y + r.h));
            }
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::domain::note::{Block, Doc, Style};

    fn shaped(text: &str, width: i32) -> Layout {
        let m = Metrics { indent: 5, gap: 2 };
        let shape = |l: &Line| {
            let (n, h) = (l.len() + 1, [10, 20, 15][l.block.size()]);
            Shape { adv: (0..n as i32).map(|i| i * 10).collect(), asc: vec![h - 2; n], desc: vec![2; n] }
        };
        layout(&Doc::parse(text), width, &m, &mut |l: &Line| shape(l))
    }

    fn cuts(l: &Layout) -> Vec<(usize, usize, usize)> {
        l.rows.iter().map(|r| (r.line, r.start, r.end)).collect()
    }

    #[test]
    fn lines_wrap_at_spaces_then_inside_long_words() {
        let l = shaped("ab cd ef\nabcdefgh\n", 50);
        assert_eq!(cuts(&l), vec![(0, 0, 6), (0, 6, 8), (1, 0, 5), (1, 5, 8), (2, 0, 0)]);
        assert_eq!(l.rows.iter().map(|r| r.y).collect::<Vec<_>>(), vec![0, 10, 22, 32, 44]);
        assert_eq!(l.height, 54);
        assert_eq!(cuts(&shaped("a", 1)), vec![(0, 0, 1)]);
    }

    #[test]
    fn headings_are_taller_and_lists_are_indented() {
        let l = shaped("# Big\n## Mid\n- item", 500);
        assert_eq!(l.rows.iter().map(|r| (r.h, r.x)).collect::<Vec<_>>(), vec![(20, 0), (15, 0), (10, 5)]);
        assert_eq!(Doc::parse("- item").lines[0].block, Block::Bullet);
        assert_eq!(l.caret(Pos { line: 2, col: 2 }), (25, 39, 10));
    }

    #[test]
    fn carets_and_clicks_map_to_positions() {
        let l = shaped("ab cd ef\nxy", 50);
        assert_eq!(l.caret(Pos { line: 0, col: 6 }), (0, 10, 10));
        assert_eq!(l.caret(Pos { line: 0, col: 5 }), (50, 0, 10));
        assert_eq!(l.hit((14, 3)), Pos { line: 0, col: 1 });
        assert_eq!(l.hit((999, 3)), Pos { line: 0, col: 5 });
        assert_eq!(l.hit((999, 12)), Pos { line: 0, col: 8 });
        assert_eq!(l.hit((0, 999)), Pos { line: 1, col: 0 });
        assert_eq!(l.vertical(Pos { line: 0, col: 1 }, 10, true), Some(Pos { line: 0, col: 7 }));
        assert_eq!(l.vertical(Pos { line: 1, col: 1 }, 10, true), None);
        assert_eq!(l.vertical(Pos { line: 0, col: 1 }, 10, false), None);
        assert_eq!((l.home(Pos { line: 0, col: 7 }), l.end(Pos { line: 0, col: 2 })), (Pos { line: 0, col: 6 }, Pos { line: 0, col: 5 }));
        assert_eq!(l.end(Pos { line: 1, col: 0 }), Pos { line: 1, col: 2 });
        assert_eq!(Layout::default().hit((5, 5)), Pos::default());
    }

    #[test]
    fn selections_cover_each_row_they_touch() {
        let l = shaped("ab cd ef\nxy", 50);
        let sel = l.spans((Pos { line: 0, col: 1 }, Pos { line: 1, col: 1 }), 4);
        assert_eq!(sel, vec![(10, 0, 60, 10), (0, 10, 24, 20), (0, 22, 10, 32)]);
        assert!(l.spans((Pos { line: 0, col: 1 }, Pos { line: 0, col: 1 }), 4).is_empty());
        assert_eq!(l.spans((Pos { line: 0, col: 0 }, Pos { line: 0, col: 2 }), 4), vec![(0, 0, 20, 10)]);
    }

    #[test]
    fn a_row_is_as_tall_as_its_biggest_text_and_shares_one_baseline() {
        let m = Metrics { indent: 0, gap: 0 };
        let mut d = Doc::parse(
            "ab
cd",
        );
        d.lines[0].styles[1] = Style { size: Some(20), ..Style::default() };
        let shape = |l: &Line| {
            let big = |i: usize| l.styles.get(i).is_some_and(|s| s.size.is_some());
            let n = l.len() + 1;
            Shape {
                adv: (0..n as i32).map(|i| i * 10).collect(),
                asc: (0..n).map(|i| if big(i) { 16 } else { 8 }).collect(),
                desc: vec![3; n],
            }
        };
        let l = layout(&d, 500, &m, &mut |l: &Line| shape(l));
        assert_eq!(l.rows.iter().map(|r| (r.y, r.h, r.base)).collect::<Vec<_>>(), vec![(0, 19, 16), (19, 11, 8)]);
        let cut = layout(&d, 15, &m, &mut |l: &Line| shape(l));
        assert_eq!(cut.rows.iter().map(|r| (r.start, r.h)).collect::<Vec<_>>(), vec![(0, 11), (1, 19), (0, 11), (1, 11)]);
    }
}
