use crate::{i18n::T, layered::glyph as g, message};

pub fn filter(current: &str) -> Option<String> {
    let t =
        crate::app::with(|a| [T::FilterFiles, T::FilterExplain, T::FilterActive, T::FilterNone, T::FilterAdd].map(|t| a.t(t).to_string()))?;
    let title = t[0].trim_end_matches(['…', '.']);
    message::input(message::Input {
        title,
        text: &t[1],
        glyph: g::FILTER,
        initial: current,
        label: Some(&t[4]),
        list: Some((&t[2], &t[3])),
    })
}

pub fn pattern(current: &str) -> Option<String> {
    ask([T::NamePattern, T::PatternExplain], g::FILTER, current)
}

pub fn layout_name(current: &str) -> Option<String> {
    ask([T::RenameLayout, T::LayoutName], g::RENAME, current)
}

fn ask(keys: [T; 2], glyph: char, current: &str) -> Option<String> {
    let [title, text] = crate::app::with(|a| keys.map(|t| a.t(t).to_string()))?;
    let input = message::Input { title: &title, text: &text, glyph, initial: current, label: None, list: None };
    message::input(input).map(|t| t.trim().to_string()).filter(|t| !t.is_empty())
}
