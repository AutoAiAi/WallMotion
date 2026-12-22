use crate::{store, win::wide_path};
use std::{
    ffi::OsStr,
    path::{Path, PathBuf},
};
use windows::{
    Win32::{
        System::Com::{CLSCTX_INPROC_SERVER, CoCreateInstance, IPersistFile, STGM_READ},
        UI::Shell::{IShellLinkW, ShellLink},
    },
    core::*,
};

pub fn link_target(p: &Path) -> Option<String> {
    link_info(p).map(|(t, _)| t)
}

pub fn link_info(p: &Path) -> Option<(String, Option<String>)> {
    let ext = p.extension()?.to_ascii_lowercase();
    if ext == "url" {
        let text = std::fs::read_to_string(p).ok()?;
        return text.lines().find_map(|l| l.strip_prefix("URL=")).map(|u| (u.to_string(), None));
    }
    let (path, args, _) = shortcut(p)?;
    Some((format!("{path} {args}"), Some(path)))
}

pub fn located(p: &Path) -> PathBuf {
    let target = shortcut(p).map(|(t, _, _)| t);
    target.filter(|t| reachable(super::remote(t), || Path::new(t).exists())).map_or_else(|| p.to_path_buf(), PathBuf::from)
}

fn reachable(remote: bool, exists: impl FnOnce() -> bool) -> bool {
    remote || exists()
}

fn browsable(args: &str, attrs: u32, remote: bool, is_dir: impl FnOnce() -> bool) -> bool {
    let dir = attrs & windows::Win32::Storage::FileSystem::FILE_ATTRIBUTE_DIRECTORY.0 != 0;
    args.trim().is_empty() && (attrs == 0 || dir) && if remote { dir } else { is_dir() }
}

pub fn folder_target(p: &Path) -> Option<PathBuf> {
    let (path, args, attrs) = shortcut(p)?;
    let d = PathBuf::from(&path);
    browsable(&args, attrs, super::remote(&path), || d.is_dir()).then_some(d)
}

fn shortcut(p: &Path) -> Option<(String, String, u32)> {
    if !p.extension().is_some_and(|e| e.eq_ignore_ascii_case("lnk")) {
        return None;
    }
    let text = |buf: &[u16]| String::from_utf16_lossy(crate::win::until_nul(buf));
    unsafe {
        let link: IShellLinkW = CoCreateInstance(&ShellLink, None, CLSCTX_INPROC_SERVER).ok()?;
        link.cast::<IPersistFile>().ok()?.Load(PCWSTR(wide_path(p).as_ptr()), STGM_READ).ok()?;
        let (mut path, mut found) = ([0u16; 1024], windows::Win32::Storage::FileSystem::WIN32_FIND_DATAW::default());
        link.GetPath(&mut path, &mut found, 0).ok()?;
        let mut args = [0u16; 1024];
        let _ = link.GetArguments(&mut args);
        Some((text(&path), text(&args), found.dwFileAttributes))
    }
}

fn existing(dir: &Path, name: &OsStr, same: impl Fn(&Path) -> bool) -> Option<PathBuf> {
    store::candidates(dir, name).take_while(|p| p.exists()).find(|p| same(p))
}

