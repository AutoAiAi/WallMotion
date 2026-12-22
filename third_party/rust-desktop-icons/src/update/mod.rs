mod install;
mod net;
pub mod notes;
mod release;

pub use install::install;
pub use release::{PACKAGE, Release, permille};
use std::{env, error::Error, fs, io::Write, path::PathBuf};

pub type Res<T> = Result<T, Box<dyn Error>>;

const REPO: &str = "Flybrow/rust-desktop-icons";
const MAX_MSI: u64 = 64 << 20;

pub fn current() -> String {
    std::env::var("RDI_FAKE_VERSION").ok().filter(|_| cfg!(debug_assertions)).unwrap_or_else(|| env!("CARGO_PKG_VERSION").into())
}

pub fn installed(code: u32) -> bool {
    matches!(code, 0 | 1641 | 3010)
}

pub fn failed_install(args: &[String]) -> Option<u32> {
    let at = args.iter().position(|a| a == crate::shell::RELAUNCH_ARG)?;
    args.get(at + 1)?.parse().ok().filter(|&c| !installed(c))
}

pub fn check() -> Res<Option<Release>> {
    let json = net::get(&format!("https://api.github.com/repos/{REPO}/releases/latest"), 1 << 20)?;
    let mut rel = release::from_json(&serde_json::from_slice(&json)?).ok_or("unexpected release format")?;
    if !rel.newer_than(&current()) {
        return Ok(None);
    }
    for (lang, url) in rel.sources.clone() {
        match net::get(&url, 1 << 18).map(|b| String::from_utf8_lossy(&b).into_owned()) {
            Ok(md) => rel.translations.push((lang, notes::parse(&md))),
            Err(e) => crate::report::log(&format!("release notes {lang}: {e}")),
        }
    }
    Ok(Some(rel))
}

pub fn source() -> PathBuf {
    crate::store::root().join("installer")
}

pub fn clean() {
    if cfg!(debug_assertions) {
        return;
    }
    let current = current();
    for e in [env::temp_dir(), source()].iter().flat_map(fs::read_dir).flatten().flatten() {
        if release::stale(&e.file_name().to_string_lossy(), &current) {
            let _ = fs::remove_file(e.path());
        }
    }
}

pub fn download(rel: &Release, progress: impl FnMut(u64, u64) -> bool) -> Res<(PathBuf, fs::File)> {
    let sum = String::from_utf8(net::get(&rel.sum, 1024)?)?;
    let msi = net::stream(&rel.msi, MAX_MSI, progress)?;
    if !release::verify(&msi, &sum) {
        return Err("checksum mismatch".into());
    }
    fs::create_dir_all(source())?;
    let path = source().join(release::package(&rel.label()));
    let _ = fs::remove_file(&path);
    fs::OpenOptions::new().write(true).create_new(true).open(&path)?.write_all(&msi)?;
    let (held, bytes) = crate::store::locked(&path)?;
    if !release::verify(&bytes, &sum) {
        drop(held);
        let _ = fs::remove_file(&path);
        return Err("checksum mismatch".into());
    }
    Ok((path, held))
}

#[cfg(test)]
mod tests {
    #[test]
    fn a_relaunch_after_a_failed_install_reports_its_code() {
        let args = |a: &[&str]| a.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        assert_eq!(super::failed_install(&args(&["rdi", "--relaunch", "1603"])), Some(1603));
        assert_eq!(super::failed_install(&args(&["rdi", "--relaunch", "0"])), None);
        assert_eq!(super::failed_install(&args(&["rdi", "--relaunch"])), None, "the MSI's own relaunch has no code");
        assert_eq!(super::failed_install(&args(&["rdi", "1603"])), None);
    }
}
