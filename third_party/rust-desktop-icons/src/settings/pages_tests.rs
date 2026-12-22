use super::*;
use crate::domain::{
    Config, Fence, Tab,
    matching::{Expire, NameRule},
};

fn app() -> App {
    let mut a = Fence::new(1, "Docs", (0, 0, 100, 100), Look::default());
    a.tabs[0].expire = Some(Expire { days: 30, fence: 2, tab: 2 });
    a.tabs.push(Tab { id: 5, title: "Web".into(), portal: Some("/w".into()), ..Tab::default() });
    let fences = vec![a, Fence::new(2, "Archive", (0, 0, 100, 100), Look::default())];
    let name_rules = vec![NameRule { pattern: "invoice*".into(), fence: 2, tab: 2 }];
    App::new(Config { lang: Some("en".into()), fences, name_rules, ..Config::default() }, 0)
}

#[test]
fn every_option_is_on_one_page_with_an_explanation() {
    let mut a = app();
    let pages: Vec<Vec<Row>> = (0..PAGES.len()).map(|p| build(&a, p)).collect();
    assert!(pages.iter().zip(PAGES).all(|(rows, (t, _, _))| rows[0].label == a.t(t) && rows.len() > 1));
    let acts: Vec<Act> = pages.iter().flatten().filter_map(|r| r.act).collect();
    let fixed = [
        Act::Color,
        Act::Opacity,
        Act::Tint,
        Act::ApplyAll,
        Act::IconSize,
        Act::Labels,
        Act::LabelSize,
        Act::LabelColor,
        Act::Spacing,
        Act::Corners,
        Act::Align,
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
        Act::Browse,
        Act::Home,
        Act::Speed,
        Act::KeepOnDesktop,
        Act::Screens,
        Act::DblClick,
        Act::HideDesktop,
        Act::Privacy,
        Act::PrivNames,
        Act::PrivIcons,
        Act::PrivTitles,
        Act::Reveal,
        Act::AutoSort,
        Act::SortNow,
        Act::AddNameRule,
        Act::AddAgeRule,
        Act::Lang,
        Act::Theme,
        Act::Autostart,
        Act::AutoUpdate,
        Act::Check,
        Act::Export,
        Act::Import,
        Act::TypeFilter,
        Act::Short,
        Act::ShortEntries,
        Act::ShortPins,
    ];
    for act in fixed.into_iter().chain(Slot::ALL.map(Act::Key)) {
        assert_eq!(acts.iter().filter(|x| **x == act).count(), 1, "{act:?}");
    }
    for at in [Spot::TopLeft, Spot::TopRight, Spot::BottomLeft, Spot::BottomRight] {
        assert_eq!(acts.iter().filter(|x| **x == Act::Corner(at)).count(), 1, "{at:?}");
    }
    let dynamic = |a: &Act| matches!(a, Act::NameRule(_) | Act::AgeRule(..) | Act::Corner(_));
    assert!(pages.iter().flatten().filter(|r| r.act.is_some_and(|x| !dynamic(&x))).all(|r| !r.label.is_empty() && !r.desc.is_empty()));
    assert!(tallest(&mut a) >= total(&pages[8]));
}

#[test]
fn rules_page_lists_tabs_and_both_rule_kinds() {
    let a = app();
    let rows = build(&a, 8);
    let acts: Vec<Act> = rows.iter().filter_map(|r| r.act).collect();
    assert!(acts.contains(&Act::Rule(1, 1)) && acts.contains(&Act::Rule(2, 2)) && !acts.contains(&Act::Rule(1, 5)));
    let name = rows.iter().find(|r| r.act == Some(Act::NameRule(0))).unwrap();
    assert_eq!((name.label.as_str(), name.ctl.clone()), ("invoice*", Ctl::Value("→ Archive".into())));
    let age = rows.iter().find(|r| r.act == Some(Act::AgeRule(1, 1))).unwrap();
    assert!(age.label.contains("30") && age.ctl == Ctl::Value("→ Archive".into()));
}

#[test]
fn shortcuts_show_their_keys_and_a_reset_when_changed() {
    let mut a = app();
    a.cfg.peek_key = None;
    let rows = build(&a, 9);
    let peek = rows.iter().find(|r| r.act == Some(Act::Key(Slot::Peek))).unwrap();
    let hide = rows.iter().find(|r| r.act == Some(Act::Key(Slot::HideAll))).unwrap();
    assert_eq!((peek.reset, hide.reset), (Some(Act::ResetKey(Slot::Peek)), None));
    assert_eq!(hide.ctl, Ctl::Value(a.t(T::None).into()));
}

