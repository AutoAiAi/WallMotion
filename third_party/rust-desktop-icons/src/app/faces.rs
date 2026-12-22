pub type Key = (u16, i32, u32, u32);

pub struct Faces<T> {
    kept: Vec<(Key, T)>,
    recent: Vec<(Key, T)>,
    cap: usize,
}

impl<T: Copy> Faces<T> {
    pub fn new(cap: usize) -> Self {
        Faces { kept: vec![], recent: vec![], cap }
    }

    pub fn all(&self) -> Vec<T> {
        self.kept.iter().chain(&self.recent).map(|e| e.1).collect()
    }

    pub fn get(&mut self, key: Key, kept: bool, make: impl FnOnce() -> T) -> (T, Option<T>) {
        if let Some(&(_, f)) = self.kept.iter().find(|(k, _)| *k == key) {
            return (f, None);
        }
        if let Some(i) = self.recent.iter().position(|(k, _)| *k == key) {
            let e = self.recent.remove(i);
            if kept {
                self.kept.push(e)
            } else {
                self.recent.push(e)
            }
            return (e.1, None);
        }
        let f = make();
        if kept {
            self.kept.push((key, f));
            return (f, None);
        }
        self.recent.push((key, f));
        let old = (self.recent.len() > self.cap).then(|| self.recent.remove(0).1);
        (f, old)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn note_fonts_are_capped_and_the_least_used_goes_first() {
        let mut f = Faces::new(2);
        let k = |n: u16| (n, 16, 400, 0);
        assert_eq!(f.get(k(0), true, || 0), (0, None));
        assert_eq!((f.get(k(1), false, || 1), f.get(k(2), false, || 2)), ((1, None), (2, None)));
        assert_eq!(f.get(k(1), false, || 9), (1, None), "a font in use is reused");
        assert_eq!(f.get(k(3), false, || 3), (3, Some(2)), "the least recently used note font is freed");
        assert_eq!(f.get(k(0), true, || 9), (0, None), "interface fonts are never freed");
        (4..20).for_each(|n| _ = f.get(k(n), false, || n));
        assert_eq!(f.recent.len(), 2);
        let mut g = Faces::new(1);
        g.get(k(7), false, || 7);
        assert_eq!(g.get(k(7), true, || 9), (7, None));
        assert_eq!(
            (g.get(k(8), false, || 8), g.get(k(9), false, || 9)),
            ((8, None), (9, Some(8))),
            "an interface font a note made first is never freed"
        );
    }
}
