use super::*;

pub fn edit_popup(owner: HWND, r: RECT, text: &str, font: HFONT) -> Option<HWND> {
    let style = WS_POPUP | WS_VISIBLE | WS_BORDER | WINDOW_STYLE((ES_CENTER | ES_AUTOHSCROLL) as u32);
    let (w, ht) = (r.right - r.left, r.bottom - r.top);
    let ex = WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
    unsafe {
        let e = CreateWindowExW(
            ex,
            w!("EDIT"),
            PCWSTR(wide(text).as_ptr()),
            style,
            r.left,
            r.top,
            w,
            ht,
            Some(owner),
            None,
            Some(inst()),
            None,
        )
        .ok()?;
        SendMessageW(e, WM_SETFONT, Some(WPARAM(font.0 as usize)), Some(LPARAM(1)));
        SendMessageW(e, EM_LIMITTEXT, Some(WPARAM(255)), None);
        SendMessageW(e, EM_SETSEL, Some(WPARAM(0)), Some(LPARAM(-1)));
        let _ = SetForegroundWindow(e);
        let _ = SetFocus(Some(e));
        Some(e)
    }
}

pub fn take_text(e: HWND) -> String {
    let mut buf = vec![0u16; unsafe { GetWindowTextLengthW(e) }.max(0) as usize + 1];
    let n = unsafe { GetWindowTextW(e, &mut buf) } as usize;
    unsafe { DestroyWindow(e).ok() };
    String::from_utf16_lossy(&buf[..n])
}

pub fn choose_color(h: HWND, init: u32) -> Option<u32> {
    let mut custom = [COLORREF(0); 16];
    let mut cc = CHOOSECOLORW {
        lStructSize: size_of::<CHOOSECOLORW>() as u32,
        hwndOwner: h,
        rgbResult: COLORREF(init),
        lpCustColors: custom.as_mut_ptr(),
        Flags: CC_RGBINIT | CC_FULLOPEN,
        ..Default::default()
    };
    unsafe { ChooseColorW(&mut cc) }.as_bool().then_some(cc.rgbResult.0 & 0xFF_FFFF)
}

pub fn msgbox(h: Option<HWND>, text: &str, style: MESSAGEBOX_STYLE, rtl: bool) -> MESSAGEBOX_RESULT {
    let flags = if rtl { style | MB_RTLREADING | MB_RIGHT } else { style };
    unsafe { MessageBoxW(h, PCWSTR(wide(text).as_ptr()), w!("Rust Desktop Icons"), flags | MB_SETFOREGROUND) }
}