#[test]
fn a_fence_gets_its_own_look_pages_with_resets_for_what_it_changed() {
    let mut a = app();
    a.cfg.restyle(1, |l| l.labels = !l.labels);
    a.cfg.fences[0].locked = true;
    a.panel = Some(crate::settings::Panel::for_tests(Some(1)));
    assert_eq!((allowed(&a), target(&a).map(|f| f.id)), (OWN.collect(), Some(1)));
    let all: Vec<Row> = (1..6).flat_map(|p| build(&a, p)).collect();
    assert!(all.iter().all(|r| !r.act.is_some_and(Act::global)));
    assert!(all.iter().filter(|r| r.ctl == Ctl::Note).all(|r| r.label.contains("“Docs, Web”")), "the note names every tab of the fence");
    let labels = all.iter().find(|r| r.act == Some(Act::Labels)).unwrap();
    assert_eq!(
        (labels.ctl.clone(), labels.reset),
        (Ctl::Toggle(!a.cfg.look.labels), Some(Act::Unset(crate::domain::inherit::Field::Labels)))
    );
    assert!(all.iter().find(|r| r.act == Some(Act::Color)).is_some_and(|r| r.reset.is_none()));
    assert!(all.iter().any(|r| r.act == Some(Act::Lock) && r.ctl == Ctl::Toggle(true)));
    assert!(all.iter().any(|r| r.act == Some(Act::LockItems)) && all.iter().any(|r| r.act == Some(Act::ResetFence)));
    assert_eq!((build(&a, 9)[0].label.clone(), build(&a, 0).len()), (build(&a, 1)[0].label.clone(), build(&a, 1).len()));
    a.panel = Some(crate::settings::Panel::for_tests(Some(42)));
    assert_eq!(allowed(&a), (0..PAGES.len()).collect::<Vec<_>>());
}

#[test]
fn a_fence_of_notes_shows_only_settings_that_change_it() {
    let mut a = app();
    a.cfg.fences[1].tabs[0].note = Some("text".into());
    a.panel = Some(crate::settings::Panel::for_tests(Some(2)));
    assert_eq!(allowed(&a), [1, 3, 4], "no Icons nor Opening page for text only");
    let behave = build(&a, 4);
    assert!(behave.iter().any(|r| r.act == Some(Act::Lock)) && !behave.iter().any(|r| r.act == Some(Act::LockItems)));
    assert_eq!(build(&a, 2)[0].label, build(&a, 1)[0].label, "a page it cannot show falls back to the first one");
    a.cfg.fences[1].tabs.push(Tab { id: 9, title: "Files".into(), ..Tab::default() });
    assert_eq!(allowed(&a), OWN.collect::<Vec<_>>(), "a tab of files brings every page back");
}

#[test]
fn the_sidebar_lists_every_page_under_its_section_title() {
    use super::super::nav::entries;
    use Nav::*;
    let all = 0..PAGES.len();
    let list = entries(&all.clone().collect::<Vec<_>>());
    assert_eq!(list[..6], [Page(0), Group(0), Page(1), Page(2), Page(3), Group(1)]);
    assert_eq!(list[11..], [Page(9), Page(10)]);
    assert_eq!(entries(&OWN.collect::<Vec<_>>()), [Group(0), Page(1), Page(2), Page(3), Group(1), Page(4), Page(5)]);
    let lines: Vec<usize> = breaks(&list).iter().enumerate().filter(|b| *b.1).map(|b| b.0).collect();
    assert_eq!(lines, [1, 5, 11], "a line above each section title and above the pages after the last section");
    let a = app();
    assert!(tallest(&mut app()) >= 13 * ITEM && sidebar(&a) == list);
    let (top, side) = (super::super::rows::TOP, list.len() as i32 * ITEM);
    assert!(
        top + 16 + side <= super::super::rows::HEIGHT && super::super::rows::HEIGHT < super::super::rows::WIDTH,
        "landscape, sidebar whole"
    );
}

#[test]
fn every_explanation_keeps_its_lines_at_every_screen_scale() {
    use windows::Win32::Graphics::Gdi::{DT_LEFT, DT_WORDBREAK, FW_NORMAL};
    let mut a = app();
    for (lang, _) in crate::i18n::LANGS {
        a.cfg.lang = Some(lang.to_string());
        for dpi in [120, 144, 168] {
            let s = |v: i32| v * dpi / 96;
            let font = a.font(s(12), FW_NORMAL.0);
            for p in 0..PAGES.len() {
                for r in super::super::rows::fitted_at(&mut a, p, dpi).iter().filter(|r| !r.desc.is_empty() && r.ctl != Ctl::Note) {
                    let w = s(super::super::layout::text_w(r, super::super::rows::WIDTH) - 8);
                    let drawn = crate::layered::measure(font, &r.desc.encode_utf16().collect::<Vec<u16>>(), w, DT_LEFT | DT_WORDBREAK);
                    assert!(s(r.text_h) >= drawn, "{lang} at {dpi} dpi: {} needs {drawn} px, gets {}", r.label, s(r.text_h));
                }
            }
        }
    }
}

#[test]
fn a_long_value_chip_leaves_room_for_its_row() {
    let mut a = app();
    let kinds = crate::domain::kind::Kind::ALL.to_vec();
    a.cfg.fences[0].tabs[0].kinds = kinds;
    for p in 0..PAGES.len() {
        for r in super::super::rows::fitted_at(&mut a, p, 96).iter().filter(|r| matches!(r.ctl, Ctl::Value(_))) {
            assert!(
                super::super::layout::text_w(r, super::super::rows::WIDTH) > 200,
                "{}: the label and its explanation keep their width",
                r.label
            );
        }
    }
}

#[test]
fn every_explanation_is_shown_whole_in_every_language() {
    let mut a = app();
    for (lang, _) in crate::i18n::LANGS {
        a.cfg.lang = Some(lang.to_string());
        for p in 0..PAGES.len() {
            for (fit, plain) in super::super::rows::fitted(&mut a, p).iter().zip(build(&a, p)) {
                let (h, base) = (super::super::layout::height(fit), super::super::layout::height(&plain));
                assert!(h >= base && (fit.desc.is_empty() || fit.text_h > 0), "{lang}: {}", fit.label);
            }
        }
    }
}
