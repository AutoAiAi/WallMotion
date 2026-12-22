use crate::{
    app::App,
    domain::{Spot, hotkey::Slot, inherit::Field, screens::Adapt},
    i18n::T,
    layered::glyph as g,
};

pub const TOP: i32 = crate::layered::chrome::TOP;
pub const SIDE: i32 = 190;
pub const WIDTH: i32 = SIDE + 720;
pub const HEIGHT: i32 = 600;

pub use super::layout::{
    CARD_END, CARD_X, CHIP_PAD, CHIP_TEXT, CTL_W, ITEM, LINK_X, NOTE_GAP, SECOND_LINE, cards, framed, hit, layout, link, on_reset,
    sidebar_at, total,
};

pub use super::pages::{GROUPS, Nav, PAGES, breaks, build, current, name, sidebar, tallest, target};

thread_local! {
    static SIZES: std::cell::RefCell<std::collections::HashMap<(isize, i32, String), i32>> = Default::default();
}

pub(super) fn sized(font: windows::Win32::Graphics::Gdi::HFONT, width: Option<i32>, text: &str) -> i32 {
    use windows::Win32::Graphics::Gdi::{DT_LEFT, DT_WORDBREAK};
    let k = (font.0 as isize, width.unwrap_or(-1), text.to_string());
    if let Some(v) = SIZES.with_borrow(|m| m.get(&k).copied()) {
        return v;
    }
    crate::perf::mark("settings.measure", 0, 0.);
    let wide: Vec<u16> = text.encode_utf16().collect();
    let v = match width {
        Some(w) => crate::layered::measure(font, &wide, w, DT_LEFT | DT_WORDBREAK),
        None => crate::layered::line_width(font, &wide),
    };
    SIZES.with_borrow_mut(|m| {
        if m.len() > 4096 {
            m.clear();
        }
        m.insert(k, v);
    });
    v
}

pub fn fitted(a: &mut App, page: usize) -> Vec<Row> {
    let dpi = a.panel.as_ref().map_or(96, |p| crate::win::scale(p.hwnd, 96));
    fitted_at(a, page, dpi)
}

