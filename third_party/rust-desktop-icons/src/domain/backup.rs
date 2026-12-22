use super::{Config, Tab, ids::Ids, pins::Pin, system::Sys};
use serde::Deserialize;
use sha2::{Digest, Sha256};
use std::collections::{HashMap, HashSet};

const MACHINE: &str = "machine";

pub struct Imported {
    pub cfg: Config,
    pub orphans: Vec<Tab>,
    pub gone: Vec<Sys>,
    pub foreign: bool,
}

pub fn machine_id(guid: &str) -> String {
    Sha256::digest(format!("rust-desktop-icons/{}", guid.trim().to_lowercase())).iter().map(|b| format!("{b:02x}")).collect()
}

pub fn export(c: &Config, machine: Option<&str>) -> serde_json::Result<Vec<u8>> {
    let json = serde_json::to_vec_pretty(c)?;
    Ok(match machine {
        Some(m) if json.starts_with(b"{") => {
            [format!("{{\n  \"{MACHINE}\": {},", serde_json::to_string(m)?).as_bytes(), &json[1..]].concat()
        }
        _ => json,
    })
}

pub fn is_export(bytes: &[u8]) -> bool {
    serde_json::from_slice::<serde_json::Value>(super::config::unbom(bytes)).is_ok_and(|v| v.get("fences").is_some_and(|f| f.is_array()))
}

pub fn machine_of(bytes: &[u8]) -> Option<String> {
    #[derive(Deserialize)]
    struct Stamp {
        machine: Option<String>,
    }
    serde_json::from_slice::<Stamp>(super::config::unbom(bytes)).ok()?.machine
}

pub fn foreign(from: Option<&str>, here: Option<&str>) -> bool {
    from.is_some_and(|f| here != Some(f))
}

impl Config {
    pub fn import(&self, other: Config, foreign: bool, dirs: &[u64]) -> Imported {
        let other =
            Config { autostart: self.autostart, auto_update: self.auto_update, theme: self.theme, layouts: self.layouts.clone(), ..other };
        let mut other = if foreign { other.sanitized().renumbered(self.ids(dirs)) } else { other };
        let mine: HashMap<u64, Vec<Pin>> = self.fences.iter().flat_map(|f| &f.tabs).map(|t| (t.id, t.pins.clone())).collect();
        other.fences.iter_mut().flat_map(|f| &mut f.tabs).for_each(|t| t.pins = mine.get(&t.id).cloned().unwrap_or_default());
        let mut i = self.replace(other);
        if foreign {
            (i.orphans, i.foreign) = (vec![], true);
            let kept = self.fences.iter().flat_map(|f| f.tabs.iter().map(move |t| (f, t))).filter(|(_, t)| t.files() && !t.pins.is_empty());
            let at = kept.clone().next().map(|(f, _)| (f.x, f.y));
            let tabs: Vec<Tab> = kept.map(|(_, t)| t.clone()).collect();
            if let Some(at) = at.filter(|_| self.keep_on_desktop) {
                i.cfg.gather(tabs, at);
            }
        }
        i
    }

    fn renumbered(mut self, mut ids: Ids) -> Config {
        let mut map = HashMap::new();
        let mut new = |old: u64| *map.entry(old).or_insert_with(|| ids.take());
        for f in &mut self.fences {
            f.id = new(f.id);
            for t in &mut f.tabs {
                t.id = new(t.id);
                t.pins.clear();
                if let Some(e) = &mut t.expire {
                    (e.fence, e.tab) = (new(e.fence), new(e.tab));
                }
            }
        }
        for r in &mut self.name_rules {
            (r.fence, r.tab) = (new(r.fence), new(r.tab));
        }
        for (id, _) in self.snapshots.iter_mut().flat_map(|s| &mut s.layout.fences) {
            *id = new(*id);
        }
        self.faces.clear();
        self
    }

    pub fn rewind(&self, before: Config) -> Imported {
        self.replace(before)
    }

