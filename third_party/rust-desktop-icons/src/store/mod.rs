mod files;

use crate::domain::{Config, Tab};
#[cfg(test)]
use files::copying;
pub use files::{
    PART, busy, candidates, copy_new, evacuate, evacuate_with, locked, move_into, move_named, put_new, rename_new, synced, unique,
    unique_by,
};
#[cfg(test)]
use files::{inside, relocate};
use std::{
    env, fs, io,
    path::{Path, PathBuf},
    sync::Mutex,
    thread,
    time::{Duration, SystemTime, UNIX_EPOCH},
};

#[derive(Debug, PartialEq)]
pub enum Damage {
    SetAside(PathBuf),
    Held(PathBuf),
}

static HELD: Mutex<Option<PathBuf>> = Mutex::new(None);
static GOOD: Mutex<Vec<PathBuf>> = Mutex::new(Vec::new());
type Stamp = Option<(u64, SystemTime)>;
static LAST: Mutex<Vec<(PathBuf, u64, Stamp)>> = Mutex::new(Vec::new());

fn stamp(p: &Path) -> Stamp {
    fs::metadata(p).ok().and_then(|m| Some((m.len(), m.modified().ok()?)))
}

pub fn root() -> PathBuf {
    env::var_os("LOCALAPPDATA").map_or_else(env::temp_dir, PathBuf::from).join("RustDesktopIcons")
}

pub fn fence_dir(id: u64) -> PathBuf {
    root().join("fences").join(id.to_string())
}

pub fn tab_dir(t: &Tab) -> PathBuf {
    t.portal.clone().unwrap_or_else(|| fence_dir(t.id))
}

pub fn load() -> (Config, Option<Damage>) {
    let (mut c, damage) = load_from(&root());
    if cfg!(debug_assertions) && std::env::var_os("RDI_GLASS").is_some() {
        c.look.glass = true;
        c.fences.iter_mut().for_each(|f| f.look.glass = true);
    }
    (c, damage)
}

pub fn save(c: &Config) -> io::Result<()> {
    save_to(&root(), c)
}

#[cfg(test)]
fn parse(p: &Path) -> Option<Config> {
    Config::parse(&fs::read(p).ok()?).ok()
}

fn read(p: &Path) -> io::Result<Vec<u8>> {
    let mut last = fs::read(p);
    for _ in 0..10 {
        match &last {
            Err(e) if e.kind() != io::ErrorKind::NotFound => thread::sleep(Duration::from_millis(200)),
            _ => break,
        }
        last = fs::read(p);
    }
    last
}

fn good(main: &Path, ok: Option<bool>) -> bool {
    let mut g = GOOD.lock().unwrap_or_else(|e| e.into_inner());
    if let Some(ok) = ok {
        g.retain(|p| p != main);
        g.extend(ok.then(|| main.to_path_buf()));
    }
    g.iter().any(|p| p == main)
}

fn hold(main: PathBuf) -> Option<Damage> {
    *HELD.lock().unwrap_or_else(|e| e.into_inner()) = Some(main.clone());
    Some(Damage::Held(main))
}

fn aside(dir: &Path, name: &str) -> PathBuf {
    let secs = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs());
    dir.join(format!("{name}.bad-{secs}"))
}

fn load_from(dir: &Path) -> (Config, Option<Damage>) {
    let (main, bak) = (dir.join("config.json"), dir.join("config.json.bak"));
    let backup = || match read(&bak) {
        Err(e) if e.kind() != io::ErrorKind::NotFound => Err(e),
        b => Ok(b.ok().and_then(|b| Config::parse(&b).ok())),
    };
    let spare = |c: Option<Config>| c.unwrap_or(Config { keep_on_desktop: false, ..Config::default() }).sanitized();
    let rescue = |damage: Option<Damage>| match backup() {
        Err(_) => (spare(None), hold(main.clone())),
        Ok(c) => (spare(c), damage),
    };
    good(&main, Some(false));
    let bytes = match read(&main) {
        Err(e) if e.kind() == io::ErrorKind::NotFound && !bak.exists() => return (Config::default().sanitized(), None),
        Err(e) if e.kind() == io::ErrorKind::NotFound => {
            return match backup() {
                Err(_) => (spare(None), hold(main)),
                Ok(Some(c)) => (spare(Some(c)), None),
                Ok(None) => {
                    let damage = Some(aside(dir, "config.json.bak")).filter(|b| fs::rename(&bak, b).is_ok());
                    (spare(None), damage.map(Damage::SetAside))
                }
            };
        }
        Err(_) => return rescue(hold(main.clone())),
        Ok(b) => b,
    };
    if let Ok(c) = Config::parse(&bytes) {
        good(&main, Some(true));
        return (c.sanitized(), None);
    }
    let bad = aside(dir, "config.json");
    match fs::rename(&main, &bad) {
        Ok(()) => rescue(Some(Damage::SetAside(bad))),
        Err(_) => rescue(hold(main.clone())),
    }
}

