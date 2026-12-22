use crate::{app::App, win::scale};
use windows::Win32::{
    Foundation::HWND,
    Graphics::Gdi::{FW_NORMAL, FW_SEMIBOLD, HFONT},
};

pub(super) fn title_font(a: &mut App, h: HWND) -> HFONT {
    bar_font(a, h, FW_SEMIBOLD.0)
}

pub(super) fn bar_font(a: &mut App, h: HWND, weight: u32) -> HFONT {
    let px = a.fence_of(h).map_or(14, |f| f.look.title_size.title_px());
    a.font(scale(h, px), weight)
}

pub(super) fn label_font(a: &mut App, h: HWND) -> HFONT {
    let px = a.fence_of(h).map_or(12, |f| f.look.label_size.px());
    a.font(scale(h, px), FW_NORMAL.0)
}
