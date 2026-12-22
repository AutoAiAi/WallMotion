use super::{Config, Fence, Kind, Sort, inherit::Field, system::Sys};
use std::path::Path;

pub(super) const FIXTURES: [(&str, &str); 10] = [
    ("0.1.0", include_str!("fixtures/v0.1.0.json")),
    ("0.7.0", include_str!("fixtures/v0.7.0.json")),
    ("0.7.14", include_str!("fixtures/v0.7.14.json")),
    ("0.8.1", include_str!("fixtures/v0.8.1.json")),
    ("0.9.4", include_str!("fixtures/v0.9.4.json")),
    ("1.1.0", include_str!("fixtures/v1.1.0.json")),
    ("1.2.0", include_str!("fixtures/v1.2.0.json")),
    ("1.3.0", include_str!("fixtures/v1.3.0.json")),
    ("1.5.0", include_str!("fixtures/v1.5.0.json")),
    ("1.6.0", include_str!("fixtures/v1.6.0.json")),
];

fn load(v: &str) -> Config {
    let json = FIXTURES.iter().find(|(n, _)| *n == v).unwrap().1;
    Config::parse(json.as_bytes()).unwrap_or_else(|e| panic!("{v}: {e}")).sanitized()
}

fn fence(c: &Config, id: u64) -> &Fence {
    c.fence(id).unwrap()
}

fn custom(f: &Fence) -> Vec<Field> {
    f.custom.clone().unwrap_or_default()
}

#[test]
fn every_released_config_loads_and_stays_stable() {
    for (v, _) in FIXTURES {
        let c = load(v);
        assert!(!c.fences.is_empty(), "{v}");
        let again = Config::parse(&serde_json::to_vec(&c).unwrap()).unwrap().sanitized();
        assert_eq!(again, c, "{v}: saving then loading changes the config");
        assert_eq!(c.clone().sanitized(), c, "{v}: sanitizing twice changes the config");
        for f in &c.fences {
            assert!(f.tab < f.tabs.len() && f.tabs.iter().all(|t| t.id > 0) && f.title.is_empty(), "{v}");
        }
    }
}

#[test]
fn v0_1_titles_colors_and_choices_survive() {
    let c = load("0.1.0");
    assert_eq!((c.lang.as_deref(), c.autostart, c.auto_update), (Some("fr"), false, true));
    let f = fence(&c, 1);
    assert_eq!((f.x, f.y, f.w, f.h, f.rolled), (40, 60, 420, 260, true));
    assert_eq!((f.active().title.as_str(), f.look.color, f.look.alpha), ("Jeux", 1315860, 200));
    assert_eq!(custom(f), vec![Field::Color, Field::Alpha]);
    assert_eq!((fence(&c, 2).active().title.as_str(), custom(fence(&c, 2))), ("Documents", vec![]));
}

#[test]
fn v0_7_look_tabs_and_portals_survive() {
    let c = load("0.7.0");
    assert_eq!((c.lang.as_deref(), c.auto_update, c.auto_sort), (Some("de"), false, false));
    assert_eq!((c.look.color, c.look.alpha, c.look.icon, c.look.tint, c.look.chameleon), (2105376, 230, 64, Some(16711680), true));
    let f = fence(&c, 4);
    assert_eq!((f.tab, f.tabs.len(), custom(f)), (1, 2, vec![]));
    assert_eq!(f.tabs[0].kinds, vec![Kind::Games, Kind::Apps]);
    assert_eq!(f.tabs[1].portal.as_deref(), Some(Path::new("D:\\Downloads")));
    assert_eq!(f.look, c.look);
    let c = load("0.7.14");
    let f = fence(&c, 1);
    assert_eq!((f.locked, f.look.color, f.look.icon, f.look.auto_height), (true, 255, 32, false));
    assert_eq!(custom(f), vec![Field::Color, Field::Icon, Field::AutoHeight]);
    assert_eq!((f.tabs[0].sort, f.tabs[0].order.clone()), (Sort::Custom, vec!["b.txt".to_string(), "a.txt".to_string()]));
    assert_eq!((f.tabs[0].system.clone(), f.tabs[1].system.clone()), (vec![Sys::RecycleBin], vec![]));
    assert_eq!((f.tabs[1].sort, f.tabs[1].kinds.clone()), (Sort::Date, vec![Kind::Images, Kind::Videos]));
    assert_eq!(c.version.as_deref(), Some("0.7.14"));
}

#[test]
fn v0_8_and_v0_9_desktop_state_survives() {
    let c = load("0.8.1");
    assert_eq!((c.keep_on_desktop, c.desk_flags), (true, Some(1075839525)));
    let t = &fence(&c, 3).tabs[0];
    assert_eq!((t.pins.len(), t.pins[0].id, t.sort), (1, 281474976718001, Sort::Type));
    assert_eq!(t.pins[0].path, Path::new("C:\\Users\\me\\Desktop\\report.docx"));
    assert_eq!((fence(&c, 3).x, fence(&c, 3).rolled), (1920, true));
    let c = load("0.9.4");
    assert_eq!(c.desk_icons, vec![(Sys::RecycleBin, Some(0)), (Sys::ThisPc, None)]);
    let (a, b) = (fence(&c, 1), fence(&c, 2));
    assert_eq!((a.vertical, a.rolled, a.tabs[0].system.clone()), (true, true, vec![Sys::RecycleBin, Sys::ThisPc]));
    assert_eq!((b.look.icon, custom(b), b.tabs[0].portal.as_deref()), (64, vec![Field::Icon], Some(Path::new("C:\\Projets"))));
    assert_eq!((b.tabs[0].kinds.clone(), b.tabs[0].sort), (vec![Kind::Folders], Sort::Date));
}

