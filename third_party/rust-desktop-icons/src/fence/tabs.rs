use super::{TABS, WM_CHANGED, actions, fence_of, layout, loader, read, reload, to_client, update, update_tab, view, window};
use crate::{
    app::with,
    domain::{Tab, grid, system::Sys},
    i18n::T,
    keep, report, shell, store,
};
use std::path::PathBuf;
use windows::Win32::{Foundation::*, UI::Input::KeyboardAndMouse::DragDetect};

pub fn bind(h: HWND) {
    let Some(tabs) = read(h, |f| f.tabs.clone()) else { return };
    layout::orient(h);
    view(h, |v| {
        v.scroll = 0;
        v.cache.retain(|(id, _)| tabs.iter().any(|t| t.id == *id));
        v.gens.retain(|(id, _)| tabs.iter().any(|t| t.id == *id));
    });
    rewatch(h);
    reload(h);
}

fn rewatch(h: HWND) {
    let Some((tabs, keep)) = with(|a| Some((a.fence_of(h)?.tabs.clone(), a.cfg.keep_on_desktop))).flatten() else { return };
    view(h, |v| {
        v.watches.clear();
        v.desk_watch = desk_watch(&tabs);
    });
    let (mut watches, mut blind) = (vec![], vec![]);
    for (i, t) in tabs.iter().enumerate().take(TABS).filter(|(_, t)| t.note.is_none()) {
        let msg = WM_CHANGED + i as u32;
        let dir = store::tab_dir(t);
        let remote = shell::remote(&dir.to_string_lossy());
        if remote {
            blind.push(i);
        }
        match (!remote).then(|| shell::Watch::new(h, &dir, msg)).flatten() {
            Some(w) => watches.push(w),
            None if !keep && !remote && dir.is_dir() => {
                report::log(&format!("cannot watch {}, polled every {} s", dir.display(), super::POLL_MS / 1000));
                blind.push(i);
            }
            None => {}
        }
        let desks = if t.pins.is_empty() { vec![] } else { shell::desktops() };
        let recycle = t.system.contains(&Sys::RecycleBin).then(|| Sys::RecycleBin.path());
        watches.extend(desks.iter().chain(recycle.as_ref()).filter_map(|d| shell::Watch::new(h, d, msg)));
    }
    let active = with(|a| a.fence_of(h).map(|f| f.tab)).flatten().unwrap_or(0);
    watches.extend(super::browse::watch(h, active));
    if super::browse::current(h).is_some_and(|d| shell::remote(&d.to_string_lossy())) && !blind.contains(&active) {
        blind.push(active);
    }
    let polled = !blind.is_empty();
    view(h, |v| (v.watches, v.blind) = (watches, blind));
    match polled {
        true => _ = unsafe { windows::Win32::UI::WindowsAndMessaging::SetTimer(Some(h), super::POLL, super::POLL_MS, None) },
        false => _ = unsafe { windows::Win32::UI::WindowsAndMessaging::KillTimer(Some(h), super::POLL) },
    }
}

pub(super) fn desk_watch(tabs: &[Tab]) -> Vec<u64> {
    tabs.iter().filter(|t| !t.pins.is_empty()).map(|t| t.id).collect()
}

pub(super) fn at(h: HWND, p: (i32, i32)) -> Option<usize> {
    if super::filter::active(h) {
        return None;
    }
    let (n, g) = (read(h, |f| f.tabs.len())?, layout::geo_now(h));
    g.along_bar(p).filter(|_| n > 1).and_then(|a| grid::split(g.length(), n, a))
}

pub(super) fn dragged(h: HWND, screen: (i32, i32)) -> bool {
    unsafe { DragDetect(h, POINT { x: screen.0, y: screen.1 }) }.as_bool()
}

pub(super) fn click(h: HWND, screen: (i32, i32)) -> bool {
    let Some(i) = at(h, to_client(h, screen)) else { return false };
    if dragged(h, screen) {
        return false;
    }
    select(h, i);
    true
}

pub(super) fn hover(h: HWND, screen: (i32, i32)) {
    let seg = at(h, to_client(h, screen));
    let entered = view(h, |v| std::mem::replace(&mut v.bar_tab, seg) != seg && v.edit.is_none() && v.note.is_none()) == Some(true);
    if let Some(i) = seg.filter(|_| entered && super::browse::current(h).is_none()) {
        select(h, i);
    }
}

pub(super) fn off_bar(h: HWND) {
    view(h, |v| v.bar_tab = None);
}

