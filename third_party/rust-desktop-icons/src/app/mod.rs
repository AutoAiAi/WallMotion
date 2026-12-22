pub mod desk_icons;
mod faces;
mod fences;
mod instance;
mod res;
pub use res::{installed_fonts, make as res_font, note_font};
pub mod screens;
pub mod theme;
mod view;

use crate::{
    domain::{Config, Fence},
    fence,
    i18n::{self, T},
    report, rules, settings, shell, store, tray,
    win::*,
};
pub use fences::{duplicate, new_fence, new_note, new_portal, rebuild, recover, register_verb, reopen};
use std::{
    cell::RefCell,
    collections::HashSet,
    path::{Path, PathBuf},
};
pub use view::{Filter, Item, Note, Rename, View};
use windows::{
    Win32::{
        Foundation::*,
        Graphics::Gdi::{HBITMAP, HFONT},
        System::Ole::OleInitialize,
        UI::{HiDpi::*, Shell::*, WindowsAndMessaging::*},
    },
    core::*,
};

pub struct App {
    pub cfg: Config,
    pub views: Vec<View>,
    fonts: faces::Faces<HFONT>,
    glyphs: Vec<(char, HBITMAP)>,
    pub taskbar: u32,
    pub seen: Option<HashSet<PathBuf>>,
    pub desk: Vec<shell::Watch>,
    pub panel: Option<settings::Panel>,
    pub dialog: Option<crate::dialog::Dialog>,
    pub sys_drag: Vec<crate::domain::system::Sys>,
    save_error: Option<String>,
    save_reported: bool,
}

impl App {
    pub fn new(cfg: Config, taskbar: u32) -> App {
        App {
            cfg,
            views: vec![],
            fonts: faces::Faces::new(256),
            glyphs: vec![],
            taskbar,
            seen: None,
            desk: vec![],
            panel: None,
            dialog: None,
            sys_drag: vec![],
            save_error: None,
            save_reported: false,
        }
    }

    pub fn lang(&self) -> usize {
        i18n::resolve(self.cfg.lang.as_deref(), shell::locale())
    }

    pub fn t(&self, k: T) -> &'static str {
        i18n::get(self.lang(), k)
    }

    pub fn rtl(&self) -> bool {
        i18n::rtl(self.lang())
    }

    pub fn view(&mut self, h: HWND) -> Option<&mut View> {
        self.views.iter_mut().find(|v| v.hwnd == h)
    }

    pub fn fence(&mut self, id: u64) -> Option<&mut Fence> {
        self.cfg.fence_mut(id)
    }

    pub fn fence_of(&mut self, h: HWND) -> Option<&mut Fence> {
        let id = self.view(h)?.id;
        self.fence(id)
    }

    pub fn save(&mut self) {
        match store::save(&self.cfg) {
            Err(e) => {
                report::log(&format!("save failed: {e}"));
                self.save_error.get_or_insert(e.to_string());
            }
            Ok(()) => self.save_reported = false,
        }
    }
}

pub fn save_now() {
    fence::save_notes();
    with(|a| a.save());
    check_save();
}

pub fn check_save() {
    if let Some(e) = with(|a| a.save_error.take().filter(|_| !std::mem::replace(&mut a.save_reported, true))).flatten() {
        report::alert(T::ErrSave, &e);
    }
}

pub fn refaced(from: &Path, to: &Path) {
    if with(|a| a.cfg.face(from).is_some()) == Some(true) {
        edit(|a| a.cfg.reface(from, to));
    }
}

thread_local! {
    static HELD: std::cell::Cell<(u32, bool)> = const { std::cell::Cell::new((0, false)) };
}

pub fn batched<R>(f: impl FnOnce() -> R) -> R {
    HELD.set((HELD.get().0 + 1, HELD.get().1));
    let out = f();
    let (depth, owed) = HELD.get();
    HELD.set((depth - 1, owed && depth > 1));
    if depth == 1 && owed {
        with(|a| a.save());
        check_save();
    }
    out
}

pub fn edit<R>(f: impl FnOnce(&mut App) -> R) -> Option<R> {
    let held = HELD.get().0 > 0;
    let out = with(|a| {
        let out = f(a);
        if held {
            HELD.set((HELD.get().0, true));
        } else {
            a.save();
        }
        out
    });
    check_save();
    out
}

pub fn change(f: impl FnOnce(&mut Config)) {
    edit(|a| f(&mut a.cfg));
}

