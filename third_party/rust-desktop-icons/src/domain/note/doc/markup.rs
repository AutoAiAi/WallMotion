use super::{Block, Doc, Line, Style};
use crate::domain::note::fonts;

const HEAD: &str = "{note|";

enum Tag {
    Color(Option<u32>),
    Font(Option<u16>),
    Size(Option<u8>),
}

fn font(id: u16) -> String {
    fonts::clean(&fonts::name(id)).unwrap_or_else(|| fonts::FALLBACK.into())
}

impl Block {
    fn mark(self, n: usize) -> String {
        match self {
            Block::Text => String::new(),
            Block::Title => "# ".into(),
            Block::Subtitle => "## ".into(),
            Block::Bullet => "- ".into(),
            Block::Number => format!("{n}. "),
            Block::Task(false) => "[ ] ".into(),
            Block::Task(true) => "[x] ".into(),
        }
    }
}

impl Line {
    fn markup(&self, n: usize) -> String {
        let mut body = String::new();
        let mut cur = Style::default();
        for (&c, &s) in self.text.iter().zip(&self.styles) {
            toggles(&mut body, &mut cur, s);
            if matches!(c, '\\' | '*' | '_' | '{') {
                body.push('\\');
            }
            body.push(c);
        }
        toggles(&mut body, &mut cur, Style::default());
        if self.block == Block::Text && prefix(&body).0 != Block::Text {
            body.insert(0, '\\');
        }
        self.block.mark(n) + &body
    }
}

fn toggles(out: &mut String, cur: &mut Style, to: Style) {
    if cur.bold != to.bold {
        out.push_str("**");
    }
    if cur.italic != to.italic {
        out.push('*');
    }
    if cur.underline != to.underline {
        out.push_str("__");
    }
    if cur.color != to.color {
        out.push_str(&to.color.map_or("{/}".into(), |c| format!("{{#{c:06x}}}")));
    }
    if cur.font != to.font {
        out.push_str(&to.font.map_or("{/f}".into(), |f| format!("{{f|{}}}", font(f))));
    }
    if cur.size != to.size {
        out.push_str(&to.size.map_or("{/s}".into(), |s| format!("{{s|{s}}}")));
    }
    *cur = to;
}

fn prefix(s: &str) -> (Block, &str) {
    let marks = [("[ ] ", Block::Task(false)), ("[x] ", Block::Task(true)), ("[X] ", Block::Task(true))];
    let marks = marks.into_iter().chain([("## ", Block::Subtitle), ("# ", Block::Title), ("- ", Block::Bullet)]);
    if let Some((b, rest)) = marks.into_iter().find_map(|(p, b)| s.strip_prefix(p).map(|r| (b, r))) {
        return (b, rest);
    }
    let digits = s.bytes().take_while(u8::is_ascii_digit).count();
    match s[digits..].strip_prefix(". ") {
        Some(rest) if (1..10).contains(&digits) => (Block::Number, rest),
        _ => (Block::Text, s),
    }
}

fn tag(rest: &[char]) -> Option<(Tag, usize)> {
    let end = rest.iter().take(40).position(|&c| c == '}')?;
    let inner: String = rest[1..end].iter().collect();
    let t = match inner.as_str() {
        "/" => Tag::Color(None),
        "/f" => Tag::Font(None),
        "/s" => Tag::Size(None),
        _ if inner.len() == 7 && inner.starts_with('#') => Tag::Color(Some(u32::from_str_radix(&inner[1..], 16).ok()? & 0xFF_FFFF)),
        _ => match inner.split_once('|')? {
            ("f", name) => Tag::Font(Some(fonts::id(&fonts::clean(name)?))),
            ("s", pt) => Tag::Size(Some(fonts::size(pt)?)),
            _ => return None,
        },
    };
    Some((t, end + 1))
}

fn parse_line(raw: &str) -> Line {
    let (block, rest) = prefix(raw);
    let c: Vec<char> = rest.chars().collect();
    let (mut line, mut st, mut i) = (Line { block, ..Line::default() }, Style::default(), 0);
    let put = |l: &mut Line, ch: char, st: Style| {
        let n = if ch == '\t' { 4 } else { 1 };
        for _ in 0..n {
            l.text.push(if ch == '\t' { ' ' } else { ch });
            l.styles.push(st);
        }
    };
    while i < c.len() {
        let rest = &c[i..];
        let step = match rest {
            ['\\', ch, ..] => {
                put(&mut line, *ch, st);
                2
            }
            ['*', '*', ..] => {
                st.bold ^= true;
                2
            }
            ['*', ..] => {
                st.italic ^= true;
                1
            }
            ['_', '_', ..] => {
                st.underline ^= true;
                2
            }
            ['{', ..] if tag(rest).is_some() => {
                let Some((t, n)) = tag(rest) else { break };
                match t {
                    Tag::Color(c) => st.color = c,
                    Tag::Font(f) => st.font = f,
                    Tag::Size(s) => st.size = s,
                }
                n
            }
            [ch, ..] => {
                put(&mut line, *ch, st);
                1
            }
            [] => 1,
        };
        i += step;
    }
    line
}

fn header(first: &str) -> Option<(Option<u16>, Option<u8>)> {
    let (name, pt) = first.strip_prefix(HEAD)?.strip_suffix('}')?.split_once('|')?;
    Some((fonts::clean(name).map(|n| fonts::id(&n)), fonts::size(pt)))
}

impl Doc {
    pub fn parse(s: &str) -> Doc {
        let mut raw: Vec<&str> = s.split('\n').collect();
        let (font, size) = header(raw[0]).unwrap_or_default();
        if font.is_some() || size.is_some() {
            raw.remove(0);
        }
        let lines = if raw.is_empty() { vec![Line::default()] } else { raw.into_iter().map(parse_line).collect() };
        Doc { lines, font, size }
    }

    pub fn text(&self) -> String {
        let numbers = self.numbers();
        let body = self.lines.iter().zip(numbers).map(|(l, n)| l.markup(n)).collect::<Vec<_>>().join("\n");
        match (self.font, self.size) {
            (None, None) => body,
            (f, s) => format!("{HEAD}{}|{}}}\n{body}", f.map(font).unwrap_or_default(), s.map(|s| s.to_string()).unwrap_or_default()),
        }
    }
}