pub fn link_into(target: &Path, dir: &Path) -> Result<PathBuf> {
    let ext = target.extension().map(|e| e.to_ascii_lowercase());
    if ext.as_ref().is_some_and(|e| e == "lnk" || e == "url") {
        let name = target.file_name().unwrap_or_default();
        let wanted = link_target(target);
        if let Some(dst) = existing(dir, name, |p| wanted.is_some() && link_target(p) == wanted) {
            return Ok(dst);
        }
        let dst = store::put_new(dir, name, |d| store::copy_new(target, d))?;
        crate::undo::created(&dst);
        return Ok(dst);
    }
    let name = format!("{}.lnk", target.file_name().unwrap_or_default().to_string_lossy());
    if let Some(dst) = existing(dir, name.as_ref(), |p| shortcut(p).is_some_and(|(t, _, _)| super::same_path(Path::new(&t), target))) {
        return Ok(dst);
    }
    let tmp = store::unique(dir, format!("{name}{}", store::PART).as_ref());
    let saved = unsafe {
        CoCreateInstance::<_, IShellLinkW>(&ShellLink, None, CLSCTX_INPROC_SERVER).and_then(|link| {
            link.SetPath(PCWSTR(wide_path(target).as_ptr()))?;
            if let Some(parent) = target.parent() {
                link.SetWorkingDirectory(PCWSTR(wide_path(parent).as_ptr()))?;
            }
            link.cast::<IPersistFile>()?.Save(PCWSTR(wide_path(&tmp).as_ptr()), true)
        })
    };
    let dst = saved.map_err(Into::into).and_then(|_| store::put_new(dir, name.as_ref(), |d| store::rename_new(&tmp, d)));
    let dst = dst.inspect_err(|_| {
        let _ = std::fs::remove_file(&tmp);
    })?;
    crate::undo::created(&dst);
    Ok(dst)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::shell::same_path;
    use std::fs;
    use windows::Win32::System::Com::{COINIT_APARTMENTTHREADED, CoInitializeEx};

    #[test]
    fn links_and_copies_shortcuts() {
        let d = std::env::temp_dir().join(format!("rdi-test-lnk-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        let target = d.join("app.txt");
        fs::write(&target, "x").unwrap();
        let _ = unsafe { CoInitializeEx(None, COINIT_APARTMENTTHREADED) };
        let out = d.join("out");
        fs::create_dir_all(&out).unwrap();
        let lnk = link_into(&target, &out).unwrap();
        assert_eq!(lnk, out.join("app.txt.lnk"));
        assert!(fs::metadata(&lnk).unwrap().len() > 0);
        assert_eq!(link_into(&target, &out).unwrap(), lnk);
        assert_eq!(fs::read_dir(&out).unwrap().count(), 1);
        fs::create_dir_all(d.join("other")).unwrap();
        let twin = d.join("other").join("app.txt");
        fs::write(&twin, "y").unwrap();
        let second = link_into(&twin, &out).unwrap();
        assert_eq!(
            (second.clone(), link_into(&twin, &out).unwrap(), link_into(&target, &out).unwrap()),
            (out.join("app.txt (2).lnk"), second.clone(), lnk.clone())
        );
        let copies = d.join("copies");
        fs::create_dir_all(&copies).unwrap();
        let copied = link_into(&lnk, &copies).unwrap();
        assert_eq!((copied.clone(), link_into(&lnk, &copies).unwrap()), (copies.join("app.txt.lnk"), copies.join("app.txt.lnk")));
        let alt = d.join("alt").join("app.txt.lnk");
        fs::create_dir_all(d.join("alt")).unwrap();
        fs::copy(&second, &alt).unwrap();
        assert_eq!(link_into(&alt, &copies).unwrap(), copies.join("app.txt (2).lnk"));
        assert_eq!((fs::read_dir(&out).unwrap().count(), fs::read_dir(&copies).unwrap().count()), (2, 2));
        assert!(same_path(&out, Path::new(&out.to_string_lossy().to_uppercase())));
        assert!(target.exists());
        assert_eq!(folder_target(&lnk), None);
        let dir = d.join("folder");
        fs::create_dir_all(&dir).unwrap();
        let to_dir = link_into(&dir, &out).unwrap();
        assert!(folder_target(&to_dir).is_some_and(|t| same_path(&t, &dir)));
        assert_eq!(folder_target(&dir), None);
        fs::remove_dir_all(&dir).unwrap();
        assert_eq!(folder_target(&to_dir), None);
        fs::remove_dir_all(d).unwrap();
    }

    #[test]
    fn a_network_shortcut_is_never_checked_on_the_ui_thread() {
        let offline = || -> bool { panic!("the share was touched and the app froze") };
        assert!(browsable("", 0x10, true, offline), "a folder recorded in the shortcut opens inside the fence");
        assert!(!browsable("", 0, true, offline) && !browsable("", 0x20, true, offline));
        assert!(browsable("", 0, false, || true) && !browsable("-x", 0x10, false, || true));
        assert!(reachable(true, offline), "Open file location trusts a network target instead of waiting for the share");
        assert!(reachable(false, || true) && !reachable(false, || false));
    }

    #[test]
    fn a_shortcut_with_arguments_points_to_its_program() {
        let d = std::env::temp_dir().join(format!("rdi-test-args-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        let (exe, lnk) = (d.join("game.exe"), d.join("Game.lnk"));
        fs::write(&exe, "x").unwrap();
        let _ = unsafe { CoInitializeEx(None, COINIT_APARTMENTTHREADED) };
        unsafe {
            let link: IShellLinkW = CoCreateInstance(&ShellLink, None, CLSCTX_INPROC_SERVER).unwrap();
            link.SetPath(PCWSTR(wide_path(&exe).as_ptr())).unwrap();
            link.SetArguments(w!("--profile 2")).unwrap();
            link.cast::<IPersistFile>().unwrap().Save(PCWSTR(wide_path(&lnk).as_ptr()), true).unwrap();
        }
        assert!(same_path(&located(&lnk), &exe), "Open file location shows the program, not the shortcut");
        assert!(same_path(&located(&exe), &exe));
        fs::remove_dir_all(d).unwrap();
    }
}