fn save_to(dir: &Path, c: &Config) -> io::Result<()> {
    if HELD.lock().unwrap_or_else(|e| e.into_inner()).as_deref() == Some(&dir.join("config.json")) {
        return Err(io::Error::other("config.json is kept as it was: restart to save again"));
    }
    fs::create_dir_all(dir)?;
    let (tmp, main) = (dir.join("config.json.tmp"), dir.join("config.json"));
    let bytes = serde_json::to_vec_pretty(c)?;
    let hash = {
        use std::hash::{Hash, Hasher};
        let mut h = std::hash::DefaultHasher::new();
        bytes.hash(&mut h);
        h.finish()
    };
    let mut last = LAST.lock().unwrap_or_else(|e| e.into_inner());
    let same = last.iter().any(|(p, h, s)| *p == main && *h == hash && s.is_some() && *s == stamp(&main));
    if same && dir.join("config.json.bak").exists() {
        return Ok(());
    }
    synced(&tmp, &bytes)?;
    crate::perf::mark("save", 0, bytes.len() as f64);
    if good(&main, None)
        && let Err(e) = fs::copy(&main, dir.join("config.json.bak"))
    {
        crate::report::log(&format!("config.json.bak not updated: {e}"));
    }
    fs::rename(tmp, &main)?;
    good(&main, Some(true));
    last.retain(|(p, _, _)| *p != main);
    last.push((main.clone(), hash, stamp(&main)));
    Ok(())
}

pub fn in_fences(p: &Path) -> bool {
    p.parent().and_then(Path::parent).is_some_and(|q| crate::shell::same_path(q, &root().join("fences")))
}

pub fn ensure(dirs: &[PathBuf]) -> Vec<String> {
    dirs.iter().filter_map(|d| fs::create_dir_all(d).err().map(|e| format!("{} ({e})", d.display()))).collect()
}

pub fn tab_dirs() -> io::Result<Vec<PathBuf>> {
    let entries = match fs::read_dir(root().join("fences")) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(vec![]),
        r => r?,
    };
    let paths = entries.map(|e| e.map(|e| e.path())).collect::<io::Result<Vec<_>>>()?;
    Ok(paths.into_iter().filter(|p| p.is_dir()).collect())
}

fn ids(filled: bool) -> Vec<u64> {
    tab_dirs()
        .unwrap_or_default()
        .iter()
        .filter(|d| !filled || fs::read_dir(d).is_ok_and(|mut r| r.next().is_some()))
        .filter_map(|d| d.file_name()?.to_str()?.parse().ok())
        .collect()
}

pub fn dir_ids() -> Vec<u64> {
    ids(false)
}

pub fn filled_dirs() -> Vec<u64> {
    ids(true)
}

pub fn drop_parts(dirs: &[PathBuf]) -> Vec<PathBuf> {
    let parts = dirs.iter().flat_map(|d| fs::read_dir(d).into_iter().flatten().flatten()).map(|e| e.path());
    let parts: Vec<PathBuf> = parts.filter(|p| part(&name(p))).collect();
    parts.into_iter().filter(|p| if p.is_dir() { fs::remove_dir_all(p) } else { fs::remove_file(p) }.is_ok()).collect()
}

fn part(name: &str) -> bool {
    let stem = |s: &str| s.strip_suffix(')').and_then(|s| s.rsplit_once(".rdi (")).is_some_and(|(_, n)| n.parse::<u32>().is_ok());
    name.ends_with(PART) || name.strip_suffix(".part").is_some_and(stem)
}

pub fn name(p: &Path) -> String {
    p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()
}

fn ours(name: &str) -> bool {
    name.starts_with("config.json")
        || name == "icons.hidden"
        || name == "keep.journal"
        || name.ends_with(".log")
        || name.ends_with(".log.old")
        || name.starts_with("rdi_hook-")
        || name.starts_with(crate::update::PACKAGE) && name.ends_with(".msi")
}

fn clear(dir: &Path) {
    for p in fs::read_dir(dir).into_iter().flatten().flatten().map(|e| e.path()) {
        if p.is_file() && ours(&name(&p)) {
            let _ = fs::remove_file(&p);
        }
    }
    let _ = fs::remove_dir(dir);
}

pub fn remove_app_files() {
    let r = root();
    let _ = fs::remove_dir(r.join("fences"));
    clear(&r.join("hook"));
    clear(&r.join("installer"));
    clear(&r);
}

#[cfg(test)]
mod tests;
#[cfg(test)]
mod tests_paths;
