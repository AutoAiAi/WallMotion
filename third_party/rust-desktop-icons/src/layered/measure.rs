use windows::{
    Win32::{Foundation::*, Graphics::Gdi::*},
    core::PCWSTR,
};

thread_local! {
    static MEASURE: std::cell::Cell<isize> = const { std::cell::Cell::new(0) };
}

fn dc() -> HDC {
    MEASURE.with(|c| {
        if c.get() == 0 {
            c.set(unsafe { CreateCompatibleDC(None) }.0 as isize);
        }
        HDC(c.get() as _)
    })
}

fn with_font<R>(font: HFONT, f: impl FnOnce(HDC) -> R) -> R {
    let dc = dc();
    let old = unsafe { SelectObject(dc, font.into()) };
    let out = f(dc);
    unsafe { SelectObject(dc, old) };
    out
}

pub fn measure(font: HFONT, text: &[u16], width: i32, flags: DRAW_TEXT_FORMAT) -> i32 {
    crate::perf::mark("measure", 0, 0.);
    calc(font, text, width, flags).bottom
}

pub fn line_width(font: HFONT, text: &[u16]) -> i32 {
    crate::perf::mark("measure", 0, 0.);
    calc(font, text, 0, DT_SINGLELINE).right
}

pub fn extents(font: HFONT, text: &[u16]) -> Vec<i32> {
    let mut dx = vec![0; text.len()];
    if !text.is_empty() {
        let mut size = SIZE::default();
        let _ = with_font(font, |dc| unsafe {
            GetTextExtentExPointW(dc, PCWSTR(text.as_ptr()), text.len() as i32, 0, None, Some(dx.as_mut_ptr()), &mut size)
        });
    }
    dx
}

pub fn ascent(font: HFONT) -> (i32, i32) {
    let mut tm = TEXTMETRICW::default();
    let _ = with_font(font, |dc| unsafe { GetTextMetricsW(dc, &mut tm) });
    (tm.tmAscent, tm.tmDescent)
}

pub fn has_glyphs(font: HFONT, text: &[u16]) -> bool {
    let mut out = vec![0u16; text.len()];
    let n = with_font(font, |dc| unsafe {
        GetGlyphIndicesW(dc, PCWSTR(text.as_ptr()), text.len() as i32, out.as_mut_ptr(), GGI_MARK_NONEXISTING_GLYPHS)
    });
    n == text.len() as u32 && out.iter().all(|&g| g != 0xFFFF)
}

fn calc(font: HFONT, text: &[u16], width: i32, flags: DRAW_TEXT_FORMAT) -> RECT {
    let mut r = RECT { left: 0, top: 0, right: width, bottom: 0 };
    if text.is_empty() {
        return RECT { right: 0, ..r };
    }
    let mut w = text.to_vec();
    with_font(font, |dc| unsafe { DrawTextW(dc, &mut w, &mut r, flags | DT_CALCRECT | DT_NOPREFIX) });
    r
}

#[cfg(test)]
mod tests {
    #[test]
    fn an_ampersand_is_measured_as_drawn() {
        let font = crate::app::res_font("Segoe UI", 16, 400, 0);
        let w = |t: &str| super::line_width(font, &t.encode_utf16().collect::<Vec<u16>>());
        assert!(w("Docs & Bills") > w("Docs  Bills"), "the & takes its own width, like DT_NOPREFIX drawing");
        let _ = unsafe { windows::Win32::Graphics::Gdi::DeleteObject(font.into()) };
    }
}
