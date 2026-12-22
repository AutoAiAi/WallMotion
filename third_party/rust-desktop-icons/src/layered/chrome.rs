use super::{Frame, WHITE};
use crate::render::{flat, lerp, premul};
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};
use windows::Win32::Foundation::RECT;

pub struct Palette {
    pub bg: u32,
    pub bg_end: u32,
    pub card: u32,
    pub tint: u32,
    pub accent: u32,
    pub text: u32,
    pub link: u32,
    pub dim: u32,
    pub ink: u32,
    pub shade: u32,
    pub track: u32,
    pub on_accent: u32,
}

const DARK: Palette = Palette {
    bg: 0x20_1916,
    bg_end: 0x20_1916,
    card: 0x2C_231F,
    tint: 0xFF_A34D,
    accent: 0xF0_8B2E,
    text: 0xF4_EFEC,
    link: 0xFF_C58E,
    dim: 0xB8_AAA3,
    ink: WHITE,
    shade: 0,
    track: 0x56_4F4C,
    on_accent: 0xF2_F2F2,
};

const LIGHT: Palette = Palette {
    bg: 0xF6_F1EE,
    bg_end: 0xF6_F1EE,
    card: WHITE,
    tint: 0xD6_6C0A,
    accent: 0xD6_6C0A,
    text: 0x30_201A,
    link: 0xB0_5707,
    dim: 0x76_655D,
    ink: 0x28_1810,
    shade: WHITE,
    track: 0xD4_D1CF,
    on_accent: WHITE,
};

static IS_LIGHT: AtomicBool = AtomicBool::new(false);

pub fn set_light(on: bool) {
    IS_LIGHT.store(on, Relaxed);
}

pub fn palette() -> &'static Palette {
    if IS_LIGHT.load(Relaxed) { &LIGHT } else { &DARK }
}

pub const TOP: i32 = 56;
const CLOSE_HOT: u32 = 0x2B_11E8;

pub fn close_rect(w: i32, s: impl Fn(i32) -> i32) -> RECT {
    RECT { left: w - s(46), top: s(12), right: w - s(14), bottom: s(44) }
}

pub fn inside(r: &RECT, (x, y): (i32, i32)) -> bool {
    (r.left..r.right).contains(&x) && (r.top..r.bottom).contains(&y)
}

pub fn background(frame: &mut Frame, (top, close): (i32, Option<bool>), s: impl Fn(i32) -> i32) {
    let (w, ht, top, r, p) = (frame.w, frame.h, s(top), close_rect(frame.w, &s), palette());
    let mut c = frame.canvas();
    c.rrect((0, 0, w, ht), s(12) as f32, (premul(p.bg, 252), premul(p.bg_end, 252)), (0, ht), false);
    if let Some(hot) = close {
        let fill = if hot { premul(CLOSE_HOT, 230) } else { premul(p.ink, 16) };
        c.rrect((r.left, r.top, r.right, r.bottom), s(16) as f32, flat(fill), (0, top), false);
    }
}

pub fn fade(frame: &mut Frame, (x0, x1): (i32, i32), y1: i32, s: impl Fn(i32) -> i32) {
    let (ht, p) = (frame.h, palette());
    let base = lerp(premul(p.bg, 252), premul(p.bg_end, 252), (y1 * 255 / ht.max(1)) as u32);
    frame.canvas().rrect((x0, y1 - s(40), x1, y1), 0., (0, base), (0, ht), false);
}

pub fn outline(frame: &mut Frame, s: impl Fn(i32) -> i32) {
    let (w, ht) = (frame.w, frame.h);
    frame.canvas().rrect((0, 0, w, ht), s(12) as f32, flat(premul(palette().ink, 30)), (0, ht), true);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_soft_palette_has_a_dark_and_a_light_side() {
        set_light(false);
        assert_eq!((palette().bg, palette().ink, palette().shade), (0x20_1916, WHITE, 0));
        assert!(palette().card != palette().bg && palette().text > 0xE0_E0E0);
        set_light(true);
        assert_eq!((palette().card, palette().shade, palette().on_accent), (WHITE, WHITE, WHITE));
        assert!(palette().text < 0x40_4040 && palette().ink < 0x40_4040);
        set_light(false);
    }
}
