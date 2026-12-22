use super::compat;
use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum Entry {
    Open,
    OpenWith,
    Location,
    Cut,
    Copy,
    Rename,
    Delete,
    MoveTo,
    Icon,
    Insert,
    Properties,
}

impl Entry {
    pub const ALL: [Entry; 11] = [
        Entry::Open,
        Entry::OpenWith,
        Entry::Location,
        Entry::Cut,
        Entry::Copy,
        Entry::Rename,
        Entry::Delete,
        Entry::MoveTo,
        Entry::Icon,
        Entry::Insert,
        Entry::Properties,
    ];

    pub fn edits(self) -> bool {
        matches!(self, Entry::Cut | Entry::Rename | Entry::Delete | Entry::MoveTo | Entry::Insert)
    }

    pub fn fits(self, count: usize, folder: bool) -> bool {
        match self {
            Entry::OpenWith => count == 1 && !folder,
            Entry::Location | Entry::Rename | Entry::Icon | Entry::Insert => count == 1,
            _ => count > 0,
        }
    }
}

pub fn clean(text: &str) -> String {
    let text = text.split('\t').next().unwrap_or_default();
    let mut out = String::with_capacity(text.len());
    let mut chars = text.chars().peekable();
    while let Some(c) = chars.next() {
        match c {
            '&' if chars.peek() == Some(&'&') => out.push(chars.next().unwrap_or('&')),
            '&' => {}
            c if c.is_control() => {}
            c => out.push(c),
        }
    }
    out.trim().to_string()
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct Command {
    pub verb: String,
    pub path: Vec<String>,
}

impl Command {
    pub fn new(verb: &str, path: &[String]) -> Option<Command> {
        let path: Vec<String> = path.iter().map(|p| clean(p)).collect();
        path.last().is_some_and(|l| !l.is_empty()).then(|| Command { verb: verb.trim().to_string(), path })
    }

    pub fn usable(&self, locked: bool) -> bool {
        !(locked && super::press::locked_verb(&self.verb))
    }

    pub fn label(&self) -> &str {
        self.path.last().map_or("", |s| s.as_str())
    }

    pub fn same(&self, other: &Command) -> bool {
        self.by_verb(&other.verb) || self.by_path(&other.path)
    }

    pub fn by_verb(&self, verb: &str) -> bool {
        !self.verb.is_empty() && self.verb.eq_ignore_ascii_case(verb.trim())
    }

    pub fn by_path(&self, path: &[String]) -> bool {
        self.path.len() == path.len() && self.path.iter().zip(path).all(|(a, b)| a.to_lowercase() == clean(b).to_lowercase())
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct Short {
    pub on: bool,
    #[serde(skip_serializing_if = "Vec::is_empty", deserialize_with = "compat::known")]
    pub hidden: Vec<Entry>,
    #[serde(skip_serializing_if = "Vec::is_empty", deserialize_with = "compat::known")]
    pub pins: Vec<Command>,
}

impl Short {
    pub const PINS: usize = 12;

    pub fn shows(&self, e: Entry, locked: bool) -> bool {
        !self.hidden.contains(&e) && !(locked && e.edits())
    }

    pub fn toggle(&mut self, e: Entry) {
        match self.hidden.iter().position(|x| *x == e) {
            Some(i) => _ = self.hidden.remove(i),
            None => self.hidden.push(e),
        }
    }

    pub fn pin(&mut self, c: Command) -> bool {
        let fresh = self.pins.len() < Self::PINS && !self.pins.iter().any(|p| p.same(&c));
        if fresh {
            self.pins.push(c);
        }
        fresh
    }

    pub fn unpin(&mut self, i: usize) {
        if i < self.pins.len() {
            self.pins.remove(i);
        }
    }

    pub fn sanitized(mut self) -> Self {
        let (hidden, pins) = (std::mem::take(&mut self.hidden), std::mem::take(&mut self.pins));
        hidden.into_iter().for_each(|e| _ = (!self.hidden.contains(&e)).then(|| self.hidden.push(e)));
        pins.into_iter().filter_map(|c| Command::new(&c.verb, &c.path)).for_each(|c| _ = self.pin(c));
        self
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cmd(verb: &str, path: &[&str]) -> Command {
        Command::new(verb, &path.iter().map(|s| s.to_string()).collect::<Vec<_>>()).unwrap()
    }

    #[test]
    fn menu_texts_lose_their_accelerators_and_shortcuts() {
        assert_eq!(clean("Edit with &Notepad++"), "Edit with Notepad++");
        assert_eq!(clean("Save && &Quit\tCtrl+Q"), "Save & Quit");
        assert_eq!(clean("  Open &with…  "), "Open with…");
        assert_eq!(clean("&"), "");
    }

    #[test]
    fn a_command_needs_a_label_and_matches_by_verb_or_by_its_texts() {
        assert!(Command::new("open", &[]).is_none() && Command::new("", &["&".into()]).is_none());
        let npp = cmd("", &["Edit with &Notepad++"]);
        assert_eq!((npp.label(), npp.verb.as_str()), ("Edit with Notepad++", ""));
        assert!(npp.by_path(&["EDIT WITH NOTEPAD++".into()]) && !npp.by_path(&["7-Zip".into(), "Edit with Notepad++".into()]));
        assert!(!npp.by_verb("") && !npp.by_verb("open"));
        let zip = cmd("", &["7-&Zip", "Extract &Here"]);
        assert!(zip.by_path(&["7-Zip".into(), "Extract Here".into()]) && !zip.by_path(&["Extract Here".into()]));
        let edit = cmd(" Edit ", &["Edit"]);
        assert!(edit.by_verb("edit") && edit.same(&cmd("EDIT", &["Modifier"])) && !edit.same(&npp));
    }

    #[test]
    fn pins_are_unique_and_capped() {
        let mut s = Short::default();
        assert!(s.pin(cmd("", &["A"])) && !s.pin(cmd("", &["a"])));
        for i in 0..20 {
            s.pin(cmd("", &[&format!("P{i}")]));
        }
        assert_eq!(s.pins.len(), Short::PINS);
        s.unpin(0);
        s.unpin(99);
        assert_eq!((s.pins.len(), s.pins[0].label()), (Short::PINS - 1, "P0"));
    }

    #[test]
    fn hidden_entries_and_locked_icons_shape_the_menu() {
        let mut s = Short::default();
        assert!(Entry::ALL.iter().all(|e| s.shows(*e, false)));
        s.toggle(Entry::Properties);
        assert!(!s.shows(Entry::Properties, false));
        s.toggle(Entry::Properties);
        assert!(s.shows(Entry::Properties, false) && s.hidden.is_empty());
        let kept: Vec<Entry> = Entry::ALL.into_iter().filter(|e| s.shows(*e, true)).collect();
        assert_eq!(kept, [Entry::Open, Entry::OpenWith, Entry::Location, Entry::Copy, Entry::Icon, Entry::Properties]);
    }

    #[test]
    fn entries_fit_the_selection() {
        assert!(Entry::OpenWith.fits(1, false) && !Entry::OpenWith.fits(1, true) && !Entry::OpenWith.fits(2, false));
        assert!(
            Entry::Rename.fits(1, true) && !Entry::Rename.fits(2, false) && !Entry::Icon.fits(3, false) && !Entry::Insert.fits(2, false)
        );
        assert!(Entry::Delete.fits(3, true) && !Entry::Open.fits(0, false));
    }

    #[test]
    fn damaged_menus_are_cleaned() {
        let json = r#"{"on":true,"hidden":["Open","Teleport","Open"],"pins":[{"verb":"x","path":[]},{"path":["&A"]},{"path":["a"]},5]}"#;
        let s: Short = serde_json::from_str::<Short>(json).unwrap().sanitized();
        assert_eq!((s.on, s.hidden.clone(), s.pins.len(), s.pins[0].label()), (true, vec![Entry::Open], 1, "A"));
        assert_eq!(s.clone().sanitized(), s);
    }

    #[test]
    fn a_pinned_delete_or_cut_is_not_offered_on_locked_icons() {
        let c = |verb: &str| Command::new(verb, &["X".to_string()]).unwrap();
        assert!(!c("delete").usable(true) && !c("cut").usable(true), "locked icons cannot be deleted or cut");
        assert!(c("delete").usable(false) && c("open").usable(true) && c("").usable(true));
    }
}
