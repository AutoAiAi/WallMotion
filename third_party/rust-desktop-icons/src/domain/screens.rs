use super::{
    Config,
    layouts::{Layout, last, place},
};
use serde::{Deserialize, Serialize};

pub type Rect = [i32; 4];
pub(super) const KEPT: usize = 8;
const MONITORS: usize = 16;
const EDGE: i32 = 50_000;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum Adapt {
    Keep,
    Scale,
    #[default]
    Remember,
}

impl Adapt {
    pub const ALL: [Adapt; 3] = [Adapt::Keep, Adapt::Scale, Adapt::Remember];
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Serialize, Deserialize)]
pub struct Screen {
    pub full: Rect,
    pub work: Rect,
}

impl Screen {
    fn sanitized(self) -> Self {
        let edges = |[l, t, r, b]: Rect| {
            let (l, t) = (l.clamp(-EDGE, EDGE), t.clamp(-EDGE, EDGE));
            [l, t, r.clamp(l, EDGE), b.clamp(t, EDGE)]
        };
        Screen { full: edges(self.full), work: edges(self.work) }
    }
}

pub(super) fn sanitized(mut screens: Vec<Screen>) -> Vec<Screen> {
    screens.truncate(MONITORS);
    screens.into_iter().map(Screen::sanitized).collect()
}

pub fn same(a: &[Screen], b: &[Screen]) -> bool {
    a.len() == b.len() && a.iter().zip(b).all(|(x, y)| x.full == y.full)
}

fn overlap(a: Rect, b: Rect) -> i64 {
    let (w, h) = (a[2].min(b[2]) - a[0].max(b[0]), a[3].min(b[3]) - a[1].max(b[1]));
    if w > 0 && h > 0 { w as i64 * h as i64 } else { 0 }
}

fn center(r: Rect) -> (i64, i64) {
    (((r[0] + r[2]) / 2) as i64, ((r[1] + r[3]) / 2) as i64)
}

fn distance(a: Rect, b: Rect) -> i64 {
    let ((ax, ay), (bx, by)) = (center(a), center(b));
    (ax - bx).pow(2) + (ay - by).pow(2)
}

fn closest(r: Rect, screens: &[Screen]) -> Option<usize> {
    let best = (0..screens.len()).max_by_key(|&i| overlap(r, screens[i].full)).filter(|&i| overlap(r, screens[i].full) > 0);
    best.or_else(|| (0..screens.len()).min_by_key(|&i| distance(r, screens[i].full)))
}

fn counterpart(old: &Screen, now: &[Screen]) -> Option<usize> {
    let primary = |s: &Screen| s.full[0] == 0 && s.full[1] == 0;
    now.iter()
        .position(|s| s.full == old.full)
        .or_else(|| primary(old).then(|| now.iter().position(primary)).flatten())
        .or_else(|| closest(old.full, now))
}

fn span(v: i32, len: i32, (a0, a1): (i32, i32), (b0, b1): (i32, i32)) -> (i32, i32) {
    let (wa, wb) = ((a1 - a0).max(1) as i64, (b1 - b0) as i64);
    let size = ((len as i64 * wb / wa) as i32).min(b1 - b0);
    let start = b0 + ((v - a0) as i64 * wb / wa) as i32;
    (start.clamp(b0, (b1 - size).max(b0)), size)
}

pub fn scale([x, y, w, h]: Rect, old: &[Screen], now: &[Screen]) -> Rect {
    let found = closest([x, y, x + w, y + h], old).and_then(|i| Some((old[i].work, now[counterpart(&old[i], now)?].work)));
    let Some((a, b)) = found.filter(|(a, b)| a != b) else { return [x, y, w, h] };
    let ((nx, nw), (ny, nh)) = (span(x, w, (a[0], a[2]), (b[0], b[2])), span(y, h, (a[1], a[3]), (b[1], b[3])));
    [nx, ny, nw, nh]
}

fn lost(f: &super::Fence, now: &[Screen]) -> bool {
    !now.is_empty() && now.iter().all(|s| overlap([f.x, f.y, f.x + f.w, f.y + f.h], s.full) == 0)
}

impl Config {
    pub fn stranded(&self, now: &[Screen]) -> bool {
        self.fences.iter().any(|f| lost(f, now))
    }

    pub fn reach(&mut self, now: &[Screen]) {
        for f in self.fences.iter_mut().filter(|f| lost(f, now)) {
            let Some(i) = closest([f.x, f.y, f.x + f.w, f.y + f.h], now) else { continue };
            let [l, t, r, b] = now[i].work;
            let (w, h) = (f.w.min(r - l), f.h.min(b - t));
            place(f, [f.x.clamp(l, (r - w).max(l)), f.y.clamp(t, (b - h).max(t)), w, h]);
        }
    }

    pub fn adapt(&mut self, now: &[Screen]) -> Option<bool> {
        if now.is_empty() || self.screens == now {
            return None;
        }
        let old = std::mem::replace(&mut self.screens, now.to_vec());
        if old.is_empty() || same(&old, now) || self.screen_adapt == Adapt::Keep {
            return Some(false);
        }
        let remember = self.screen_adapt == Adapt::Remember;
        let saved = remember.then(|| self.layouts.iter().position(|l| same(&l.screens, now))).flatten().map(|i| self.layouts.remove(i));
        if remember {
            self.layouts.retain(|l| !same(&l.screens, &old));
            self.layouts.push(Layout { screens: old.clone(), ..self.layout() });
            last(&mut self.layouts, KEPT);
        }
        for f in &mut self.fences {
            let r = saved.as_ref().and_then(|l| l.rect(f.id)).unwrap_or_else(|| scale([f.x, f.y, f.w, f.h], &old, now));
            place(f, r);
        }
        Some(true)
    }
}

#[cfg(test)]
#[path = "screens_tests.rs"]
mod tests;
