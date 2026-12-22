#[cfg(test)]
use super::nav::OWN;
pub use super::nav::{GROUPS, Nav, PAGES, allowed, breaks, current, sidebar};
use super::rows::{Act, Ctl, ITEM, Row, adapt_label, framed, header, note, row, speed_label, title, total};
use crate::{
    app::App,
    domain::{Fence, Look, Spot, hotkey::Slot, icons, short::Entry},
    i18n::{self, T},
    layered::glyph as g,
    prefs,
};

const LOOK: usize = 1;
const FENCES: usize = 4;

fn capturing(a: &App) -> Option<Slot> {
    a.panel.as_ref().and_then(|p| p.capture)
}

fn key_row(a: &App, s: Slot) -> Row {
    let label = a.cfg.key(s).map_or_else(|| a.t(T::None).to_string(), |k| k.label());
    let value = match capturing(a) {
        Some(c) if c == s => "…".into(),
        _ if crate::visibility::hotkeys::failed(s) => format!("⚠ {label}"),
        _ => label,
    };
    let (name, desc, glyph) = super::rows::slot(s);
    let reset = (a.cfg.key(s) != s.default_key()).then_some(Act::ResetKey(s));
    Row { reset, ..row(a.t(name), Ctl::Value(value), Act::Key(s), glyph).about(a.t(desc)) }
}

fn rules(a: &App) -> Vec<Row> {
    let c = &a.cfg;
    let mut rows = vec![
        row(a.t(T::AutoSort), Ctl::Toggle(c.auto_sort), Act::AutoSort, g::SYNC).about(a.t(T::DAutoSort)),
        row(a.t(T::SortNow), Ctl::Button, Act::SortNow, g::SORT).about(a.t(T::DSortNow)),
        header(a.t(T::RulesByType)),
    ];
    for (f, t, place) in c.targets() {
        let kinds: Vec<&str> = c.tab(f, t).map_or(vec![], |t| t.kinds.iter().map(|k| a.t(i18n::kind(*k))).collect());
        let value = if kinds.is_empty() { a.t(T::None).into() } else { kinds.join(", ") };
        rows.push(row(&place, Ctl::Value(value), Act::Rule(f, t), g::FOLDER).about(a.t(T::DRule)));
    }
    rows.push(header(a.t(T::RulesByName)));
    for (i, r) in c.name_rules.iter().enumerate() {
        rows.push(row(&r.pattern, Ctl::Value(format!("→ {}", c.place_name(r.fence, r.tab))), Act::NameRule(i), g::RENAME));
    }
    rows.push(row(a.t(T::AddNameRule), Ctl::Button, Act::AddNameRule, g::ADD).about(a.t(T::DNameRule)));
    rows.push(header(a.t(T::RulesByAge)));
    for (f, t, e) in c.expiring() {
        let label = format!("{} · {}", c.place_name(f, t), a.t(T::OlderThan).replace("{}", &e.days.to_string()));
        rows.push(row(&label, Ctl::Value(format!("→ {}", c.place_name(e.fence, e.tab))), Act::AgeRule(f, t), g::SPEED));
    }
    rows.push(row(a.t(T::AddAgeRule), Ctl::Button, Act::AddAgeRule, g::ADD).about(a.t(T::DAgeRule)));
    rows
}

pub fn target(a: &App) -> Option<&Fence> {
    a.panel.as_ref()?.fence.and_then(|id| a.cfg.fence(id))
}

pub fn name(f: &Fence) -> String {
    f.tabs.iter().map(|t| t.title.as_str()).collect::<Vec<_>>().join(", ")
}

fn corner(a: &App, l: &Look, at: Spot, name: T) -> Row {
    row(a.t(name), Ctl::Value(l.corner_at(at).label(a.t(T::CornerSquare))), Act::Corner(at), g::CORNER)
}

