use super::*;
use crate::domain::{Fence, Look, pins::Pin};

#[test]
fn globs() {
    assert!(glob("facture*.pdf", "Facture 2026-03.PDF"));
    assert!(glob("*.jpg", "photo.jpg") && !glob("*.jpg", "photo.jpeg"));
    assert!(glob("rapport_??.docx", "rapport_12.docx") && !glob("rapport_??.docx", "rapport_123.docx"));
    assert!(glob("*", "x") && glob("a*b*c", "a-b-b-c") && !glob("a*b*c", "a-b-b"));
    assert!(glob("été*", "Été 2026.png"));
}

#[test]
fn rules_by_name_and_age() {
    let mut a = Fence::new(1, "A", (0, 0, 100, 100), Look::default());
    a.tabs.push(Tab { id: 5, expire: Some(Expire { days: 30, fence: 2, tab: 2 }), ..Tab::default() });
    let b = Fence::new(2, "B", (0, 0, 100, 100), Look::default());
    let rule = |p: &str, f, t| NameRule { pattern: p.into(), fence: f, tab: t };
    let mut c =
        Config { fences: vec![a, b], name_rules: vec![rule("facture*", 2, 2), rule("  ", 1, 1), rule("*.tmp", 9, 9)], ..Config::default() };
    assert_eq!((c.name_target("Facture mars.pdf"), c.name_target("photo.png")), (Some((2, 2)), None));
    c.sanitize_rules();
    assert_eq!(c.name_rules.len(), 2);
    assert_eq!((c.place_name(2, c.fences[1].tabs[0].id), c.targets().len()), ("B".into(), 3));
    assert_eq!(c.expiring(), vec![(1, 5, Expire { days: 30, fence: 2, tab: 2 })]);
    assert!(expired(31 * 86_400, 30) && !expired(29 * 86_400, 30) && !expired(u64::MAX, 0));
}

#[test]
fn name_rules_win_over_kind_rules() {
    let mut a = Fence::new(1, "Docs", (0, 0, 100, 100), Look::default());
    a.tabs[0].kinds = vec![Kind::Documents];
    let mut inbox = Fence::new(2, "Inbox", (0, 0, 100, 100), Look::default());
    inbox.tabs[0].kinds = vec![Kind::Other];
    let bills = Fence::new(3, "Bills", (0, 0, 100, 100), Look::default());
    let mut c = Config { fences: vec![a, inbox, bills], ..Config::default() };
    c.name_rules = vec![NameRule { pattern: "invoice*".into(), fence: 3, tab: 3 }];
    assert_eq!(c.target_for("invoice 12.pdf", &[Kind::Documents]), Some((3, 3)));
    assert_eq!(c.target_for("report.pdf", &[Kind::Documents]), Some((1, 1)));
    assert_eq!(c.target_for("song.xyz", &[]), Some((2, 2)));
}

#[test]
fn age_rules_need_a_real_source_and_target() {
    let mut a = Fence::new(1, "A", (0, 0, 100, 100), Look::default());
    a.tabs.push(Tab { id: 4, portal: Some("/p".into()), expire: Some(Expire { days: 7, fence: 2, tab: 2 }), ..Tab::default() });
    a.tabs.push(Tab { id: 5, expire: Some(Expire { days: 7, fence: 9, tab: 9 }), ..Tab::default() });
    a.tabs.push(Tab { id: 6, expire: Some(Expire { days: 0, fence: 2, tab: 2 }), ..Tab::default() });
    a.tabs.push(Tab { id: 7, expire: Some(Expire { days: 7, fence: 1, tab: 4 }), ..Tab::default() });
    a.tabs.push(Tab { id: 8, expire: Some(Expire { days: 7, fence: 2, tab: 2 }), ..Tab::default() });
    let mut c = Config { fences: vec![a, Fence::new(2, "B", (0, 0, 100, 100), Look::default())], ..Config::default() };
    c.sanitize_rules();
    let kept: Vec<u64> = c.fences[0].tabs.iter().filter(|t| t.expire.is_some()).map(|t| t.id).collect();
    assert_eq!(kept, vec![8]);
}

#[test]
fn age_rules_never_send_files_back_where_they_came_from() {
    let mut a = Fence::new(1, "A", (0, 0, 100, 100), Look::default());
    let age = |fence, tab| Some(Expire { days: 7, fence, tab });
    a.tabs[0].expire = age(2, 2);
    a.tabs.push(Tab { id: 5, expire: age(1, 6), ..Tab::default() });
    a.tabs.push(Tab { id: 6, ..Tab::default() });
    let mut b = Fence::new(2, "B", (0, 0, 100, 100), Look::default());
    b.tabs[0].expire = age(3, 3);
    let mut c = Fence::new(3, "C", (0, 0, 100, 100), Look::default());
    c.tabs[0].expire = age(1, 1);
    let mut c = Config { fences: vec![a, b, c], ..Config::default() };
    assert!(c.loops_back((1, 1), (2, 2)) && !c.loops_back((1, 6), (1, 1)) && c.loops_back((1, 5), (1, 5)));
    c.sanitize_rules();
    let kept: Vec<u64> = c.fences.iter().flat_map(|f| &f.tabs).filter(|t| t.expire.is_some()).map(|t| t.id).collect();
    assert_eq!(kept, vec![5, 2, 3], "the A -> B -> C -> A loop loses one rule, a chain is kept");
}