    fn replace(&self, other: Config) -> Imported {
        let mut cfg = Config {
            version: self.version.clone(),
            keep_on_desktop: self.keep_on_desktop,
            cloud_asked: self.cloud_asked,
            desk_flags: self.desk_flags,
            desk_icons: self.desk_icons.clone(),
            ..other
        }
        .sanitized();
        if cfg.screens.is_empty() {
            cfg.screens = self.screens.clone();
        }
        cfg.adapt(&self.screens);
        let kept: HashSet<u64> = cfg.fences.iter().flat_map(|f| &f.tabs).filter(|t| t.files()).map(|t| t.id).collect();
        let orphans = self.fences.iter().flat_map(|f| &f.tabs).filter(|t| t.files() && !kept.contains(&t.id)).cloned().collect();
        let placed = cfg.placed();
        let gone = self.placed().into_iter().filter(|s| !placed.contains(s)).collect();
        Imported { cfg, orphans, gone, foreign: false }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::domain::{Fence, Look};

    #[test]
    fn only_a_config_with_fences_is_a_backup() {
        let ok = export(&Config::default(), Some("abc")).unwrap();
        assert!(is_export(&ok) && is_export(&[[0xEF, 0xBB, 0xBF].as_slice(), &ok].concat()));
        assert!(!is_export(br#"{"name": "pkg", "version": "1.0.0"}"#) && !is_export(br#"{"fences": 3}"#) && !is_export(b"[]"));
    }

    #[test]
    fn import_keeps_machine_state() {
        let light = crate::domain::theme::Theme::Light;
        let mut mine =
            Config { keep_on_desktop: true, cloud_asked: true, autostart: false, desk_flags: Some(3), theme: light, ..Config::default() };
        mine.fences = vec![Fence::new(1, "A", (0, 0, 9, 9), Look::default()), Fence::new(2, "B", (0, 0, 9, 9), Look::default())];
        mine.fences[1].tabs[0].system = vec![Sys::RecycleBin];
        mine.fences[1].tabs.push(Tab { id: 3, portal: Some("/x".into()), ..Tab::default() });
        let theirs = Config { fences: vec![Fence::new(2, "B2", (5, 5, 9, 9), Look::default())], dblclick_hide: true, ..Config::default() };
        let i = mine.import(theirs, false, &[]);
        assert!(
            !i.foreign && i.cfg.keep_on_desktop && i.cfg.cloud_asked && !i.cfg.autostart && i.cfg.dblclick_hide && i.cfg.theme == light
        );
        assert_eq!((i.cfg.desk_flags, i.cfg.fences[0].tabs[0].title.as_str()), (Some(3), "B2"));
        assert_eq!(i.orphans.iter().map(|t| t.id).collect::<Vec<_>>(), vec![1]);
        assert_eq!(i.gone, vec![Sys::RecycleBin]);
        let back = i.cfg.rewind(Config { autostart: true, keep_on_desktop: false, ..mine.clone() });
        assert!(back.cfg.autostart && back.cfg.keep_on_desktop && back.cfg.fences.len() == 2 && back.orphans.is_empty());
    }

    #[test]
    fn an_export_from_another_pc_gets_fresh_ids_and_keeps_local_folders() {
        use crate::domain::{matching::Expire, matching::NameRule};
        let mine = Config { fences: vec![Fence::new(1, "A", (0, 0, 9, 9), Look::default())], ..Config::default() };
        let mut theirs = Config { fences: vec![Fence::new(1, "X", (0, 0, 9, 9), Look::default())], ..Config::default() };
        theirs.fences[0].tabs.push(Tab { id: 2, expire: Some(Expire { days: 3, fence: 1, tab: 1 }), ..Tab::default() });
        theirs.pin(1, 1, vec![crate::domain::pins::Pin { path: "C:/Users/J/Desktop/a.txt".into(), ..Default::default() }]);
        theirs.set_face(std::path::Path::new("C:/Users/J/Desktop/a.txt"), Some(("C:/i.ico".into(), 0)));
        theirs.name_rules = vec![NameRule { pattern: "*.pdf".into(), fence: 1, tab: 2 }];
        theirs.snapshot("S".into());
        let bytes = export(&theirs, Some(&machine_id("{ABC}"))).unwrap();
        assert!(bytes.starts_with(b"{\n  \"machine\": \"") && serde_json::from_slice::<serde_json::Value>(&bytes).is_ok());
        let (from, parsed) = (machine_of(&bytes), Config::parse(&bytes).unwrap());
        assert_eq!(from.as_deref(), Some(machine_id(" {abc} ").as_str()));
        assert!(foreign(from.as_deref(), Some(&machine_id("{other}"))) && foreign(from.as_deref(), None));
        assert!(!foreign(from.as_deref(), Some(&machine_id("{ABC}"))) && !foreign(None, Some("x")));
        assert_eq!(machine_of(&export(&theirs, None).unwrap()), None);
        let i = mine.import(parsed, true, &[5, 6]);
        assert!(i.foreign && i.orphans.is_empty());
        let f = &i.cfg.fences[0];
        assert_eq!((f.id, f.tabs[0].id, f.tabs[1].id, f.tabs[0].title.as_str()), (7, 7, 8, "X"));
        assert_eq!(f.tabs[1].expire, Some(Expire { days: 3, fence: 7, tab: 7 }));
        assert_eq!((i.cfg.name_rules[0].fence, i.cfg.name_rules[0].tab), (7, 8));
        assert_eq!(i.cfg.snapshots[0].layout.fences[0].0, 7);
        assert!(f.tabs[0].pins.is_empty() && i.cfg.faces.is_empty(), "another PC's pinned files and icons are not this PC's");
        let same = mine.import(Config::parse(&bytes).unwrap(), false, &[5, 6]);
        assert!(!same.foreign && same.cfg.fences[0].id == 1 && same.orphans.is_empty());
    }

    #[test]
    fn an_import_keeps_this_pcs_pins() {
        let mut mine = Config { fences: vec![Fence::new(1, "A", (0, 0, 300, 200), Look::default())], ..Config::default() };
        let mut theirs = mine.clone();
        theirs.pin(1, 1, vec![Pin { path: r"C:\U\Desktop\a.pdf".into(), id: 3 }]);
        assert!(mine.import(theirs.clone(), false, &[]).cfg.pinned().is_empty(), "an old export never pins a file of this desktop");
        mine.pin(1, 1, vec![Pin { path: r"C:\U\Desktop\b.pdf".into(), id: 4 }]);
        let i = mine.import(Config { fences: theirs.fences.clone(), ..Config::default() }, false, &[]);
        assert_eq!(i.cfg.pinned(), mine.pinned(), "files kept on this desktop stay in their fence");
    }

    #[test]
    fn a_foreign_import_keeps_this_pcs_kept_files_in_a_fence() {
        let mut mine = Config {
            keep_on_desktop: true,
            fences: vec![Fence::new(1, "Bills", (40, 60, 300, 200), Look::default())],
            ..Config::default()
        };
        mine.pin(1, 1, vec![Pin { path: r"C:\U\Desktop\a.pdf".into(), id: 3 }]);
        let theirs = Config { fences: vec![Fence::new(1, "X", (0, 0, 300, 200), Look::default())], ..Config::default() };
        let i = mine.import(theirs.clone(), true, &[1]);
        assert_eq!(i.cfg.pinned(), mine.pinned(), "files kept on this desktop are not left loose");
        let f = i.cfg.fences.iter().find(|f| f.tabs.iter().any(|t| !t.pins.is_empty())).unwrap();
        assert_eq!((f.x, f.y, f.tabs[0].title.as_str(), i.cfg.fences.len()), (40, 60, "Bills", 2));
        assert_eq!(i.cfg.clone().sanitized(), i.cfg);
        mine.keep_on_desktop = false;
        assert!(mine.import(theirs, true, &[1]).cfg.fences.len() == 1, "keep mode off: the folders come back through recover");
    }

    #[test]
    fn undo_after_a_screen_change_keeps_the_fences_on_the_screens() {
        use crate::domain::screens::{Adapt, Screen};
        let two = [
            Screen { full: [0, 0, 1920, 1080], work: [0, 0, 1920, 1040] },
            Screen { full: [1920, 0, 3840, 1080], work: [1920, 0, 3840, 1040] },
        ];
        let fences = vec![Fence::new(1, "Far", (2500, 100, 300, 200), Look::default())];
        let mut c = Config { screens: two.to_vec(), screen_adapt: Adapt::Scale, fences, ..Config::default() };
        let before = c.clone();
        c.adapt(&two[..1]);
        let back = c.rewind(before).cfg;
        assert!(!back.stranded(&c.screens), "the restored fence is scaled to the screens of now");
        assert_eq!(back.screens, c.screens);
    }

    #[test]
    fn this_pc_keeps_its_own_screens_and_updates() {
        let screens = vec![crate::domain::screens::Screen { full: [0, 0, 1920, 1080], work: [0, 0, 1920, 1040] }];
        let mine = Config {
            auto_update: false,
            version: Some("1.0.0".into()),
            desk_icons: vec![(Sys::ThisPc, Some(1))],
            screens: screens.clone(),
            layouts: vec![Default::default()],
            ..Config::default()
        };
        let theirs = Config { auto_update: true, version: Some("0.9".into()), layouts: vec![], ..Config::default() };
        let i = mine.import(theirs.clone(), false, &[]);
        assert_eq!((i.cfg.auto_update, i.cfg.version.as_deref(), i.cfg.layouts.len()), (false, Some("1.0.0"), 1));
        assert_eq!((i.cfg.desk_icons.clone(), i.cfg.screens.clone()), (vec![(Sys::ThisPc, Some(1))], screens.clone()));
        let back = mine.rewind(theirs);
        assert_eq!((back.cfg.auto_update, back.cfg.screens, back.cfg.version.as_deref()), (true, screens, Some("1.0.0")));
    }
}