fn fenced(a: &App, f: &Fence, page: usize, rows: Vec<Row>) -> Vec<Row> {
    let only = a.t(T::FenceOnly).replace("{}", &name(f));
    let mut out: Vec<Row> = rows
        .into_iter()
        .filter(|r| !r.act.is_some_and(Act::global) && r.label != a.t(T::SnapHint))
        .map(|r| match (&r.ctl, r.act.and_then(Act::field).filter(|x| a.cfg.own(f.id, *x))) {
            (Ctl::Note, _) => note(&only),
            (_, Some(x)) if !matches!(r.act, Some(Act::Corner(_))) => Row { reset: Some(Act::Unset(x)), ..r },
            _ => r,
        })
        .collect();
    if page == FENCES {
        out.push(header(a.t(T::GLock)));
        out.push(row(a.t(T::Lock), Ctl::Toggle(f.locked), Act::Lock, g::LOCK));
        if f.holds_items() {
            out.push(row(a.t(T::LockItems), Ctl::Toggle(f.lock_items), Act::LockItems, g::LOCK).about(a.t(T::DLockItems)));
        }
    }
    if page == LOOK && f.customized() {
        out.push(header(""));
        out.push(row(a.t(T::ResetDefault), Ctl::Button, Act::ResetFence, g::REFRESH).about(a.t(T::DResetFence)));
    }
    tidy(out)
}

fn tidy(rows: Vec<Row>) -> Vec<Row> {
    let keep: Vec<bool> = (0..rows.len())
        .map(|i| rows[i].ctl != Ctl::Header || rows[i + 1..].iter().take_while(|r| r.ctl != Ctl::Header).any(framed))
        .collect();
    rows.into_iter().zip(keep).filter_map(|(r, k)| k.then_some(r)).collect()
}

fn menu_page(a: &App) -> Vec<Row> {
    let s = &a.cfg.short;
    let shown = Entry::ALL.iter().filter(|e| s.shows(**e, false)).count();
    vec![
        row(a.t(T::ShortMenu), Ctl::Toggle(s.on), Act::Short, g::LABEL).about(a.t(T::DShortMenu)),
        row(a.t(T::ShortEntries), Ctl::Value(format!("{shown}/{}", Entry::ALL.len())), Act::ShortEntries, g::CHECK)
            .about(a.t(T::DShortEntries)),
        row(a.t(T::ShortPins), Ctl::Value(s.pins.len().to_string()), Act::ShortPins, g::ADD).about(a.t(T::DShortPins)),
    ]
}

