use super::{Config, pins::key};
use serde::{Deserialize, Serialize};
use std::{
    collections::HashMap,
    path::{Path, PathBuf},
};

pub const FACES: usize = 2000;

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct Face {
    pub path: PathBuf,
    pub file: PathBuf,
    pub index: i32,
}

pub type Faces = HashMap<String, (PathBuf, i32)>;

impl Config {
    pub fn face(&self, p: &Path) -> Option<&Face> {
        let k = key(p);
        self.faces.iter().find(|f| key(&f.path) == k)
    }

    pub fn faces(&self) -> Faces {
        self.faces.iter().map(|f| (key(&f.path), (f.file.clone(), f.index))).collect()
    }

    pub fn set_face(&mut self, p: &Path, icon: Option<(PathBuf, i32)>) {
        let k = key(p);
        self.faces.retain(|f| key(&f.path) != k);
        if let Some((file, index)) = icon.filter(|(f, _)| !f.as_os_str().is_empty()) {
            self.faces.push(Face { path: p.to_path_buf(), file, index });
        }
        self.sanitize_faces();
    }

    pub fn reface(&mut self, from: &Path, to: &Path) -> bool {
        let k = key(from);
        let Some(i) = self.faces.iter().position(|f| key(&f.path) == k) else { return false };
        let face = Face { path: to.to_path_buf(), ..self.faces.remove(i) };
        let to = key(to);
        self.faces.retain(|f| key(&f.path) != to);
        self.faces.push(face);
        true
    }

    pub fn sanitize_faces(&mut self) {
        let mut seen = std::collections::HashSet::new();
        let mut kept: Vec<Face> = std::mem::take(&mut self.faces)
            .into_iter()
            .rev()
            .filter(|f| !f.path.as_os_str().is_empty() && !f.file.as_os_str().is_empty() && seen.insert(key(&f.path)))
            .take(FACES)
            .collect();
        kept.reverse();
        self.faces = kept;
    }
}

pub fn expand(raw: &str, var: impl Fn(&str) -> Option<String>) -> String {
    let mut out = String::new();
    let mut rest = raw;
    while let Some(start) = rest.find('%') {
        out.push_str(&rest[..start]);
        let after = &rest[start + 1..];
        match after.find('%').map(|end| (&after[..end], end)) {
            Some((name, end)) if !name.is_empty() => {
                match var(name) {
                    Some(v) => out.push_str(&v),
                    None => out.push_str(&rest[start..start + end + 2]),
                }
                rest = &after[end + 1..];
            }
            _ => {
                out.push('%');
                rest = after;
            }
        }
    }
    out.push_str(rest);
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn icon_paths_expand_known_variables_only() {
        let var = |n: &str| (n.eq_ignore_ascii_case("SystemRoot")).then(|| r"C:\Windows".to_string());
        assert_eq!(expand(r"%SystemRoot%\System32\shell32.dll", var), r"C:\Windows\System32\shell32.dll");
        assert_eq!(expand(r"%Nope%\a.ico", var), r"%Nope%\a.ico");
        assert_eq!(expand("100% sure %", var), "100% sure %");
        assert_eq!(expand("%%x", var), "%%x");
        assert_eq!(expand(r"C:\plain.ico", var), r"C:\plain.ico");
    }

    #[test]
    fn an_icon_follows_its_item_and_one_item_has_one_icon() {
        let mut c = Config::default();
        let (a, b) = (Path::new(r"C:\F\1\Game.lnk"), Path::new(r"C:\F\2\Game.lnk"));
        c.set_face(a, Some((r"C:\icons\star.ico".into(), 0)));
        c.set_face(Path::new(r"c:\f\1\GAME.LNK"), Some((r"C:\Windows\shell32.dll".into(), 12)));
        assert_eq!(c.faces.len(), 1);
        assert_eq!(c.face(a).map(|f| f.index), Some(12));
        assert!(c.reface(a, b) && c.face(a).is_none() && c.face(b).is_some_and(|f| f.index == 12));
        assert!(!c.reface(a, b));
        assert_eq!(c.faces().get(&key(b)).map(|f| f.1), Some(12));
        c.set_face(b, None);
        assert!(c.faces.is_empty());
        c.set_face(b, Some((PathBuf::new(), 3)));
        assert!(c.faces.is_empty());
    }

    #[test]
    fn a_move_onto_an_item_with_its_own_icon_keeps_the_moved_one() {
        let mut c = Config::default();
        c.set_face(Path::new("a"), Some(("x.ico".into(), 1)));
        c.set_face(Path::new("b"), Some(("y.ico".into(), 2)));
        assert!(c.reface(Path::new("a"), Path::new("b")));
        assert_eq!((c.faces.len(), c.face(Path::new("b")).map(|f| f.index)), (1, Some(1)));
    }

    #[test]
    fn damaged_icon_lists_are_cleaned_and_capped() {
        let faces = (0..FACES + 10).map(|i| Face { path: format!("p{i}").into(), file: "f.ico".into(), index: 0 }).collect();
        let mut c = Config { faces, ..Config::default() };
        c.faces.push(Face { path: "p5".into(), file: "late.ico".into(), index: 9 });
        c.faces.push(Face { path: PathBuf::new(), file: "f.ico".into(), index: 0 });
        c.faces.push(Face { path: "q".into(), file: PathBuf::new(), index: 0 });
        c.sanitize_faces();
        assert_eq!(c.faces.len(), FACES);
        assert_eq!(c.face(Path::new("p5")).map(|f| f.index), Some(9));
        assert!(c.face(Path::new("p0")).is_none() && c.face(Path::new("q")).is_none());
    }
}
