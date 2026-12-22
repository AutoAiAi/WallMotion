use super::{Kind, Msg, layout, with_msg};
use crate::{
    app::{App, with},
    domain::matching::patterns,
    i18n::T,
    layered::{Frame, chrome, glyph},
    render::{flat, premul},
    win::*,
};
use windows::{
    Win32::{
        Foundation::*,
        Graphics::Gdi::*,
        UI::{
            Controls::{EM_LIMITTEXT, EM_SETSEL},
            Input::KeyboardAndMouse::*,
            WindowsAndMessaging::*,
        },
    },
    core::*,
};

pub struct Input<'a> {
    pub title: &'a str,
    pub text: &'a str,
    pub glyph: char,
    pub initial: &'a str,
    pub label: Option<&'a str>,
    pub list: Option<(&'a str, &'a str)>,
}

pub(super) struct List {
    heading: String,
    none: String,
    items: Vec<String>,
}

pub(super) struct Form {
    edit: HWND,
    brush: HBRUSH,
    initial: String,
    list: Option<List>,
    label: Option<String>,
    typed: String,
    pub(super) block: layout::Block,
    hot: Option<usize>,
}

pub fn input(i: Input) -> Option<String> {
    let labels = with(|a| vec![a.t(T::Ok).to_string(), a.t(T::Cancel).to_string()])?;
    let list = i.list.map(|(heading, none)| List { heading: heading.into(), none: none.into(), items: patterns(i.initial) });
    let initial = if list.is_some() { String::new() } else { i.initial.into() };
    let brush = unsafe { CreateSolidBrush(COLORREF(chrome::palette().card)) };
    let label = i.label.map(Into::into);
    let form = Form { edit: HWND::default(), brush, initial, list, label, typed: String::new(), block: Default::default(), hot: None };
    let (answer, form) = super::run(i.text, Kind::Edit(i.glyph), Some(i.title.into()), labels, 1, Some(form));
    let form = form?;
    let _ = unsafe { DeleteObject(form.brush.into()) };
    (answer == 0).then(|| match form.list {
        Some(l) => l.items.into_iter().chain(patterns(&form.typed)).collect::<Vec<_>>().join(";"),
        None => form.typed,
    })
}

pub(super) fn keep(f: &mut Form) {
    f.typed = text_of(f.edit);
}

pub(super) fn open(h: HWND) {
    let Some(initial) = with_msg(h, |m| m.form.as_ref().map(|f| f.initial.clone())).flatten() else { return };
    let style = WS_POPUP | WINDOW_STYLE((ES_LEFT | ES_AUTOHSCROLL) as u32);
    let Ok(e) = (unsafe {
        CreateWindowExW(WS_EX_TOOLWINDOW, w!("EDIT"), PCWSTR(wide(&initial).as_ptr()), style, 0, 0, 1, 1, Some(h), None, Some(inst()), None)
    }) else {
        return;
    };
    unsafe {
        SendMessageW(e, EM_LIMITTEXT, Some(WPARAM(255)), None);
        SendMessageW(e, EM_SETSEL, Some(WPARAM(0)), Some(LPARAM(-1)));
    }
    with_msg(h, |m| m.form.as_mut().map(|f| f.edit = e));
    font(h);
}

pub(super) fn font(h: HWND) {
    let Some(e) = edit(h) else { return };
    if let Some(f) = with(|a| a.font(scale(h, 14), FW_NORMAL.0)) {
        unsafe { SendMessageW(e, WM_SETFONT, Some(WPARAM(f.0 as usize)), Some(LPARAM(1))) };
    }
}

fn edit(h: HWND) -> Option<HWND> {
    with_msg(h, |m| m.form.as_ref().map(|f| f.edit)).flatten()
}

fn text_of(e: HWND) -> String {
    let mut buf = vec![0u16; unsafe { GetWindowTextLengthW(e) }.max(0) as usize + 1];
    let n = unsafe { GetWindowTextW(e, &mut buf) } as usize;
    String::from_utf16_lossy(&buf[..n])
}

pub(super) fn measure(a: &mut App, m: &Msg, s: &dyn Fn(i32) -> i32, line: i32) -> Option<layout::Block> {
    let f = m.form.as_ref()?;
    let body = a.font(s(13), FW_NORMAL.0);
    let widths: Option<Vec<i32>> = f
        .list
        .as_ref()
        .map(|l| l.items.iter().map(|t| crate::layered::line_width(body, &t.encode_utf16().collect::<Vec<_>>()) + s(40)).collect());
    let (x0, x1) = (s(layout::TEXT_X), s(layout::WIDTH) - s(layout::PAD));
    let small = a.font(s(12), FW_SEMIBOLD.0);
    let label =
        f.label.as_ref().map(|t| crate::layered::measure(small, &t.encode_utf16().collect::<Vec<_>>(), x1 - x0, DT_LEFT | DT_WORDBREAK));
    Some(layout::block(s, line, widths.as_deref(), label, (x0, x1)))
}

#[cfg(debug_assertions)]
pub(super) fn dump(h: HWND) {
    let w = window_rect(h);
    let line = |t: &String, &(l, top, r, b): &Rect| format!("{}\t{}\t{}\t{}\t{t}", w.left + l, w.top + top, w.left + r, w.top + b);
    let items = with_msg(h, |m| {
        m.form.as_ref().and_then(|f| Some(f.list.as_ref()?.items.iter().zip(&f.block.chips).map(|(t, r)| line(t, r)).collect()))
    });
    let items: Vec<String> = items.flatten().unwrap_or_default();
    let _ = std::fs::write(crate::store::root().join("message.items"), items.join("\n"));
}

