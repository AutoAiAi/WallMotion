use std::{
    ffi::OsStr,
    fs, io,
    path::{Path, PathBuf},
    time::SystemTime,
};
use windows::{
    Win32::Storage::FileSystem::{
        COPY_FILE_FAIL_IF_EXISTS, CopyFileExW, FILE_FLAGS_AND_ATTRIBUTES, FILE_SHARE_READ, MOVE_FILE_FLAGS, MoveFileExW, SetFileAttributesW,
    },
    core::PCWSTR,
};

const TRIES: usize = 100;
pub const PART: &str = ".rdi.part";

pub fn locked(p: &Path) -> io::Result<(fs::File, Vec<u8>)> {
    use std::{io::Read, os::windows::fs::OpenOptionsExt};
    let mut f = fs::OpenOptions::new().read(true).share_mode(FILE_SHARE_READ.0).open(p)?;
    let mut bytes = vec![];
    f.read_to_end(&mut bytes)?;
    Ok((f, bytes))
}

pub fn unique(dir: &Path, name: &OsStr) -> PathBuf {
    unique_by(dir, name, |p| p.exists())
}

pub fn candidates<'a>(dir: &'a Path, name: &'a OsStr) -> impl Iterator<Item = PathBuf> + 'a {
    let p = Path::new(name);
    let stem = p.file_stem().unwrap_or(name).to_string_lossy().into_owned();
    let ext = p.extension().map(|e| format!(".{}", e.to_string_lossy())).unwrap_or_default();
    std::iter::once(dir.join(name)).chain((2..).map(move |n| dir.join(format!("{stem} ({n}){ext}"))))
}

pub fn unique_by(dir: &Path, name: &OsStr, taken: impl Fn(&Path) -> bool) -> PathBuf {
    candidates(dir, name).find(|p| !taken(p)).unwrap_or_else(|| dir.join(name))
}

pub fn put_new(dir: &Path, name: &OsStr, mut put: impl FnMut(&Path) -> io::Result<()>) -> io::Result<PathBuf> {
    let mut lost: Vec<PathBuf> = vec![];
    loop {
        let dst = unique_by(dir, name, |p| p.symlink_metadata().is_ok() || lost.iter().any(|l| l == p));
        match put(&dst) {
            Err(e) if e.kind() == io::ErrorKind::AlreadyExists && lost.len() < TRIES => lost.push(dst),
            r => return r.map(|_| dst),
        }
    }
}

