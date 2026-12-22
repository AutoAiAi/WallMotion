use super::{cell, label_font, layout, metrics, reload, title_font, update_tab, view};
use crate::domain::side::Side;
use crate::{
    app::{Rename, with},
    domain::names,
    i18n::T,
    report, shell, store,
    win::*,
};
use std::path::PathBuf;
use windows::Win32::{
    Foundation::*,
    Graphics::Gdi::{ClientToScreen, HFONT},
    UI::{
        Input::KeyboardAndMouse::{VK_ESCAPE, VK_RETURN},
        WindowsAndMessaging::*,
    },
};

pub fn key(msg: &MSG) -> bool {
    let k = msg.wParam.0 as u16;
    if msg.message != WM_KEYDOWN || (k != VK_RETURN.0 && k != VK_ESCAPE.0) {
        return false;
    }
    let found = with(|a| a.views.iter().find(|v| v.edit.as_ref().is_some_and(|e| e.0 == msg.hwnd)).map(|v| v.hwnd));
    let Some(parent) = found.flatten() else { return false };
    finish(parent, k == VK_RETURN.0);
    true
}

fn open(h: HWND, r: RECT, text: &str, font: HFONT, target: Rename) {
    let mut p = POINT { x: r.left, y: r.top };
    let _ = unsafe { ClientToScreen(h, &mut p) };
    let at = RECT { left: p.x, top: p.y, right: p.x + r.right - r.left, bottom: p.y + r.bottom - r.top };
    if let Some(e) = edit_popup(h, at, text, font) {
        view(h, |v| v.edit = Some((e, target)));
    }
}

pub(super) fn title(h: HWND) {
    if super::mask(h).is_some_and(|m| m.titles) {
        return;
    }
    let Some((text, tab, font)) = with(|a| {
        let t = a.fence_of(h)?.active();
        let (text, tab) = (t.title.clone(), t.id);
        Some((text, tab, title_font(a, h)))
    })
    .flatten() else {
        return;
    };
    if layout::borderless(h) && view(h, |v| !std::mem::replace(&mut v.reveal, true)) == Some(true) {
        super::render(h);
    }
    let (g, pad, wide) = (layout::geo_now(h), scale(h, 5), scale(h, 220));
    let (x0, y0, x1, _) = g.bar_rect();
    let (left, right) = match g.side {
        Side::Left => (x0 + pad, x0 + wide),
        Side::Right => (x1 - wide, x1 - pad),
        _ => (x0 + pad, x1 - pad),
    };
    open(h, RECT { left, top: y0 + pad, right, bottom: y0 + g.bar - pad }, &text, font, Rename::Title(tab));
}

pub(super) fn label(h: HWND, path: &PathBuf) -> Option<(RECT, String)> {
    let icon = metrics(h).1;
    let g = layout::geo_now(h);
    let shape = super::shape(h, g.grid_w());
    let (text, origin) = with(|a| {
        let flow = layout::flow(a, h, g.grid_w(), shape)?;
        let v = a.view(h)?;
        let i = v.items.iter().position(|it| &it.path == path)?;
        let (x, y) = flow.origin(i);
        Some((String::from_utf16_lossy(&v.items[i].name), g.cell((x, y - v.scroll), (shape.w, shape.h))))
    })
    .flatten()?;
    Some((cell::label_at(origin, shape, icon, |v| scale(h, v)), text))
}

pub(super) fn item(h: HWND, path: &PathBuf) {
    if crate::domain::system::Sys::of(path).is_some() || super::press::locked(h) || super::loader::gap(path) || super::masked(h) {
        return;
    }
    let s = |v| scale(h, v);
    let (Some((r, text)), Some(font)) = (label(h, path), with(|a| label_font(a, h))) else { return };
    open(
        h,
        RECT { top: r.top - s(2), bottom: r.top + s(22), left: r.left - s(10), right: r.right + s(10) },
        &text,
        font,
        Rename::Item(path.clone()),
    );
}

pub(super) fn finish(h: HWND, commit: bool) {
    crate::undo::step(|| commit_edit(h, commit));
}

fn commit_edit(h: HWND, commit: bool) {
    let Some((e, target)) = with(|a| a.view(h)?.edit.take()).flatten() else {
        return;
    };
    let text = take_text(e);
    if !commit {
        return;
    }
    match target {
        Rename::Title(tab) if !text.trim().is_empty() => {
            update_tab(h, tab, |t| t.title = text.trim().chars().filter(|c| !c.is_control()).take(64).collect())
        }
        Rename::Item(path) => {
            let shown = with(|a| a.view(h)?.items.iter().find(|i| i.path == path).map(|i| String::from_utf16_lossy(&i.name))).flatten();
            let file = store::name(&path);
            if let Some(name) = names::renamed(&file, shown.as_deref().unwrap_or(&file), &text) {
                let dest = path.with_file_name(&name);
                let result = if names::reserved(&name) {
                    Err(std::io::Error::from(std::io::ErrorKind::InvalidFilename))
                } else if dest.exists() && !shell::same_path(&dest, &path) {
                    Err(std::io::Error::from(std::io::ErrorKind::AlreadyExists))
                } else {
                    store::rename_new(&path, &dest)
                };
                match result {
                    Ok(()) => {
                        crate::undo::moved(&path, &dest);
                        if crate::app::edit(|a| {
                            a.cfg.reface(&path, &dest);
                            if let Some(t) = a.fence_of(h).map(|f| f.active_mut())
                                && (path.parent() == Some(store::tab_dir(t).as_path())
                                    || t.pin_keys().contains(&crate::domain::pins::key(&path)))
                            {
                                crate::domain::order::rename(&mut t.order, &file, &name);
                            }
                            a.cfg.repin(&path, &dest)
                        }) == Some(true)
                        {
                            crate::keep::soon();
                        }
                        reload(h)
                    }
                    Err(err) => report::alert(T::ErrRename, &format!("{file} → {name} ({err})")),
                }
            }
        }
        Rename::Title(_) => {}
    }
}
