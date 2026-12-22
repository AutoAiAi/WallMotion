use super::{Block, Editor, Style};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Flag {
    Bold,
    Italic,
    Underline,
}

impl Flag {
    pub fn get(self, s: &Style) -> bool {
        match self {
            Flag::Bold => s.bold,
            Flag::Italic => s.italic,
            Flag::Underline => s.underline,
        }
    }

    fn set(self, s: &mut Style, on: bool) {
        match self {
            Flag::Bold => s.bold = on,
            Flag::Italic => s.italic = on,
            Flag::Underline => s.underline = on,
        }
    }
}

impl Editor {
    fn restyle(&mut self, f: impl Fn(&mut Style)) -> bool {
        if !self.selecting() {
            let mut s = self.style();
            f(&mut s);
            self.pending = Some(s);
            return false;
        }
        self.on_selection(f)
    }

    fn on_selection(&mut self, f: impl Fn(&mut Style)) -> bool {
        let parts = self.parts(self.range());
        self.apply(false, |e| parts.into_iter().for_each(|(i, r)| e.doc.lines[i].styles[r].iter_mut().for_each(&f)))
    }

    pub fn toggle(&mut self, flag: Flag) -> bool {
        let all = match self.selecting() {
            true => self.parts(self.range()).into_iter().all(|(i, r)| self.doc.lines[i].styles[r].iter().all(|s| flag.get(s))),
            false => flag.get(&self.style()),
        };
        self.restyle(|s| flag.set(s, !all))
    }

    pub fn color(&mut self, c: Option<u32>) -> bool {
        self.restyle(|s| s.color = c)
    }

    fn uniform<T: PartialEq + Copy>(&self, f: impl Fn(&Style) -> T) -> Option<T> {
        if !self.selecting() {
            return Some(f(&self.style()));
        }
        let mut all =
            self.parts(self.range()).into_iter().flat_map(|(i, r)| self.doc.lines[i].styles[r].iter().map(&f).collect::<Vec<_>>());
        let first = all.next()?;
        all.all(|v| v == first).then_some(first)
    }

    pub fn font(&self) -> Option<Option<u16>> {
        self.uniform(|s| s.font)
    }

    pub fn size(&self) -> Option<Option<u8>> {
        self.uniform(|s| s.size)
    }

    fn everywhere(&mut self, run: impl Fn(&mut Style), whole: impl FnOnce(&mut Self)) -> bool {
        if self.selecting() {
            return self.on_selection(run);
        }
        self.apply(false, |e| {
            e.doc.lines.iter_mut().flat_map(|l| l.styles.iter_mut()).for_each(&run);
            e.pending.iter_mut().for_each(&run);
            whole(e);
        })
    }

    pub fn set_font(&mut self, f: u16) -> bool {
        match self.selecting() {
            true => self.everywhere(|s| s.font = Some(f), |_| {}),
            false => self.everywhere(|s| s.font = None, |e| e.doc.font = Some(f)),
        }
    }

    pub fn set_size(&mut self, pt: u8) -> bool {
        match self.selecting() {
            true => self.everywhere(|s| s.size = Some(pt), |_| {}),
            false => self.everywhere(|s| s.size = None, |e| e.doc.size = Some(pt)),
        }
    }

    pub fn set_block(&mut self, b: Block) -> bool {
        let (a, z) = self.range();
        let on = !(a.line..=z.line).all(|i| self.doc.lines[i].block.kind() == b.kind());
        self.apply(false, |e| (a.line..=z.line).for_each(|i| e.doc.lines[i].block = if on { b } else { Block::Text }))
    }

    pub fn check(&mut self, line: usize) -> bool {
        let Some(Block::Task(done)) = self.doc.lines.get(line).map(|l| l.block) else { return false };
        self.apply(false, |e| e.doc.lines[line].block = Block::Task(!done))
    }
}