pub(super) fn place(h: HWND) {
    let Some((e, (l, t, r, b))) = with_msg(h, |m| m.form.as_ref().map(|f| (f.edit, f.block.field))).flatten() else { return };
    let (w, s) = (window_rect(h), |v| scale(h, v));
    let eh = s(22);
    let flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW;
    let _ = unsafe { SetWindowPos(e, None, w.left + l + s(12), w.top + t + (b - t - eh) / 2, r - l - s(24), eh, flags) };
}

pub(super) fn focus(h: HWND) -> bool {
    edit(h).is_some_and(|e| unsafe { SetFocus(Some(e)) }.is_ok())
}

pub(super) fn colors(h: HWND, dc: HDC) -> Option<LRESULT> {
    let brush = with_msg(h, |m| m.form.as_ref().map(|f| f.brush)).flatten()?;
    let ui = chrome::palette();
    unsafe {
        SetTextColor(dc, COLORREF(ui.text));
        SetBkColor(dc, COLORREF(ui.card));
    }
    Some(LRESULT(brush.0 as isize))
}

pub(super) fn key(h: HWND, msg: &MSG) -> bool {
    let Some(e) = edit(h).filter(|e| *e == msg.hwnd && msg.message == WM_KEYDOWN) else { return false };
    match VIRTUAL_KEY(msg.wParam.0 as u16) {
        VK_RETURN => enter(h, e),
        VK_ESCAPE => super::answer(h, None),
        _ => return false,
    }
    true
}

fn enter(h: HWND, e: HWND) {
    let typed = text_of(e);
    let listed = with_msg(h, |m| {
        let l = m.form.as_mut()?.list.as_mut()?;
        l.items = patterns(&format!("{};{typed}", l.items.join(";")));
        Some(!patterns(&typed).is_empty())
    })
    .flatten();
    match listed {
        Some(true) => {
            let _ = unsafe { SetWindowTextW(e, w!("")) };
            refit(h);
        }
        _ => super::answer(h, Some(0)),
    }
}

fn refit(h: HWND) {
    super::fit(h);
    super::paint::render(h);
    place(h);
}

pub(super) fn hover(m: &mut Msg, p: (i32, i32)) -> bool {
    let Some(f) = m.form.as_mut() else { return false };
    let hot = layout::hit(&f.block.chips, p);
    std::mem::replace(&mut f.hot, hot) != hot
}

pub(super) fn click(h: HWND, p: (i32, i32)) -> bool {
    let gone = with_msg(h, |m| {
        let f = m.form.as_mut()?;
        let i = layout::hit(&f.block.chips, p)?;
        f.list.as_mut()?.items.remove(i);
        f.hot = None;
        Some(())
    });
    if gone.flatten().is_none() {
        return false;
    }
    refit(h);
    focus(h);
    true
}

type Rect = layout::Rect;

fn rect((l, t, r, b): Rect) -> RECT {
    RECT { left: l, top: t, right: r, bottom: b }
}

pub(super) fn texts(frame: &mut Frame, a: &mut App, m: &Msg, s: &dyn Fn(i32) -> i32) {
    let (Some(f), body) = (m.form.as_ref(), a.font(s(13), FW_NORMAL.0)) else { return };
    let flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
    for (t, &(l, top, r, b)) in f.list.iter().flat_map(|l| &l.items).zip(&f.block.chips) {
        frame.text(body, t, rect((l + s(12), top, r - s(28), b)), flags);
    }
}

pub(super) fn shapes(c: &mut crate::render::Canvas, m: &Msg, s: &dyn Fn(i32) -> i32, all: (i32, i32)) {
    let (Some(f), ui) = (m.form.as_ref(), chrome::palette()) else { return };
    for (i, r) in f.block.chips.iter().enumerate() {
        c.rrect(*r, ((r.3 - r.1) / 2) as f32, flat(premul(ui.tint, if f.hot == Some(i) { 80 } else { 41 })), all, false);
    }
    let r = f.block.field;
    c.rrect(r, s(8) as f32, flat(premul(ui.card, 255)), all, false);
    c.rrect(r, s(8) as f32, flat(premul(ui.accent, 255)), all, true);
}

pub(super) fn dims(frame: &mut Frame, a: &mut App, m: &Msg, s: &dyn Fn(i32) -> i32, w: i32) {
    let Some(f) = m.form.as_ref() else { return };
    let (small, icons) = (a.font(s(12), FW_SEMIBOLD.0), a.icon_font(s(10)));
    let (x0, x1) = (s(layout::TEXT_X), w - s(layout::PAD));
    let line = |y: i32| rect((x0, y, x1, y + f.block.line));
    let flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
    if let (Some(l), Some(y)) = (f.list.as_ref(), f.block.heading) {
        frame.text(small, &l.heading, line(y), flags);
        if l.items.is_empty() {
            let y = f.block.row;
            frame.text(a.font(s(13), FW_NORMAL.0), &l.none, rect((x0, y, x1, y + s(layout::CHIP_H))), flags);
        }
    }
    if let (Some(t), Some(y)) = (f.label.as_ref(), f.block.label) {
        frame.text(small, t, rect((x0, y, x1, y + f.block.label_h)), DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
    }
    for &(_, t, r, b) in &f.block.chips {
        frame.text(icons, &glyph::CLOSE.to_string(), rect((r - s(28), t, r - s(8), b)), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}