pub(super) fn select(h: HWND, i: usize) {
    if read(h, |f| f.tab == i || i >= f.tabs.len()) != Some(false) {
        return;
    }
    super::note::finish(h);
    super::select::drop_gap(h);
    super::columns::up(h);
    super::slide::cancel(h);
    let from = fence_of(h).and_then(|f| super::anim::extent(h, &f));
    let hit = with(|a| {
        let f = a.fence_of(h)?;
        if f.tab == i || i >= f.tabs.len() {
            return None;
        }
        let (old, new) = (f.active().id, f.tabs[i].id);
        f.tab = i;
        let v = a.view(h)?;
        let browsed = !std::mem::take(&mut v.browse).is_empty();
        super::filter::clear(v);
        let items = std::mem::take(&mut v.items);
        v.cache.retain(|(id, _)| *id != old);
        if !browsed {
            v.cache.push((old, loader::bare(items)));
        }
        (v.scroll, v.floor, v.missing, v.hover) = (0, 0, false, None);
        let found = v.cache.iter().position(|(id, _)| *id == new).map(|k| v.cache.remove(k).1);
        let hit = found.is_some();
        v.items = found.unwrap_or_default();
        Some((hit, browsed))
    })
    .flatten();
    match hit {
        Some((_, true)) => bind(h),
        Some((true, _)) => {
            match from {
                Some(from) => super::anim::grow(h, from),
                None => layout::apply(h),
            }
            loader::thumbs(h);
        }
        Some((false, _)) => reload(h),
        None => {}
    }
}

fn add(h: HWND, portal: Option<PathBuf>, note: bool) {
    super::note::finish(h);
    if read(h, |f| f.tabs.len() >= TABS) == Some(true) {
        return report::tell(T::TooManyTabs, "");
    }
    let title = portal.as_ref().and_then(|p| p.file_name()).map(|n| n.to_string_lossy().into_owned());
    let Some(dir) = crate::app::edit(|a| {
        let (id, name) = (a.cfg.next_id(&store::dir_ids()), a.t(if note { T::Note } else { T::NewTab }));
        let title = title.unwrap_or_else(|| name.into());
        let tab = if note { Tab::note(id, &title) } else { Tab { id, title, portal, ..Tab::default() } };
        let f = a.fence_of(h)?;
        f.add_tab(tab).then(|| f.active().files().then(|| store::tab_dir(f.active())))
    })
    .flatten() else {
        return;
    };
    report::failures(T::ErrSave, &store::ensure(&dir.into_iter().collect::<Vec<_>>()));
    update(h, |_| {});
    view(h, super::filter::clear);
    super::browse::forget(h);
    bind(h);
    if note {
        super::note::begin(h);
    }
}

pub(super) fn new_tab(h: HWND) {
    add(h, None, false);
}

pub(super) fn new_note(h: HWND) {
    add(h, None, true);
}

pub(super) fn new_portal(h: HWND) {
    if let Some(dir) = shell::pick::folder(h) {
        add(h, Some(dir), false);
    }
}

pub(super) fn filter(h: HWND) {
    let Some((current, fence, tab)) = read(h, |f| (f.active().filter.clone(), f.id, f.active().id)) else { return };
    let Some(text) = crate::prompt::filter(&current) else { return };
    let Some(h) = window(fence) else { return };
    update_tab(h, tab, |t| t.filter = text);
    reload(h);
}

pub(super) fn shift(h: HWND, by: isize) {
    super::note::finish(h);
    let moved = crate::app::edit(|a| {
        let f = a.fence_of(h)?;
        let i = f.tab.min(f.tabs.len() - 1);
        f.move_tab(by).then_some((i, f.tab))
    });
    let Some((i, j)) = moved.flatten() else { return };
    view(h, |v| {
        v.dirty.iter_mut().for_each(|d| {
            *d = if *d == i {
                j
            } else if *d == j {
                i
            } else {
                *d
            }
        })
    });
    rewatch(h);
    layout::apply(h);
}

pub(super) fn remove(h: HWND) {
    super::note::finish(h);
    let ask = |t: &Tab| match &t.note {
        Some(n) => (!n.is_empty()).then_some(T::ConfirmDeleteNote),
        None => t.portal.is_none().then_some(T::ConfirmDeleteTab),
    };
    let Some((fence, id, ask)) = read(h, |f| (f.tabs.len() > 1).then(|| (f.id, f.active().id, ask(f.active())))).flatten() else {
        return;
    };
    if ask.is_some_and(|q| !crate::report::confirm(h, q)) {
        return;
    }
    let Some((h, tab)) = window(fence).and_then(|h| {
        let f = fence_of(h).filter(|f| f.tabs.len() > 1)?;
        Some((h, f.tabs.into_iter().find(|t| t.id == id)?))
    }) else {
        return;
    };
    if !actions::empty(h, std::slice::from_ref(&tab)) {
        return;
    }
    crate::app::change(|c| c.remove_tab(fence, tab.id));
    view(h, super::filter::clear);
    layout::apply(h);
    keep::soon();
    super::system::released(std::slice::from_ref(&tab));
    super::browse::forget(h);
    bind(h);
}
