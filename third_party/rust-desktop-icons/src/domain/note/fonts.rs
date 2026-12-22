use std::sync::Mutex;

pub const DEFAULT: &str = "Comic Sans MS";
pub const DEFAULT_PT: u8 = 12;
pub const FALLBACK: &str = "Segoe UI";
pub const RECOMMENDED: [&str; 9] =
    [DEFAULT, "Bahnschrift", FALLBACK, "Sitka Text", "Georgia", "Candara", "Consolas", "Segoe Print", "Ink Free"];
pub const SIZES: [u8; 14] = [8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 36, 48, 72];
pub const MIN_PT: u8 = 6;
pub const MAX_PT: u8 = 96;

static NAMES: Mutex<Vec<String>> = Mutex::new(vec![]);

pub fn id(name: &str) -> u16 {
    let mut names = NAMES.lock().unwrap_or_else(|e| e.into_inner());
    match names.iter().position(|n| n == name) {
        Some(i) => i as u16,
        None => {
            names.push(name.to_string());
            (names.len() - 1) as u16
        }
    }
}

pub fn name(id: u16) -> String {
    NAMES.lock().unwrap_or_else(|e| e.into_inner()).get(id as usize).cloned().unwrap_or_else(|| FALLBACK.into())
}

pub fn clean(name: &str) -> Option<String> {
    let n: String = name.chars().filter(|c| !c.is_control() && !matches!(c, '{' | '}' | '|' | '\\')).take(31).collect();
    let n = n.trim();
    (!n.is_empty()).then(|| n.to_string())
}

pub fn pt(px: i32) -> u8 {
    ((px * 3 + 2) / 4).clamp(MIN_PT as i32, MAX_PT as i32) as u8
}

pub fn px(pt: u8) -> i32 {
    (pt as i32 * 4 + 1) / 3
}

pub fn size(text: &str) -> Option<u8> {
    text.trim().parse::<u32>().ok().filter(|n| (MIN_PT as u32..=MAX_PT as u32).contains(n)).map(|n| n as u8)
}

pub fn menu(installed: &[String]) -> (Vec<String>, Vec<String>) {
    let mut all: Vec<String> = installed.iter().filter(|n| !n.starts_with('@')).filter_map(|n| clean(n)).collect();
    all.sort_by_key(|n| n.to_lowercase());
    all.dedup_by_key(|n| n.to_lowercase());
    let top = RECOMMENDED.iter().filter(|r| all.iter().any(|n| n.eq_ignore_ascii_case(r))).map(|r| r.to_string()).collect();
    (top, all)
}

pub fn seek(items: &[String], typed: &str, from: usize) -> Option<usize> {
    let typed = typed.to_lowercase();
    let hit = |i: &usize| items[*i].to_lowercase().starts_with(&typed);
    (from..items.len()).chain(0..from).find(hit)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_are_interned_once() {
        let (a, b) = (id("Georgia"), id("Consolas"));
        assert!(a != b && id("Georgia") == a);
        assert_eq!((name(a), name(b)), ("Georgia".into(), "Consolas".into()));
        assert_eq!(name(u16::MAX), FALLBACK);
    }

    #[test]
    fn the_menu_puts_recommended_fonts_first_then_every_font_sorted() {
        let installed: Vec<String> =
            ["Zapf", "@Vertical", "georgia", "Arial", "Georgia", "Bahnschrift", "Bad{name}"].map(String::from).into();
        let (top, all) = menu(&installed);
        assert_eq!(top, vec!["Bahnschrift", "Georgia"]);
        assert_eq!(all, vec!["Arial", "Badname", "Bahnschrift", "georgia", "Zapf"]);
        assert_eq!(seek(&all, "ba", 0), Some(1));
        assert_eq!(seek(&all, "BA", 2), Some(2));
        assert_eq!(seek(&all, "a", 3), Some(0));
        assert_eq!(seek(&all, "q", 0), None);
    }

    #[test]
    fn sizes_convert_between_points_and_pixels() {
        assert_eq!((pt(16), pt(12), pt(1), pt(999)), (12, 9, MIN_PT, MAX_PT));
        assert_eq!((px(12), px(9), px(72)), (16, 12, 96));
        assert_eq!((size(" 14 "), size("5"), size("97"), size("x")), (Some(14), None, None, None));
        assert_eq!(clean("  \u{7}  "), None);
        assert!(SIZES.iter().all(|s| (MIN_PT..=MAX_PT).contains(s)));
    }
}