#[test]
fn move_targets_skip_the_current_tab() {
    let mut a = Fence::new(1, "A", (0, 0, 100, 100), Look::default());
    a.tabs.push(Tab { id: 4, title: "Two".into(), ..Tab::default() });
    let c = Config { fences: vec![a, Fence::new(2, "B", (0, 0, 100, 100), Look::default())], ..Config::default() };
    let list: Vec<(u64, u64, String)> = c.move_targets(Some((1, 1))).into_iter().map(|(f, t, n)| (f, t.id, n)).collect();
    assert_eq!(list, vec![(1, 4, "A › Two".into()), (2, 2, "B".into())]);
    assert_eq!(c.move_targets(None).len(), 3);
}

#[test]
fn portal_filters() {
    let t = |f: &str| Tab { filter: f.into(), ..Tab::default() };
    assert!(t("").shows("a.txt") && t(" ; ").shows("a.txt"));
    assert!(t("*.pdf").shows("Facture.PDF") && !t("*.pdf").shows("photo.jpg"));
    assert!(t("*.pdf; *.jpg").shows("photo.jpg") && t("*.pdf,rapport*").shows("rapport 2026.docx"));
}

#[test]
fn a_filter_lists_each_pattern_once_in_its_order() {
    assert_eq!(patterns(" *.pdf ; rapport*,*.PDF;; "), ["*.pdf", "rapport*"]);
    assert!(patterns(" ; , ").is_empty());
    assert_eq!(patterns(&patterns("*.png;*.jpg").join(";")), ["*.png", "*.jpg"], "joined back, it reads the same");
}

#[test]
fn a_browsed_folder_shows_like_a_portal() {
    let t = Tab { id: 3, title: "T".into(), sort: Sort::Custom, order: vec!["a".into()], pins: vec![Pin::default()], ..Tab::default() };
    let b = t.clone().browsing("/x/sub".into());
    assert_eq!((b.id, b.title.as_str(), b.portal.as_deref(), b.sort), (3, "T", Some(std::path::Path::new("/x/sub")), Sort::Name));
    assert!(b.order.is_empty() && b.pins.is_empty() && b.system.is_empty());
    assert_eq!(Tab { sort: Sort::Size, ..t }.browsing("/y".into()).sort, Sort::Size);
}

#[test]
fn globs_backtrack_over_several_stars() {
    assert!(glob("*a?c", "xxabc") && glob("a*b?d", "aXXbcd") && glob("*b*", "abc") && glob("a**c", "abc"));
    assert!(!glob("*a?c", "xxac") && !glob("a*b?d", "abd") && !glob("*z*", "abc") && glob("?*", "a") && !glob("?*", ""));
    assert!(glob("*ab", "aab") && glob("*aab", "aaab") && !glob("*ab", "aba"));
}

#[test]
fn age_rules_skip_themselves_and_missing_targets() {
    let mut c = Config {
        fences: vec![Fence::new(1, "A", (0, 0, 9, 9), Look::default()), Fence::new(2, "B", (0, 0, 9, 9), Look::default())],
        ..Config::default()
    };
    c.fences[0].tabs[0].expire = Some(Expire { days: 7, fence: 2, tab: 2 });
    c.fences[1].tabs[0].expire = Some(Expire { days: 7, fence: 2, tab: 2 });
    assert_eq!(c.expiring().iter().map(|(f, t, _)| (*f, *t)).collect::<Vec<_>>(), vec![(1, 1)]);
    c.fences[0].tabs[0].expire = Some(Expire { days: 7, fence: 9, tab: 9 });
    assert!(c.expiring().is_empty());
    c.fences[0].tabs[0].expire = Some(Expire { days: 7, fence: 2, tab: 2 });
    assert_eq!(c.due().iter().map(|(f, t, _)| (*f, *t)).collect::<Vec<_>>(), vec![(1, 1)]);
    c.fences[1].lock_items = true;
    assert_eq!(c.due().len(), 1, "only the locked source is skipped, not a locked target");
    c.fences[0].lock_items = true;
    assert_eq!((c.expiring().len(), c.due().len()), (1, 0), "locked icons never age out of their fence");
    let t = Tab { system: vec![crate::domain::system::Sys::RecycleBin], pins: vec![Pin { path: "x".into(), id: 1 }], ..Tab::default() };
    let b = t.browsing("D:\\sub".into());
    assert!(b.system.is_empty() && b.pins.is_empty() && b.portal.as_deref() == Some(std::path::Path::new("D:\\sub")));
}
