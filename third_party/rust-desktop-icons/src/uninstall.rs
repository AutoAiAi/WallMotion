use crate::{
    i18n::{self, T},
    report,
    shell::{self, hide::Desk},
    store,
    win::msgbox,
};
use windows::Win32::{
    System::Com::{COINIT_APARTMENTTHREADED, CoInitializeEx},
    UI::WindowsAndMessaging::{MB_ICONWARNING, MB_OK},
};

pub fn run() {
    let _ = unsafe { CoInitializeEx(None, COINIT_APARTMENTTHREADED) };
    shell::set_autostart(false);
    crate::visibility::recover();
    let (cfg, _) = store::load();
    crate::app::desk_icons::restore_all(&cfg);
    if cfg.desk_flags.is_some() {
        match Desk::open() {
            Some(d) => {
                d.sync(&[], None, &[]);
                cfg.desk_flags.iter().for_each(|f| d.set_flags(*f));
            }
            None => report::log("uninstall: cannot reach the desktop view to show hidden icons"),
        }
    }
    let fences = store::root().join("fences");
    store::drop_parts(&store::tab_dirs().unwrap_or_default());
    let errors: Vec<String> = match (store::tab_dirs(), shell::desktop()) {
        (Err(e), _) => vec![format!("{} ({e})", fences.display())],
        (Ok(dirs), _) if dirs.is_empty() => vec![],
        (Ok(dirs), Some(desk)) => dirs.iter().flat_map(|d| store::evacuate(d, &desk).1).collect(),
        (Ok(_), None) => vec![fences.display().to_string()],
    };
    if errors.is_empty() && store::tab_dirs().is_ok_and(|d| d.is_empty()) {
        return store::remove_app_files();
    }
    let lang = i18n::resolve(cfg.lang.as_deref(), shell::locale());
    let text = i18n::get(lang, T::ErrDelete).replace("{}", &errors.iter().take(10).cloned().collect::<Vec<_>>().join("\n"));
    report::log(&text);
    msgbox(None, &text, MB_OK | MB_ICONWARNING, i18n::rtl(lang));
}
