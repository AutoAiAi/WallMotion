use super::*;
use crate::domain::Tab;

fn fence(id: u64, look: Look) -> Fence {
    Fence { id, look, ..Fence::default() }
}

#[test]
fn fences_follow_defaults_except_their_own_changes() {
    let base = Look::default();
    let red = Look { color: 0xFF, ..base.clone() };
    let mut c = Config { look: base.clone(), fences: vec![fence(1, base.clone()), fence(2, red)], ..Config::default() };
    c.inherit();
    assert_eq!((c.fences[0].custom.clone(), c.fences[1].custom.clone()), (Some(vec![]), Some(vec![Field::Color])));
    c.look.color = 0xAA;
    c.look.alpha = 100;
    c.inherit();
    assert_eq!((c.fences[0].look.color, c.fences[1].look.color), (0xAA, 0xFF));
    assert_eq!((c.fences[0].look.alpha, c.fences[1].look.alpha), (100, 100));
    c.fences[0].set(Field::Labels, |l| l.labels = false);
    c.look.labels = true;
    c.inherit();
    assert!(!c.fences[0].look.labels && c.fences[0].customized() && c.fences[1].look.labels);
    c.reset_look(Some(1));
    assert!(c.fences[0].look.labels && !c.fences[0].customized() && c.fences[1].customized());
    c.reset_look(None);
    assert_eq!(c.fences[1].look.color, 0xAA);
    let back: Config = serde_json::from_str(&serde_json::to_string(&c).unwrap()).unwrap();
    assert_eq!(back.fences[1].custom, Some(vec![]));
}

#[test]
fn every_field_is_inherited_and_can_be_overridden() {
    use crate::domain::{
        grid::Align,
        icons::{LabelSize, Spacing},
    };
    let other = Look {
        color: 0x123456,
        alpha: 77,
        icon: 96,
        tint: Some(0xFF),
        chameleon: true,
        auto_height: false,
        labels: false,
        align: Align::Right,
        label_size: LabelSize::Large,
        label_color: Some(0xAB),
        spacing: Spacing::Wide,
        browse: false,
        title_align: Align::Right,
        title_size: LabelSize::Small,
        bar_color: Some(0xCD),
        bar_hover: true,
        wallpaper: true,
        thumbs: false,
        corner: crate::domain::Corner::Square,
        corners: Some([crate::domain::Corner::Small; 4]),
        home: true,
        list: true,
        glass: true,
        borderless: true,
        click: crate::domain::press::Click::Single,
    };
    let base = Look::default();
    assert!(Field::ALL.iter().all(|f| f.differs(&other, &base)), "a field is not copied by Field::copy");
    let mut c = Config { look: base.clone(), fences: vec![fence(1, base.clone())], ..Config::default() };
    c.inherit();
    c.look = other.clone();
    c.inherit();
    assert_eq!(c.fences[0].look, other);
    for f in Field::ALL.into_iter().filter(|f| *f != Field::List) {
        let mut c = Config { look: base.clone(), fences: vec![fence(1, base.clone())], ..Config::default() };
        c.inherit();
        c.fences[0].set(f, |l| f.copy(&other, l));
        c.look = Look { alpha: 1, ..base.clone() };
        c.inherit();
        let mut expected = Look { alpha: 1, ..base.clone() };
        f.copy(&other, &mut expected);
        assert_eq!(c.fences[0].look, expected, "{f:?}");
    }
}

#[test]
fn a_fence_list_override_becomes_the_view_of_its_tabs() {
    let mut c = Config { look: Look::default(), ..Config::default() };
    let tabs = vec![Tab { id: 1, ..Tab::default() }, Tab { id: 2, view: Some(Mode::Details), ..Tab::default() }];
    c.fences.push(Fence {
        id: 1,
        look: Look { list: true, ..Look::default() },
        custom: Some(vec![Field::List, Field::Icon]),
        tabs,
        ..Fence::default()
    });
    c.fences.push(Fence {
        id: 3,
        look: Look { list: true, ..Look::default() },
        tabs: vec![Tab { id: 3, ..Tab::default() }],
        ..Fence::default()
    });
    c.inherit();
    let views = |i: usize| c.fences[i].tabs.iter().map(|t| t.view).collect::<Vec<_>>();
    assert_eq!(
        (views(0), c.fences[0].custom.clone(), c.fences[0].look.list),
        (vec![Some(Mode::List), Some(Mode::Details)], Some(vec![Field::Icon]), false)
    );
    assert_eq!((views(1), c.fences[1].custom.clone()), (vec![Some(Mode::List)], Some(vec![])));
    let again = c.clone();
    c.inherit();
    assert_eq!(c, again);
}

#[test]
fn a_fence_restyled_on_its_own_keeps_only_the_fields_that_changed() {
    let base = Look::default();
    let mut c = Config { look: base.clone(), fences: vec![fence(1, base.clone()), fence(2, base.clone())], ..Config::default() };
    c.inherit();
    c.restyle(1, |_| {});
    assert!(!c.fences[0].customized());
    c.restyle(1, |l| {
        l.color = 0x112233;
        l.borderless ^= true;
    });
    assert_eq!(c.fences[0].custom, Some(vec![Field::Color, Field::Borderless]));
    assert!(c.own(1, Field::Color) && !c.own(1, Field::Alpha) && !c.own(2, Field::Color) && !c.own(9, Field::Color));
    c.restyle(9, |l| l.color = 1);
    c.look.color = 0x445566;
    c.inherit();
    assert_eq!((c.fences[0].look.color, c.fences[1].look.color), (0x112233, 0x445566));
    c.unset(1, Field::Color);
    assert_eq!((c.fences[0].look.color, c.fences[0].custom.clone()), (0x445566, Some(vec![Field::Borderless])));
    assert!(c.fences[0].look.borderless != base.borderless);
    c.unset(9, Field::Color);
}