thread_local! {
    static APP: RefCell<Option<App>> = const { RefCell::new(None) };
}

pub fn text(k: crate::i18n::T) -> String {
    with(|a| a.t(k).to_string()).unwrap_or_default()
}

pub fn with<R>(f: impl FnOnce(&mut App) -> R) -> Option<R> {
    APP.with(|a| a.try_borrow_mut().ok()?.as_mut().map(f))
}

pub fn run() {
    if std::env::args().any(|a| a == shell::UNINSTALL_ARG) {
        return crate::uninstall::run();
    }
    #[cfg(debug_assertions)]
    if let Some(ms) = std::env::var("RDI_CRASH_MS").ok().and_then(|v| v.parse().ok()) {
        std::thread::spawn(move || {
            std::thread::sleep(std::time::Duration::from_millis(ms));
            unsafe { windows::Win32::System::Diagnostics::Debug::RaiseException(0xC000_0005, 0, None) };
        });
    }
    unsafe {
        let _ = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        let has = |arg| std::env::args().any(|a| a == arg);
        let (relaunch, ask) = (has(shell::RELAUNCH_ARG), tray::Ask::from(has(shell::NEW_ARG), has(shell::PORTAL_ARG)));
        let Some(_mutex) = instance::claim(relaunch) else {
            if !relaunch {
                tray::request(ask);
            }
            return;
        };
        report::install_panic_hook();
        report::log(if relaunch { "started after an update" } else { "started" });
        if let Err(e) = OleInitialize(None) {
            report::log(&format!("OLE unavailable: {e}"));
        }
        register(fence::CLASS, Some(fence::proc));
        settings::register_class();
        crate::layered::menu::register_class();
        crate::message::register_class();
        fence::register_classes();
        crate::dialog::register_class();
        crate::keep::cover::register_class();
        crate::visibility::register_class();
        crate::search::register_class();
        let Some(tray) = tray::create() else { return report::log("cannot create the tray window") };
        let existed = store::root().join("config.json").exists();
        let (cfg, damaged) = store::load();
        std::thread::spawn(crate::update::clean);
        let stopped = shell::sync_autostart(cfg.autostart) != cfg.autostart;
        tray::updates::enable(cfg.auto_update);
        let taskbar = RegisterWindowMessageW(w!("TaskbarCreated"));
        crate::win::allow(tray, &[taskbar]);
        APP.with(|a| *a.borrow_mut() = Some(App::new(cfg, taskbar)));
        if matches!(damaged, Some(store::Damage::Held(_))) {
            with(|a| a.save_reported = true);
        }
        if stopped {
            change(|c| c.autostart = false);
        }
        theme::apply(false);
        tray::add_icon(tray);
        recover();
        crate::keep::resume();
        crate::keep::sync(false);
        screens::adapt();
        rebuild();
        match damaged {
            Some(store::Damage::SetAside(bad)) => report::alert(T::ErrConfig, &bad.display().to_string()),
            Some(store::Damage::Held(main)) => report::alert(T::ErrConfigHeld, &main.display().to_string()),
            None => {}
        }
        desk_icons::hide_placed();
        crate::keep::offer_cloud();
        rules::watch(tray);
        register_verb();
        let tabs = with(|a| a.cfg.fences.iter().flat_map(|f| &f.tabs).filter(|t| t.files()).map(store::tab_dir).collect::<Vec<_>>());
        shell::menu::warm(shell::desktop().into_iter().chain(tabs.unwrap_or_default()).collect());
        crate::visibility::recover();
        crate::visibility::hotkeys::register();
        crate::visibility::hotkeys::warn();
        crate::visibility::sync_dblclick();
        crate::visibility::privacy::sync(false);
        tray::launch(tray, ask);
        crate::whatsnew::show(existed);
        if let Some(code) = crate::update::failed_install(&std::env::args().collect::<Vec<_>>()) {
            tray::updates::install_failed(code);
        }
        tray::updates::spawn(tray);
        let mut msg = MSG::default();
        while GetMessageW(&mut msg, None, 0, 0).as_bool() {
            if !crate::visibility::key(&msg) && !fence::key(&msg) {
                let _ = TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        crate::fence::commit_edits();
        crate::keep::drain();
        crate::visibility::shutdown();
        crate::keep::shutdown();
        let _ = tray::icon(tray, NIM_DELETE);
        save_now();
        APP.with(|a| a.borrow_mut().take());
    }
}
