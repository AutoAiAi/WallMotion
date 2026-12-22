use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub enum Click {
    #[default]
    System,
    Double,
    Single,
}

impl Click {
    pub const ALL: [Click; 3] = [Click::System, Click::Double, Click::Single];

    pub fn single(self, system: bool) -> bool {
        match self {
            Click::System => system,
            Click::Double => false,
            Click::Single => true,
        }
    }
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Press {
    pub single: bool,
    pub locked: bool,
    pub mods: bool,
    pub alone: bool,
    pub label: bool,
    pub focused: bool,
}

#[derive(Debug, PartialEq, Eq)]
pub enum Then {
    Select,
    Open,
    Rename,
}

impl Press {
    pub fn then(self) -> Then {
        match self {
            Press { mods: true, .. } => Then::Select,
            Press { single: true, .. } => Then::Open,
            Press { locked: false, alone: true, label: true, focused: true, .. } => Then::Rename,
            _ => Then::Select,
        }
    }

    pub fn double_opens(self) -> bool {
        !self.single || self.mods
    }
}

const LOCKED_VERBS: [&str; 3] = ["delete", "cut", "rename"];
const KEPT_VERBS: [&str; 10] = ["open", "opennew", "openas", "runas", "edit", "print", "properties", "copy", "copyaspath", "explore"];

pub fn locked_verb(verb: &str) -> bool {
    LOCKED_VERBS.iter().any(|v| v.eq_ignore_ascii_case(verb))
}

pub fn may_move_files(verb: &str) -> bool {
    !KEPT_VERBS.iter().any(|v| v.eq_ignore_ascii_case(verb))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn like_windows_follows_the_folder_option() {
        assert_eq!(Click::ALL.map(|c| (c.single(false), c.single(true))), [(false, true), (false, false), (true, true)]);
        assert_eq!(Click::default(), Click::System);
    }

    #[test]
    fn a_single_click_opens_unless_a_modifier_selects() {
        let p = Press { single: true, ..Press::default() };
        assert_eq!((p.then(), Press { mods: true, ..p }.then()), (Then::Open, Then::Select));
        assert_eq!(Press { locked: true, alone: true, label: true, focused: true, ..p }.then(), Then::Open);
    }

    #[test]
    fn a_second_click_on_the_name_of_the_only_selected_icon_renames_it() {
        let p = Press { alone: true, label: true, focused: true, ..Press::default() };
        assert_eq!(p.then(), Then::Rename);
        for q in [
            Press { alone: false, ..p },
            Press { label: false, ..p },
            Press { focused: false, ..p },
            Press { locked: true, ..p },
            Press { mods: true, ..p },
        ] {
            assert_eq!(q.then(), Then::Select, "{q:?}");
        }
    }

    #[test]
    fn a_double_click_opens_only_in_double_click_mode_or_with_a_modifier() {
        let p = Press::default();
        assert!(p.double_opens());
        assert!(!Press { single: true, ..p }.double_opens());
        assert!(Press { single: true, mods: true, ..p }.double_opens());
    }

    #[test]
    fn locked_icons_refuse_the_verbs_that_take_them_away() {
        assert!(["delete", "Delete", "cut", "RENAME"].iter().all(|v| locked_verb(v)));
        assert!(["open", "copy", "properties", "runas", ""].iter().all(|v| !locked_verb(v)));
    }

    #[test]
    fn undo_history_ends_where_the_shell_may_have_moved_files() {
        assert!(["delete", "cut", "paste", "", "Some.ThirdParty"].iter().all(|v| may_move_files(v)));
        assert!(["open", "Properties", "copy", "runas"].iter().all(|v| !may_move_files(v)));
    }
}