fn long(p: &Path) -> io::Result<Vec<u16>> {
    use std::os::windows::ffi::OsStrExt;
    let full = match (p.parent().filter(|d| !d.as_os_str().is_empty()), p.file_name()) {
        (Some(dir), Some(name)) => std::path::absolute(dir)?.join(name),
        _ => std::path::absolute(p)?,
    };
    let abs: Vec<u16> = full.as_os_str().encode_wide().collect();
    let w = |s: &str| s.encode_utf16().collect::<Vec<u16>>();
    let mut out = if abs.starts_with(&w(r"\\?\")) {
        abs
    } else if let Some(unc) = abs.strip_prefix(&w(r"\\")[..]) {
        [w(r"\\?\UNC\"), unc.to_vec()].concat()
    } else {
        [w(r"\\?\"), abs].concat()
    };
    out.push(0);
    Ok(out)
}

fn os(e: windows::core::Error) -> io::Error {
    let code = e.code().0 as u32;
    if code >> 16 == 0x8007 { io::Error::from_raw_os_error((code & 0xFFFF) as i32) } else { io::Error::other(e) }
}

pub fn rename_new(src: &Path, dst: &Path) -> io::Result<()> {
    let (s, d) = (long(src)?, long(dst)?);
    unsafe { MoveFileExW(PCWSTR(s.as_ptr()), PCWSTR(d.as_ptr()), MOVE_FILE_FLAGS(0)) }.map_err(os)
}

pub fn copy_new(src: &Path, dst: &Path) -> io::Result<()> {
    let (s, d) = (long(src)?, long(dst)?);
    unsafe { CopyFileExW(PCWSTR(s.as_ptr()), PCWSTR(d.as_ptr()), None, None, None, COPY_FILE_FAIL_IF_EXISTS) }.map_err(os)
}

fn delete(p: &Path) -> io::Result<()> {
    fs::remove_file(p).or_else(|e| {
        let mut perm = fs::symlink_metadata(p)?.permissions();
        if !perm.readonly() {
            return Err(e);
        }
        #[allow(clippy::permissions_set_readonly_false)]
        perm.set_readonly(false);
        fs::set_permissions(p, perm)?;
        fs::remove_file(p)
    })
}

#[derive(Default)]
struct Copied {
    made: Vec<PathBuf>,
    files: Vec<(PathBuf, PathBuf, u64, Option<SystemTime>)>,
    dirs: Vec<PathBuf>,
    kept: Vec<PathBuf>,
    attrs: Vec<(PathBuf, u32)>,
}

fn copy_all(src: &Path, dst: &Path, c: &mut Copied) -> io::Result<()> {
    let m = fs::symlink_metadata(src)?;
    if m.file_type().is_symlink() {
        c.kept.push(src.to_path_buf());
        return Ok(());
    }
    if !m.is_dir() {
        copy_new(src, dst)?;
        c.made.push(dst.to_path_buf());
        c.files.push((src.to_path_buf(), dst.to_path_buf(), m.len(), m.modified().ok()));
        return Ok(());
    }
    fs::create_dir(dst)?;
    c.made.push(dst.to_path_buf());
    c.dirs.push(src.to_path_buf());
    for e in fs::read_dir(src)? {
        let e = e?;
        copy_all(&e.path(), &dst.join(e.file_name()), c)?;
    }
    let attrs = std::os::windows::fs::MetadataExt::file_attributes(&m) & 0x7;
    if attrs != 0 {
        c.attrs.push((dst.to_path_buf(), attrs));
    }
    Ok(())
}

pub(super) fn copying(e: io::Error) -> io::Error {
    if e.kind() == io::ErrorKind::AlreadyExists { io::Error::other(e) } else { e }
}

fn rmdir(p: &Path) -> io::Result<()> {
    fs::remove_dir(p).or_else(|e| {
        let mut perm = fs::symlink_metadata(p)?.permissions();
        if !perm.readonly() || fs::read_dir(p)?.next().is_some() {
            return Err(e);
        }
        #[allow(clippy::permissions_set_readonly_false)]
        perm.set_readonly(false);
        fs::set_permissions(p, perm)?;
        fs::remove_dir(p)
    })
}

fn unmake(made: &[PathBuf]) {
    for p in made.iter().rev() {
        let _ = if p.is_dir() { rmdir(p) } else { delete(p) };
    }
}

fn staged(dst: &Path) -> io::Result<PathBuf> {
    let (dir, name) = (dst.parent().ok_or(io::ErrorKind::InvalidInput)?, dst.file_name().ok_or(io::ErrorKind::InvalidInput)?);
    let mut part = name.to_os_string();
    part.push(PART);
    Ok(unique_by(dir, &part, |p| p.symlink_metadata().is_ok()))
}

pub(super) fn relocate(src: &Path, dst: &Path) -> io::Result<()> {
    if fs::symlink_metadata(src)?.file_type().is_symlink() {
        return Err(io::ErrorKind::Unsupported.into());
    }
    let (tmp, mut c) = (staged(dst)?, Copied::default());
    if let Err(e) = copy_all(src, &tmp, &mut c).map_err(copying).and_then(|_| rename_new(&tmp, dst)) {
        unmake(&c.made);
        return Err(e);
    }
    let real =
        |p: &PathBuf| p.strip_prefix(&tmp).map_or(p.clone(), |r| if r.as_os_str().is_empty() { dst.to_path_buf() } else { dst.join(r) });
    c.made = c.made.iter().map(real).collect();
    for (from, to, len, time) in std::mem::take(&mut c.files).into_iter().map(|(f, t, l, m)| (f, real(&t), l, m)) {
        let same = fs::symlink_metadata(&from).is_ok_and(|m| m.len() == len && m.modified().ok() == time);
        if !same || delete(&from).is_err() {
            let _ = delete(&to);
            c.kept.push(from);
        }
    }
    for d in c.dirs.iter().rev() {
        let _ = rmdir(d);
    }
    if c.kept.is_empty() && fs::read_dir(src).is_ok_and(|mut r| r.next().is_some()) {
        c.kept.push(src.to_path_buf());
    }
    if c.kept.is_empty() {
        for (d, a) in &c.attrs {
            let _ = unsafe { SetFileAttributesW(PCWSTR(crate::win::wide_path(&real(d)).as_ptr()), FILE_FLAGS_AND_ATTRIBUTES(*a)) };
        }
        return Ok(());
    }
    for p in c.made.iter().rev().filter(|p| p.is_dir()) {
        let _ = rmdir(p);
    }
    if dst.exists() {
        crate::undo::forget();
    }
    let names: Vec<String> = c.kept.iter().map(|p| super::name(p)).collect();
    Err(io::Error::other(format!("kept in place, changed or linked: {}", names.join(", "))))
}

fn canon(p: &Path) -> PathBuf {
    let mut cur = p.to_path_buf();
    let mut rest = vec![];
    loop {
        if let Ok(c) = fs::canonicalize(&cur) {
            return rest.iter().rev().fold(c, |acc, n| acc.join(n));
        }
        match (cur.file_name().map(|n| n.to_os_string()), cur.parent().map(Path::to_path_buf)) {
            (Some(name), Some(up)) => {
                rest.push(name);
                cur = up;
            }
            _ => return p.to_path_buf(),
        }
    }
}

pub(super) fn inside(dir: &Path, src: &Path) -> bool {
    canon(dir).starts_with(canon(src))
}

pub fn synced(tmp: &Path, bytes: &[u8]) -> io::Result<()> {
    let mut f = fs::File::create(tmp)?;
    io::Write::write_all(&mut f, bytes)?;
    f.sync_all()
}

pub fn busy(e: &io::Error) -> bool {
    matches!(e.raw_os_error(), Some(32 | 33))
}

pub fn move_into(src: &Path, dir: &Path) -> io::Result<PathBuf> {
    move_named(src, dir, src.file_name().ok_or(io::ErrorKind::InvalidInput)?)
}

pub fn move_named(src: &Path, dir: &Path, name: &OsStr) -> io::Result<PathBuf> {
    if src.is_dir() && inside(dir, src) {
        return Err(io::ErrorKind::InvalidInput.into());
    }
    fs::create_dir_all(dir)?;
    let dst = put_new(dir, name, |dst| {
        rename_new(src, dst).or_else(|e| if e.kind() == io::ErrorKind::CrossesDevices { relocate(src, dst) } else { Err(e) })
    })?;
    crate::shell::notify_moved(src, &dst);
    crate::undo::moved(src, &dst);
    crate::app::refaced(src, &dst);
    Ok(dst)
}

pub fn evacuate(dir: &Path, to: &Path) -> (Vec<(PathBuf, PathBuf)>, Vec<String>) {
    evacuate_with(dir, to, |_| {})
}

pub fn evacuate_with(dir: &Path, to: &Path, mut each: impl FnMut(&Path)) -> (Vec<(PathBuf, PathBuf)>, Vec<String>) {
    let (mut moved, mut errors) = (vec![], vec![]);
    let entries = match fs::read_dir(dir) {
        Ok(r) => r,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return (moved, errors),
        Err(e) => return (moved, vec![format!("{} ({e})", dir.display())]),
    };
    for e in entries {
        match e.map(|e| e.path()) {
            Ok(p) => match move_into(&p, to) {
                Ok(n) => {
                    each(&n);
                    moved.push((p, n))
                }
                Err(err) => errors.push(format!("{} ({err})", super::name(&p))),
            },
            Err(err) => errors.push(format!("{} ({err})", dir.display())),
        }
    }
    if errors.is_empty() {
        let _ = rmdir(dir);
    }
    (moved, errors)
}