pub fn build(a: &App, page: usize) -> Vec<Row> {
    let fence = target(a);
    let (c, l) = (&a.cfg, fence.map_or(&a.cfg.look, |f| &f.look));
    let pages = allowed(a);
    let page = if pages.contains(&page) { page } else { pages[0] };
    let mut rows = vec![title(a.t(PAGES[page].0))];
    rows.extend(match page {
        0 => vec![
            row(a.t(T::Language), Ctl::Value(prefs::lang_name(a).into()), Act::Lang, g::GLOBE).about(a.t(T::DLanguage)),
            row(a.t(T::Autostart), Ctl::Toggle(c.autostart), Act::Autostart, g::POWER).about(a.t(T::DAutostart)),
            header(a.t(T::Updates)),
            row(a.t(T::AutoUpdate), Ctl::Toggle(c.auto_update), Act::AutoUpdate, g::DOWNLOAD).about(a.t(T::DAutoUpdate)),
            row(a.t(T::CheckUpdates), Ctl::Value(format!("v{}", env!("CARGO_PKG_VERSION"))), Act::Check, g::REFRESH).about(a.t(T::DCheck)),
            header(a.t(T::Backup)),
            row(a.t(T::Export), Ctl::Button, Act::Export, g::DOWNLOAD).about(a.t(T::DExport)),
            row(a.t(T::Import), Ctl::Button, Act::Import, g::FOLDER).about(a.t(T::DImport)),
        ],
        1 => vec![
            note(a.t(T::LookNote)),
            header(a.t(T::GStyle)),
            row(a.t(T::Style), Ctl::Value(a.t(i18n::style(l.glass)).into()), Act::Glass, g::TINT).about(a.t(T::DStyle)),
            row(a.t(T::Theme), Ctl::Value(a.t(i18n::theme(c.theme)).into()), Act::Theme, g::COLOR).about(a.t(T::DTheme)),
            row(a.t(T::Color), Ctl::Swatch(Some(l.color)), Act::Color, g::COLOR).about(a.t(T::DColor)),
            row(a.t(T::Wallpaper), Ctl::Toggle(l.wallpaper), Act::Wallpaper, g::PICTURE).about(a.t(T::DWallpaper)),
            header(a.t(T::GTransparency)),
            row(a.t(T::Opacity), Ctl::Value(Look::label(l.percent())), Act::Opacity, g::OPACITY).about(a.t(T::DOpacity)),
            row(a.t(T::Chameleon), Ctl::Toggle(l.chameleon), Act::Chameleon, g::EYE).about(a.t(T::DChameleon)),
            header(a.t(T::GShape)),
            row(
                a.t(T::Corners),
                Ctl::Value(l.uniform().map_or(a.t(T::CornersMixed).into(), |c| c.label(a.t(T::CornerSquare)))),
                Act::Corners,
                g::CORNER,
            )
            .about(a.t(T::DCorners)),
            corner(a, l, Spot::TopLeft, T::CornerTopLeft),
            corner(a, l, Spot::TopRight, T::CornerTopRight),
            corner(a, l, Spot::BottomLeft, T::CornerBottomLeft),
            corner(a, l, Spot::BottomRight, T::CornerBottomRight),
            header(""),
            row(a.t(T::ApplyAll), Ctl::Button, Act::ApplyAll, g::CHECK).about(a.t(T::DApplyAll)),
        ],
        2 => vec![
            note(a.t(T::LookNote)),
            row(a.t(T::IconSize), Ctl::Value(icons::label(l.icon)), Act::IconSize, g::SIZE).about(a.t(T::DIconSize)),
            row(a.t(T::Spacing), Ctl::Value(a.t(i18n::spacing(l.spacing)).into()), Act::Spacing, g::HEIGHT).about(a.t(T::DSpacing)),
            row(a.t(T::Align), Ctl::Value(a.t(i18n::align(l.align)).into()), Act::Align, g::ALIGN).about(a.t(T::DAlign)),
            header(a.t(T::ViewMode)),
            row(a.t(T::Tint), Ctl::Swatch(l.tint), Act::Tint, g::TINT).about(a.t(T::DTint)),
            row(a.t(T::Thumbs), Ctl::Toggle(l.thumbs), Act::Thumbs, g::IMAGE).about(a.t(T::DThumbs)),
            row(a.t(T::ListView), Ctl::Toggle(l.list), Act::List, g::ALIGN).about(a.t(T::DListView)),
            header(a.t(T::Names)),
            row(a.t(T::Labels), Ctl::Toggle(l.labels), Act::Labels, g::LABEL).about(a.t(T::DLabels)),
            row(a.t(T::LabelSize), Ctl::Value(a.t(i18n::label_size(l.label_size)).into()), Act::LabelSize, g::RENAME)
                .about(a.t(T::DLabelSize)),
            row(a.t(T::LabelColor), Ctl::Swatch(l.label_color), Act::LabelColor, g::COLOR).about(a.t(T::DLabelColor)),
        ],
        3 => vec![
            note(a.t(T::LookNote)),
            header(a.t(T::GTitle)),
            row(a.t(T::TitleAlign), Ctl::Value(a.t(i18n::align(l.title_align)).into()), Act::TitleAlign, g::ALIGN)
                .about(a.t(T::DTitleAlign)),
            row(a.t(T::TitleSize), Ctl::Value(a.t(i18n::label_size(l.title_size)).into()), Act::TitleSize, g::FONT)
                .about(a.t(T::DTitleSize)),
            header(a.t(T::GBar)),
            row(a.t(T::BarColor), Ctl::Swatch(l.bar_color), Act::BarColor, g::COLOR).about(a.t(T::DBarColor)),
            row(a.t(T::BarHover), Ctl::Toggle(l.bar_hover), Act::BarHover, g::HIDE).about(a.t(T::DBarHover)),
            row(a.t(T::Borderless), Ctl::Toggle(l.borderless), Act::Borderless, g::FULL).about(a.t(T::DBorderless)),
        ],
        4 => vec![
            note(a.t(T::LookNote)),
            header(a.t(T::GSizeMotion)),
            row(a.t(T::AutoHeight), Ctl::Toggle(l.auto_height), Act::AutoHeight, g::HEIGHT).about(a.t(T::DAutoHeight)),
            row(a.t(T::RollSpeed), Ctl::Value(speed_label(a, c.roll_ms)), Act::Speed, g::SPEED).about(a.t(T::DRollSpeed)),
            note(a.t(T::SnapHint)),
        ],
        5 => vec![
            note(a.t(T::LookNote)),
            row(a.t(T::OpenItems), Ctl::Value(a.t(i18n::click(l.click)).into()), Act::Click, g::MOUSE).about(a.t(T::DOpenItems)),
            header(a.t(T::KFolders)),
            row(a.t(T::Browse), Ctl::Toggle(l.browse), Act::Browse, g::FOLDER).about(a.t(T::DBrowse)),
            row(a.t(T::Home), Ctl::Toggle(l.home), Act::Home, g::UNDO).about(a.t(T::DHome)),
            header(a.t(T::Search).trim_end_matches('…')),
            row(a.t(T::TypeFilter), Ctl::Toggle(c.type_filter), Act::TypeFilter, g::SEARCH).about(a.t(T::DTypeFilter)),
        ],
        6 => menu_page(a),
        7 => vec![
            header(a.t(T::GFiles)),
            row(a.t(T::KeepOnDesktop), Ctl::Toggle(c.keep_on_desktop), Act::KeepOnDesktop, g::FOLDER).about(a.t(T::DKeep)),
            header(a.t(T::GScreens)),
            row(a.t(T::ScreenChange), Ctl::Value(adapt_label(a, c.screen_adapt).into()), Act::Screens, g::PC).about(a.t(T::DScreens)),
            header(a.t(T::GHide)),
            row(a.t(T::DblClickHide), Ctl::Toggle(c.dblclick_hide), Act::DblClick, g::HIDE).about(a.t(T::DDblClick)),
            row(a.t(T::HideDesktop), Ctl::Toggle(c.hide_desktop), Act::HideDesktop, g::HIDE).about(a.t(T::DHideDesktop)),
        ],
        8 => rules(a),
        9 => Slot::ALL.iter().map(|s| key_row(a, *s)).chain(capturing(a).map(|_| note(a.t(T::PressKeys)))).collect(),
        _ => {
            let p = c.privacy;
            vec![
                row(a.t(T::PrivacyOn), Ctl::Toggle(p.on), Act::Privacy, g::HIDE).about(a.t(T::DPrivacy)),
                header(a.t(T::GMask)),
                row(a.t(T::PrivNames), Ctl::Toggle(p.names), Act::PrivNames, g::LABEL).about(a.t(T::DPrivNames)),
                row(a.t(T::PrivIcons), Ctl::Toggle(p.icons), Act::PrivIcons, g::IMAGE).about(a.t(T::DPrivIcons)),
                row(a.t(T::PrivTitles), Ctl::Toggle(p.titles), Act::PrivTitles, g::TAB).about(a.t(T::DPrivTitles)),
                row(a.t(T::Reveal), Ctl::Value(a.t(i18n::reveal(p.reveal)).into()), Act::Reveal, g::EYE).about(a.t(T::DReveal)),
            ]
        }
    });
    match fence {
        Some(f) => fenced(a, f, page, rows),
        None => rows,
    }
}

pub fn tallest(a: &mut App) -> i32 {
    let side = sidebar(a).len() as i32 * ITEM;
    allowed(a).into_iter().map(|p| total(&super::rows::fitted(a, p))).max().unwrap_or(0).max(side)
}

#[cfg(test)]
#[path = "pages_tests.rs"]
mod tests;
