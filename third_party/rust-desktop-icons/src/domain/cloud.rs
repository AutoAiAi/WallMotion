use super::Config;
use std::path::{Path, PathBuf};

fn key(p: &Path) -> String {
    p.to_string_lossy().replace('/', "\\").trim_end_matches('\\').to_lowercase()
}

pub fn synced(desk: &Path, roots: &[PathBuf]) -> bool {
    let d = key(desk);
    roots.iter().map(|r| key(r)).filter(|r| !r.is_empty()).any(|r| d == r || d.starts_with(&format!("{r}\\")))
}

impl Config {
    pub fn ask_cloud(&self, synced: bool) -> bool {
        synced && !self.keep_on_desktop && !self.cloud_asked
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_desktop_inside_a_onedrive_folder_is_synced() {
        let roots = [PathBuf::from(r"C:\Users\Ana\OneDrive\"), PathBuf::from(""), PathBuf::from(r"D:/OneDrive - Contoso")];
        assert!(synced(Path::new(r"c:\users\ana\onedrive\Bureau"), &roots));
        assert!(synced(Path::new(r"D:\OneDrive - Contoso\Desktop"), &roots));
        assert!(synced(Path::new(r"C:\Users\Ana\OneDrive"), &roots));
        assert!(!synced(Path::new(r"C:\Users\Ana\OneDriveOld\Desktop"), &roots));
        assert!(!synced(Path::new(r"C:\Users\Ana\Desktop"), &roots) && !synced(Path::new(r"C:\Users\Ana\Desktop"), &[]));
    }

    #[test]
    fn the_question_comes_once_and_only_without_keep_mode() {
        let mut c = Config { keep_on_desktop: false, ..Config::default() };
        assert!(c.ask_cloud(true) && !c.ask_cloud(false));
        c.keep_on_desktop = true;
        assert!(!c.ask_cloud(true));
        c = Config { cloud_asked: true, keep_on_desktop: false, ..Config::default() };
        assert!(!c.ask_cloud(true));
    }
}
