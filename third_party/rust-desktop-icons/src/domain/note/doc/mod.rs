mod markup;
#[cfg(test)]
mod tests;

#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug, Default)]
pub struct Style {
    pub bold: bool,
    pub italic: bool,
    pub underline: bool,
    pub color: Option<u32>,
    pub font: Option<u16>,
    pub size: Option<u8>,
}

#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug, Default)]
pub enum Block {
    #[default]
    Text,
    Title,
    Subtitle,
    Bullet,
    Number,
    Task(bool),
}

impl Block {
    pub fn listed(self) -> bool {
        matches!(self, Block::Bullet | Block::Number | Block::Task(_))
    }

    pub fn kind(self) -> Block {
        if let Block::Task(_) = self { Block::Task(false) } else { self }
    }

    pub fn size(self) -> usize {
        match self {
            Block::Title => 1,
            Block::Subtitle => 2,
            _ => 0,
        }
    }

    pub fn scaled(self, base: i32) -> i32 {
        match self {
            Block::Title => base * 16 / 10,
            Block::Subtitle => base * 13 / 10,
            _ => base,
        }
    }
}

#[derive(Clone, PartialEq, Eq, Hash, Debug, Default)]
pub struct Line {
    pub block: Block,
    pub text: Vec<char>,
    pub styles: Vec<Style>,
}

#[derive(Clone, PartialEq, Eq, Hash, Debug)]
pub struct Doc {
    pub lines: Vec<Line>,
    pub font: Option<u16>,
    pub size: Option<u8>,
}

impl Default for Doc {
    fn default() -> Self {
        Doc { lines: vec![Line::default()], font: None, size: None }
    }
}

impl Line {
    pub fn len(&self) -> usize {
        self.text.len()
    }

    pub fn is_empty(&self) -> bool {
        self.text.is_empty()
    }

    pub fn runs(&self, a: usize, b: usize) -> Vec<(usize, usize, Style)> {
        let mut out: Vec<(usize, usize, Style)> = vec![];
        for (i, &s) in self.styles.iter().enumerate().take(b.min(self.len())).skip(a) {
            match out.last_mut() {
                Some(r) if r.2 == s => r.1 = i + 1,
                _ => out.push((i, i + 1, s)),
            }
        }
        out
    }
}

impl Doc {
    pub fn numbers(&self) -> Vec<usize> {
        let mut n = 0;
        self.lines
            .iter()
            .map(|l| {
                n = if l.block == Block::Number { n + 1 } else { 0 };
                n
            })
            .collect()
    }

    #[cfg(test)]
    pub fn plain(&self) -> String {
        self.lines.iter().map(|l| l.text.iter().collect::<String>()).collect::<Vec<_>>().join("\n")
    }

    pub fn is_empty(&self) -> bool {
        self.lines.len() == 1 && self.lines[0].is_empty() && self.lines[0].block == Block::Text
    }
}
