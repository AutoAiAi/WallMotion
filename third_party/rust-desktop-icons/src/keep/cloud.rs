use crate::{
    app::{change, with},
    domain::cloud,
    i18n::T,
    report, shell, tray,
};

pub fn offer() {
    let Some(desk) = shell::desktop() else { return };
    if with(|a| a.cfg.ask_cloud(cloud::synced(&desk, &shell::cloud_roots()))) != Some(true) {
        return;
    }
    report::log(&format!("the Desktop ({}) is synced by OneDrive", desk.display()));
    let keep = tray::hwnd().is_some_and(|t| report::confirm(t, T::CloudKeep));
    change(|c| c.cloud_asked = true);
    if keep {
        super::toggle();
    }
}
