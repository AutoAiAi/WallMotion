use super::{TABS, WM_CHANGED, layout, read, view};
use crate::{
    app::{Item, with},
    domain::{
        Sort, Tab,
        faces::Faces,
        kind,
        order::{self, Meta},
        pins::key,
        system::Sys,
    },
    shell::{self, thumb::Thumb},
    store,
};
use std::{
    collections::HashMap,
    fs,
    path::{Path, PathBuf},
    sync::Arc,
    thread,
    time::UNIX_EPOCH,
};
use windows::Win32::{
    Foundation::{HWND, LPARAM},
    System::Com::{COINIT_APARTMENTTHREADED, CoInitializeEx, CoUninitialize},
    UI::WindowsAndMessaging::{KillTimer, MSG, PM_REMOVE, PeekMessageW, SetTimer},
};

pub(super) const WM_LOADED: u32 = WM_CHANGED + TABS as u32;
const STUCK_MS: u64 = 30_000;
const THUMB_BUDGET: usize = 48 << 20;

struct Batch(Vec<(u64, u64, (Vec<Item>, bool))>, bool);
type Thumbs = HashMap<PathBuf, Arc<Thumb>>;
type How = (Option<i32>, bool, Thumbs);

fn meta(p: &Path) -> Meta {
    let md = fs::metadata(p).ok();
    let secs =
        |t: std::io::Result<std::time::SystemTime>| t.ok().and_then(|t| t.duration_since(UNIX_EPOCH).ok()).map_or(0, |d| d.as_secs());
    let (modified, created) = md.as_ref().map_or((0, 0), |m| (secs(m.modified()), secs(m.created())));
    let (dir, size) = md.as_ref().map_or((false, 0), |m| (m.is_dir(), m.len()));
    Meta { name: store::name(p), dir, modified, created, size }
}

fn shown(tab: &Tab, p: &Path) -> bool {
    let name = store::name(p);
    !name.eq_ignore_ascii_case("desktop.ini") && (p.is_dir() || tab.shows(&name))
}

fn thumbable(p: &Path) -> bool {
    p.extension().and_then(|e| e.to_str()).is_some_and(kind::thumbable)
}

fn thumb(p: &Path, m: &Meta, size: Option<i32>, prev: &Thumbs) -> Option<Arc<Thumb>> {
    let size = size.filter(|_| thumbable(p))?;
    let stamp = (m.modified, m.size, size);
    if let Some(t) = prev.get(p).filter(|t| t.stamp == stamp) {
        return Some(t.clone());
    }
    crate::perf::mark("thumb", 0, 0.);
    crate::shell::thumb::thumbnail(p, size).map(|t| Arc::new(Thumb { stamp, ..t }))
}

fn load(tab: &Tab, how: How, faces: &Faces) -> (Vec<Item>, bool) {
    if tab.note.is_some() {
        return (vec![], false);
    }
    let listed = fs::read_dir(store::tab_dir(tab));
    let missing = listed.is_err();
    (items(tab, listed.into_iter().flatten().flatten().map(|e| e.path()), how, faces), missing)
}

pub(super) fn gap(p: &Path) -> bool {
    order::gap(&store::name(p)).is_some()
}

fn items(tab: &Tab, listed: impl Iterator<Item = PathBuf>, (thumbs, rich, prev): How, faces: &Faces) -> Vec<Item> {
    let dir = store::tab_dir(tab);
    let gaps = order::gaps(&tab.order).filter(|_| tab.sort == Sort::Custom).map(|g| dir.join(g));
    let paths: Vec<PathBuf> = tab
        .system
        .iter()
        .map(|s| s.path())
        .chain(listed.filter(|p| shown(tab, p)))
        .chain(tab.pins.iter().map(|p| p.path.clone()).filter(|p| p.exists()))
        .chain(gaps)
        .collect();
    let metas: Vec<Meta> = paths.iter().map(|p| meta(p)).collect();
    let mut budget = THUMB_BUDGET;
    order::arrange(&metas, (tab.sort, tab.desc), &tab.order)
        .into_iter()
        .map(|i| {
            if gap(&paths[i]) {
                return Item { path: paths[i].clone(), name: vec![], icon: -1, thumb: None, info: None };
            }
            let sys = Sys::of(&paths[i]);
            let (icon, name) = sys.map_or_else(|| shell::info(&paths[i]), shell::system::info);
            let face = faces.get(&key(&paths[i])).and_then(|(file, index)| shell::face(file, *index));
            let icon = face.unwrap_or(icon);
            let info = (rich && sys.is_none()).then(|| Box::new(shell::details::info(&paths[i], &metas[i])));
            let thumb = thumb(&paths[i], &metas[i], thumbs.filter(|_| budget > 0 && face.is_none()), &prev);
            budget = budget.saturating_sub(thumb.as_ref().map_or(0, |t| t.px.len().saturating_mul(4)));
            Item { path: paths[i].clone(), name, icon, thumb, info }
        })
        .collect()
}

pub(super) fn bare(mut items: Vec<Item>) -> Vec<Item> {
    items.iter_mut().for_each(|i| i.thumb = None);
    items
}

fn bump(gens: &mut Vec<(u64, u64)>, tab: u64) -> u64 {
    match gens.iter_mut().find(|(id, _)| *id == tab) {
        Some((_, g)) => {
            *g += 1;
            *g
        }
        None => {
            gens.push((tab, 1));
            1
        }
    }
}