#[test]
fn v1_1_list_fences_keep_their_view_and_gain_columns() {
    use super::{
        Corner,
        columns::{self, Mode},
    };
    let c = load("1.1.0");
    let (a, b) = (fence(&c, 1), fence(&c, 3));
    assert_eq!((a.look.list, a.look.corner, a.look.home, custom(a)), (false, Corner::Square, true, vec![Field::Corner, Field::Home]));
    assert!(a.tabs.iter().all(|t| t.view == Some(Mode::List) && t.columns() == columns::defaults() && !t.desc));
    assert_eq!((a.tabs[1].sort, b.active().mode(b.look.list)), (Sort::Date, Mode::Icons));
}

#[test]
fn v1_2_views_columns_glass_and_layouts_survive() {
    use super::{
        Corner,
        columns::{Col, Column, Mode},
        theme::Theme,
    };
    let c = load("1.2.0");
    assert_eq!((c.look.glass, c.look.corner, c.theme, c.version.as_deref()), (true, Corner::Larger, Theme::Auto, Some("1.2.0")));
    let (a, b) = (fence(&c, 1), fence(&c, 3));
    assert_eq!((a.look.glass, a.look.corner, custom(a)), (false, Corner::Square, vec![Field::Corner, Field::Glass]));
    assert_eq!((b.look.glass, b.look.corner, a.group, b.group), (true, Corner::Larger, Some(1), Some(1)));
    let t = &a.tabs[0];
    assert_eq!((t.view, t.desc, t.sort, t.expire.map(|e| (e.fence, e.tab))), (Some(Mode::Details), true, Sort::Date, Some((3, 4))));
    assert_eq!(t.columns(), vec![Column { col: Col::Modified, w: 140 }, Column { col: Col::Size, w: 90 }]);
    assert_eq!((a.tabs[1].view, a.tabs[1].filter.as_str(), a.tabs[2].view), (Some(Mode::Tiles), "*.png;*.jpg", Some(Mode::Content)));
    assert_eq!(a.tabs[2].portal.as_deref(), Some(Path::new("C:\\Users\\me\\Downloads")));
    assert_eq!((b.tabs[0].view, b.tabs[0].system.clone(), b.tabs[1].view), (Some(Mode::List), vec![Sys::RecycleBin], None));
    assert_eq!((c.name_rules.len(), c.layouts.len(), c.snapshots[0].name.as_str(), c.screens.len()), (1, 1, "Bureau", 1));
    assert_eq!(c.desk_icons, vec![(Sys::RecycleBin, Some(0))]);
}

#[test]
fn v1_3_low_opacity_stays_and_no_fence_turns_borderless() {
    let c = load("1.3.0");
    let (a, b) = (fence(&c, 1), fence(&c, 3));
    assert_eq!((b.look.alpha, custom(b), c.look.alpha), (64, vec![Field::Alpha], 217));
    assert!(!c.look.borderless && !a.look.borderless && !b.look.borderless);
}

#[test]
fn v1_5_notes_keep_their_text_fonts_and_sizes() {
    use super::note::{Doc, fonts};
    let c = load("1.5.0");
    let (memo, mixed) = (fence(&c, 1), fence(&c, 2));
    let text = memo.tabs[0].note.as_deref().unwrap();
    let doc = Doc::parse(text);
    assert_eq!(doc.text(), text);
    assert_eq!((doc.font.map(fonts::name).as_deref(), doc.size), (Some("Georgia"), Some(14)));
    let cafe = doc.lines[3].styles[0];
    assert_eq!((cafe.font.map(fonts::name).as_deref(), cafe.size), (Some("Consolas"), Some(18)));
    assert!(doc.lines[4].text.iter().collect::<String>().ends_with("{brut}"));
    assert!(!memo.tabs[0].files() && mixed.tabs[0].files() && !mixed.tabs[1].files());
    assert_eq!((mixed.tab, mixed.tabs[1].note.as_deref()), (1, Some("")));
    assert_eq!(mixed.tabs[0].kinds, vec![Kind::Games]);
}

#[test]
fn v1_6_click_modes_and_locked_icons_survive() {
    use super::press::Click;
    let c = load("1.6.0");
    let (locked, plain) = (fence(&c, 1), fence(&c, 2));
    assert_eq!((c.look.click, locked.look.click, locked.lock_items), (Click::Double, Click::Single, true));
    assert_eq!((plain.look.click, plain.lock_items, custom(locked)), (Click::Double, false, vec![Field::Click]));
    assert_eq!((load("1.5.0").look.click, load("1.5.0").cloud_asked, c.cloud_asked), (Click::System, false, true));
    use super::{order::Gap, short::Entry};
    assert!(c.type_filter && c.short.on && !load("1.5.0").type_filter && !load("1.5.0").short.on);
    assert_eq!((c.short.hidden.clone(), c.short.pins.len(), c.short.pins[0].label()), (vec![Entry::Properties], 1, "Edit with Notepad++"));
    assert_eq!(c.face(std::path::Path::new(r"c:\fences\1\game.lnk")).map(|f| f.index), Some(3));
    let gaps: Vec<Option<Gap>> = locked.tabs[0].order.iter().map(|n| super::order::gap(n)).collect();
    assert_eq!(gaps, [None, Some(Gap::Space), None, Some(Gap::Line)]);
}
