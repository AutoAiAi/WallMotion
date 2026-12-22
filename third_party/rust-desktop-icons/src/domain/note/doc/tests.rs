use super::*;
use crate::domain::note::fonts;

fn styled(text: &str, s: Style) -> Line {
    Line { block: Block::Text, text: text.chars().collect(), styles: vec![s; text.chars().count()] }
}

#[test]
fn plain_text_stays_plain() {
    let d = Doc::parse("Courses\nPain");
    assert_eq!((d.lines.len(), d.plain(), d.text()), (2, "Courses\nPain".into(), "Courses\nPain".into()));
    assert!(d.lines.iter().all(|l| l.block == Block::Text && l.styles.iter().all(|s| *s == Style::default())));
    assert!(Doc::parse("").is_empty() && Doc::default().is_empty() && !Doc::parse("- ").is_empty());
    assert_eq!(Doc::parse("a\tb").plain(), "a    b");
}

#[test]
fn blocks_and_styles_survive_a_round_trip() {
    let bold = Style { bold: true, ..Style::default() };
    let mix = Style { italic: true, underline: true, color: Some(0x2311E8), ..Style::default() };
    let mut first = styled("Hello ", Style::default());
    let tail = styled("world", bold);
    first.text.extend(tail.text);
    first.styles.extend(tail.styles);
    let doc = Doc {
        lines: vec![
            Line { block: Block::Title, ..styled("Title", Style::default()) },
            first,
            Line { block: Block::Task(true), ..styled("done", mix) },
            Line { block: Block::Number, ..styled("one", Style::default()) },
            Line { block: Block::Number, ..styled("two", Style::default()) },
            Line { block: Block::Bullet, ..Line::default() },
            styled("# not a title, 1. nor a list * _ \\ {x} {note|a|12}", Style::default()),
            styled("1. plain", Style::default()),
        ],
        ..Doc::default()
    };
    let text = doc.text();
    assert!(text.starts_with("# Title\nHello **world**\n[x] ") && text.contains("2. two"), "{text}");
    assert_eq!(Doc::parse(&text), doc);
    assert_eq!(doc.numbers(), vec![0, 0, 0, 1, 2, 0, 0, 0]);
}

#[test]
fn fonts_and_sizes_are_kept_per_run_and_for_the_whole_note() {
    let ink = Style { font: Some(fonts::id("Ink Free")), size: Some(20), ..Style::default() };
    let mut l = styled("a", Style::default());
    l.text.push('b');
    l.styles.push(ink);
    let doc =
        Doc { lines: vec![l, styled("c", Style { size: Some(9), ..Style::default() })], font: Some(fonts::id("Georgia")), size: Some(14) };
    let text = doc.text();
    assert_eq!(text, "{note|Georgia|14}\na{f|Ink Free}{s|20}b{/f}{/s}\n{s|9}c{/s}");
    assert_eq!(Doc::parse(&text), doc);
    let empty = Doc { size: Some(12), ..Doc::default() };
    assert_eq!((empty.text(), Doc::parse("{note||12}"), Doc::parse(&empty.text())), ("{note||12}\n".into(), empty.clone(), empty));
    let odd = Doc::parse("{note|x|999}\n{f|}a{s|200}b{s|7}c");
    assert_eq!((odd.font, odd.size, odd.plain()), (Some(fonts::id("x")), None, "{f|}a{s|200}bc".into()));
    assert_eq!(odd.lines[0].styles.last().and_then(|s| s.size), Some(7));
    assert_eq!(Doc::parse("{note||}").plain(), "{note||}");
}

#[test]
fn markup_typed_by_hand_is_read() {
    let d = Doc::parse("## Sub\n[ ] *a*b\n12. x\n{#0000ff}red{/} z\n__u__ ***bi***");
    assert_eq!(
        d.lines.iter().map(|l| l.block).collect::<Vec<_>>(),
        [Block::Subtitle, Block::Task(false), Block::Number, Block::Text, Block::Text]
    );
    assert_eq!((d.lines[1].styles[0].italic, d.lines[1].styles[1].italic), (true, false));
    assert_eq!((d.lines[3].styles[0].color, d.lines[3].styles[4].color), (Some(0xFF), None));
    assert!(d.lines[4].styles[0].underline && d.lines[4].styles[2].bold && d.lines[4].styles[2].italic);
    assert_eq!(d.plain(), "Sub\nab\nx\nred z\nu bi");
    assert_eq!(Doc::parse("{#zzzzzz}").plain(), "{#zzzzzz}");
    assert_eq!(Doc::parse("1234567890. x").lines[0].block, Block::Text);
}

#[test]
fn runs_group_equal_styles() {
    let b = Style { bold: true, ..Style::default() };
    let mut l = styled("ab", Style::default());
    l.text.extend(['c', 'd']);
    l.styles.extend([b, b]);
    assert_eq!(l.runs(0, 4), vec![(0, 2, Style::default()), (2, 4, b)]);
    assert_eq!(l.runs(1, 3), vec![(1, 2, Style::default()), (2, 3, b)]);
    assert!(l.runs(3, 9).len() == 1 && Line::default().runs(0, 5).is_empty());
    assert_eq!((Block::Task(true).kind(), Block::Title.size(), Block::Bullet.listed()), (Block::Task(false), 1, true));
    assert_eq!((Block::Title.scaled(10), Block::Subtitle.scaled(10), Block::Bullet.scaled(10)), (16, 13, 10));
}