pub fn fitted_at(a: &mut App, page: usize, dpi: i32) -> Vec<Row> {
    use windows::Win32::Graphics::Gdi::{FW_NORMAL, FW_SEMIBOLD};
    let s = |v: i32| v * dpi / 96;
    let back = |v: i32| (v * 96 + dpi - 1) / dpi;
    let (small, normal, pill, chip) =
        (a.font(s(12), FW_NORMAL.0), a.font(s(13), FW_NORMAL.0), a.font(s(12), FW_SEMIBOLD.0), a.font(s(13), FW_SEMIBOLD.0));
    let width = a.panel.as_ref().map_or(WIDTH, |p| p.width);
    let mut rows = build(a, page);
    for r in &mut rows {
        r.ctl_w = match &r.ctl {
            Ctl::Value(v) => back(sized(chip, None, v)).min(CHIP_TEXT) + CHIP_PAD + 12,
            Ctl::Toggle(_) | Ctl::Swatch(_) => CTL_W,
            _ => 0,
        };
        let (font, text) = if r.ctl == Ctl::Note { (normal, &r.label) } else { (small, &r.desc) };
        r.text_h = back(sized(font, Some(s(super::layout::text_w(r, width) - 8)), text));
        if let Some(act) = r.reset {
            r.link = format!("↺ {}", a.t(if matches!(act, Act::Unset(_)) { T::UseAll } else { T::ResetDefault }));
            r.link_w = back(sized(pill, None, &r.link));
        }
    }
    rows
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Act {
    Color,
    Opacity,
    IconSize,
    Tint,
    Labels,
    LabelSize,
    LabelColor,
    Spacing,
    Corners,
    Corner(Spot),
    Align,
    Browse,
    Click,
    Home,
    Thumbs,
    List,
    Wallpaper,
    Glass,
    TitleAlign,
    TitleSize,
    BarColor,
    BarHover,
    Borderless,
    Chameleon,
    AutoHeight,
    Speed,
    KeepOnDesktop,
    Screens,
    DblClick,
    HideDesktop,
    Key(Slot),
    ResetKey(Slot),
    ApplyAll,
    AutoSort,
    Rule(u64, u64),
    SortNow,
    NameRule(usize),
    AddNameRule,
    AgeRule(u64, u64),
    AddAgeRule,
    Export,
    Import,
    Lang,
    Theme,
    Privacy,
    PrivNames,
    PrivIcons,
    PrivTitles,
    Reveal,
    Autostart,
    AutoUpdate,
    Check,
    TypeFilter,
    Short,
    ShortEntries,
    ShortPins,
    Unset(Field),
    ResetFence,
    Lock,
    LockItems,
}

impl Act {
    pub fn field(self) -> Option<Field> {
        use Act::*;
        Some(match self {
            Color => Field::Color,
            Opacity => Field::Alpha,
            IconSize => Field::Icon,
            Tint => Field::Tint,
            Labels => Field::Labels,
            LabelSize => Field::LabelSize,
            LabelColor => Field::LabelColor,
            Spacing => Field::Spacing,
            Corners | Corner(_) => Field::Corner,
            Align => Field::Align,
            Browse => Field::Browse,
            Click => Field::Click,
            Home => Field::Home,
            Thumbs => Field::Thumbs,
            List => Field::List,
            Wallpaper => Field::Wallpaper,
            Glass => Field::Glass,
            TitleAlign => Field::TitleAlign,
            TitleSize => Field::TitleSize,
            BarColor => Field::BarColor,
            BarHover => Field::BarHover,
            Borderless => Field::Borderless,
            Chameleon => Field::Chameleon,
            AutoHeight => Field::AutoHeight,
            _ => return None,
        })
    }

    pub fn global(self) -> bool {
        matches!(self, Act::Theme | Act::Speed | Act::ApplyAll | Act::List | Act::TypeFilter)
    }
}

#[derive(Clone, Debug, PartialEq)]
pub enum Ctl {
    Title,
    Header,
    Toggle(bool),
    Value(String),
    Swatch(Option<u32>),
    Button,
    Note,
}

#[derive(Clone, Debug, PartialEq)]
pub struct Row {
    pub label: String,
    pub ctl: Ctl,
    pub act: Option<Act>,
    pub glyph: char,
    pub desc: String,
    pub reset: Option<Act>,
    pub text_h: i32,
    pub link: String,
    pub link_w: i32,
    pub ctl_w: i32,
}

impl Row {
    pub(super) fn about(self, desc: &str) -> Row {
        Row { desc: desc.into(), ..self }
    }
}

fn plain(label: &str, ctl: Ctl, act: Option<Act>, glyph: char) -> Row {
    Row {
        label: label.trim_end_matches('…').into(),
        ctl,
        act,
        glyph,
        desc: String::new(),
        reset: None,
        text_h: 0,
        link: String::new(),
        link_w: 0,
        ctl_w: 0,
    }
}

pub(super) fn row(label: &str, ctl: Ctl, act: Act, glyph: char) -> Row {
    plain(label, ctl, Some(act), glyph)
}

pub(super) fn title(label: &str) -> Row {
    plain(label, Ctl::Title, None, ' ')
}

pub(super) fn header(label: &str) -> Row {
    plain(label, Ctl::Header, None, ' ')
}

pub(super) fn note(label: &str) -> Row {
    plain(label, Ctl::Note, None, g::INFO)
}

pub fn speed_label(a: &App, ms: u32) -> String {
    if ms == 0 { a.t(T::Instant).into() } else { format!("{ms} ms") }
}

pub fn adapt_label(a: &App, m: Adapt) -> &'static str {
    a.t(match m {
        Adapt::Keep => T::ScreenKeep,
        Adapt::Scale => T::ScreenScale,
        Adapt::Remember => T::ScreenRemember,
    })
}

pub(super) fn slot(s: Slot) -> (T, T, char) {
    let (desc, glyph) = match s {
        Slot::Peek => (T::DPeekKey, g::KEYBOARD),
        Slot::Search => (T::DSearchKey, g::SEARCH),
        Slot::HideAll => (T::DHideKey, g::HIDE),
        Slot::NewFence => (T::DNewKey, g::ADD),
        Slot::Settings => (T::DSettingsKey, g::SETTINGS),
    };
    (crate::i18n::slot(s), desc, glyph)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_look_field_has_one_settings_row_action() {
        let acts = [
            Act::Color,
            Act::Opacity,
            Act::IconSize,
            Act::Tint,
            Act::Labels,
            Act::LabelSize,
            Act::LabelColor,
            Act::Spacing,
            Act::Corners,
            Act::Align,
            Act::Browse,
            Act::Click,
            Act::Home,
            Act::Thumbs,
            Act::List,
            Act::Wallpaper,
            Act::Glass,
            Act::TitleAlign,
            Act::TitleSize,
            Act::BarColor,
            Act::BarHover,
            Act::Borderless,
            Act::Chameleon,
            Act::AutoHeight,
        ];
        let fields: Vec<Field> = acts.iter().filter_map(|a| a.field()).collect();
        assert_eq!(fields.len(), Field::ALL.len());
        assert!(Field::ALL.iter().all(|f| fields.contains(f)));
        assert!([Act::Theme, Act::Lock, Act::Check, Act::ResetFence].iter().all(|a| a.field().is_none()));
        assert!(Act::List.global() && !Act::Color.global() && Act::Speed.global() && Act::TypeFilter.global());
    }
}