pub(super) fn thumbs(h: HWND) {
    let wanted = view(h, |v| v.items.iter().any(|i| thumbable(&i.path))) == Some(true);
    if let Some(tab) = read(h, |f| f.look.thumbs.then(|| f.active().clone())).flatten().filter(|_| wanted) {
        request(h, vec![tab]);
    }
}

pub(super) fn request(h: HWND, tabs: Vec<Tab>) {
    if tabs.is_empty() {
        return;
    }
    let tabs: Vec<Tab> = tabs.into_iter().map(|t| super::browse::tab(h, t)).collect();
    let Some((look, active)) = read(h, |f| (f.look.clone(), f.active().id)) else { return };
    let faces = with(|a| a.cfg.faces()).unwrap_or_default();
    let Some(jobs) = with(|a| {
        let v = a.view(h)?;
        let now = crate::win::now_ms() as u64;
        if v.loading.is_some_and(|t| now.saturating_sub(t) < STUCK_MS) {
            for t in tabs {
                bump(&mut v.gens, t.id);
                v.queued.retain(|q| q.id != t.id);
                v.queued.push(t);
            }
            return None;
        }
        v.loading = Some(now);
        Some(tabs.into_iter().map(|t| (bump(&mut v.gens, t.id), t)).collect::<Vec<_>>())
    })
    .flatten() else {
        return;
    };
    let hwnd = h.0 as isize;
    let prev: Thumbs = with(|a| {
        let v = a.view(h)?;
        let items = v.filter.as_ref().map_or(&v.items, |f| &f.all);
        Some(items.iter().filter_map(|i| Some((i.path.clone(), i.thumb.clone()?))).collect())
    })
    .flatten()
    .unwrap_or_default();
    let mut prev = Some(prev);
    let jobs: Vec<(u64, Tab, How)> = jobs
        .into_iter()
        .map(|(g, t)| {
            let mode = t.mode(look.list);
            let thumbs = (look.thumbs && t.id == active).then(|| super::modes::metrics_of(h, &look, mode).1);
            let prev = if thumbs.is_some() { prev.take().unwrap_or_default() } else { Thumbs::new() };
            (g, t, (thumbs, mode.rich(), prev))
        })
        .collect();
    crate::perf::mark("load", h.0 as isize, jobs.len() as f64);
    thread::spawn(move || {
        let com = unsafe { CoInitializeEx(None, COINIT_APARTMENTTHREADED) }.is_ok();
        let (first, rest): (Vec<_>, Vec<_>) = jobs.into_iter().partition(|(_, t, _)| t.id == active);
        let parts: Vec<_> = [first, rest].into_iter().filter(|p| !p.is_empty()).collect();
        let n = parts.len();
        for (i, part) in parts.into_iter().enumerate() {
            let loaded = std::panic::catch_unwind(|| part.into_iter().map(|(g, t, how)| (t.id, g, load(&t, how, &faces))).collect());
            crate::mail::post(HWND(hwnd as _), WM_LOADED, Batch(loaded.unwrap_or_default(), i + 1 == n));
        }
        if com {
            unsafe { CoUninitialize() };
        }
        crate::perf::flush();
    });
}

pub(super) fn retry(h: HWND) {
    if view(h, |v| v.missing) == Some(true) {
        if let Some(tab) = read(h, |f| f.active().clone()) {
            request(h, vec![tab]);
        }
    } else {
        let _ = unsafe { KillTimer(Some(h), super::MISSING) };
    }
}

pub(super) fn discard(h: HWND) {
    let mut m = MSG::default();
    while unsafe { PeekMessageW(&mut m, Some(h), WM_LOADED, WM_LOADED, PM_REMOVE) }.as_bool() {
        drop(crate::mail::take::<Batch>(m.lParam));
    }
}

pub(super) fn receive(h: HWND, lp: LPARAM) {
    let Some(Batch(results, last)) = crate::mail::take::<Batch>(lp) else { return };
    let next = view(h, |v| {
        if !last {
            return vec![];
        }
        v.loading = None;
        std::mem::take(&mut v.queued)
    })
    .unwrap_or_default();
    let Some(active) = read(h, |f| f.active().id) else { return };
    let mut back = false;
    let changed = with(|a| {
        let v = a.view(h)?;
        let mut changed = false;
        for (id, g, (items, missing)) in results {
            if !v.gens.iter().any(|&(t, cur)| t == id && cur == g) {
                continue;
            }
            if id == active {
                let was = std::mem::replace(&mut v.missing, missing);
                back |= was && !missing;
                changed |= was != missing;
                if missing {
                    let _ = unsafe { SetTimer(Some(h), super::MISSING, super::MISSING_MS, None) };
                }
                if v.browse.is_empty() {
                    v.cache.retain(|(t, _)| *t != id);
                }
                let present: std::collections::HashSet<&PathBuf> = items.iter().map(|i| &i.path).collect();
                v.selected.retain(|p| present.contains(p));
                let key = Some((id, v.browse.last().cloned()));
                let before = v.filter.as_ref().map_or(&v.items, |f| &f.all);
                if *before != items {
                    (changed, v.hover) = (true, None);
                }
                changed |= v.shown != key;
                v.shown = key;
                super::filter::show(v, items);
            } else {
                v.cache.retain(|(t, _)| *t != id);
                if !missing {
                    v.cache.push((id, bare(items)));
                }
            }
        }
        Some(changed)
    })
    .flatten();
    if back {
        super::bind(h);
    }
    if changed != Some(false) {
        layout::apply(h);
    }
    if !next.is_empty() {
        request(h, next);
    }
}
