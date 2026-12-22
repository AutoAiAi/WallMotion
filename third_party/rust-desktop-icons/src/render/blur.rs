fn divider(d: u32) -> impl Fn(u32) -> u8 {
    let m = 65536_u32.div_ceil(d);
    move |sum| if d <= 15 { ((sum * m) >> 16) as u8 } else { (sum / d) as u8 }
}

pub(super) fn pass(src: &[u8], dst: &mut [u8], (lines, len, line_step, step): (usize, usize, usize, usize), r: usize) {
    let div = divider(2 * r as u32 + 1);
    if line_step == 1 && step != 1 {
        return columns(src, dst, (lines, len, step), r, &div);
    }
    for l in 0..lines {
        let at = |i: usize| l * line_step + i * step;
        let mut sum: u32 = (0..=r.min(len - 1)).map(|i| src[at(i)] as u32).sum();
        for i in 0..len {
            dst[at(i)] = div(sum);
            if i + r + 1 < len {
                sum += src[at(i + r + 1)] as u32;
            }
            if i >= r {
                sum -= src[at(i - r)] as u32;
            }
        }
    }
}

fn columns(src: &[u8], dst: &mut [u8], (w, h, stride): (usize, usize, usize), r: usize, div: &impl Fn(u32) -> u8) {
    let row = |y: usize| &src[y * stride..y * stride + w];
    let mut sums = vec![0u32; w];
    for y in 0..=r.min(h - 1) {
        sums.iter_mut().zip(row(y)).for_each(|(s, p)| *s += *p as u32);
    }
    for y in 0..h {
        dst[y * stride..y * stride + w].iter_mut().zip(&sums).for_each(|(d, s)| *d = div(*s));
        if y + r + 1 < h {
            sums.iter_mut().zip(row(y + r + 1)).for_each(|(s, p)| *s += *p as u32);
        }
        if y >= r {
            sums.iter_mut().zip(row(y - r)).for_each(|(s, p)| *s -= *p as u32);
        }
    }
}

fn blur_all(src: &[u32], w: usize, h: usize, r: usize) -> Vec<u8> {
    let mut a: Vec<u8> = src.iter().map(|p| *p as u8).collect();
    let mut b = vec![0; a.len()];
    for _ in 0..2 {
        pass(&a, &mut b, (h, w, w, 1), r);
        pass(&b, &mut a, (w, h, 1, w), r);
    }
    a
}

pub fn blur(src: &[u32], w: i32, h: i32, r: i32) -> Vec<u8> {
    let (w, h, r) = (w.max(1) as usize, h.max(1) as usize, r.max(0) as usize);
    let used = |y: &usize| src[y * w..(y + 1) * w].iter().any(|p| p & 0xFF != 0);
    let mut out = vec![0; w * h];
    let (Some(first), Some(last)) = ((0..h).find(used), (0..h).rev().find(used)) else { return out };
    let (y0, y1) = (first.saturating_sub(2 * r), (last + 1 + 2 * r).min(h));
    out[y0 * w..y1 * w].copy_from_slice(&blur_all(&src[y0 * w..y1 * w], w, y1 - y0, r));
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn slow(src: &[u8], (lines, len, line_step, step): (usize, usize, usize, usize), r: usize) -> Vec<u8> {
        let mut dst = vec![0; src.len()];
        for l in 0..lines {
            for i in 0..len {
                let (lo, hi) = (i.saturating_sub(r), (i + r).min(len - 1));
                let sum: u32 = (lo..=hi).map(|j| src[l * line_step + j * step] as u32).sum();
                dst[l * line_step + i * step] = (sum / (2 * r as u32 + 1)) as u8;
            }
        }
        dst
    }

    #[test]
    fn fast_passes_give_the_exact_box_average() {
        for d in (1..=41).step_by(2) {
            let div = divider(d);
            assert!((0..=255 * d).all(|s| div(s) == (s / d) as u8), "divider {d}");
        }
        let (w, h) = (37, 23);
        let src: Vec<u8> = (0..w * h).map(|i| ((i * 7919 + i / 3 * 104_729) % 256) as u8).collect();
        for r in [0, 1, 2, 3, 6, 9] {
            for shape in [(h, w, w, 1), (w, h, 1, w)] {
                let mut dst = vec![0; src.len()];
                pass(&src, &mut dst, shape, r);
                assert_eq!(dst, slow(&src, shape, r), "r {r} shape {shape:?}");
            }
        }
    }

    #[test]
    fn box_blur() {
        let mut px = vec![0u32; 49];
        px[24] = 0xFF_FF_FF_FF;
        let b = blur(&px, 7, 7, 1);
        assert!(b[24] < 255 && b[24] > 0 && b[23] > 0 && b[0] == 0);
        assert_eq!(blur(&[0x12_34_56_FF; 9], 3, 3, 0), vec![255; 9]);
    }

    #[test]
    fn banded_blur_matches_full() {
        let (w, h) = (9, 30);
        let mut px = vec![0u32; w * h];
        px[12 * w + 4] = 0xFF;
        px[14 * w + 1] = 0x80;
        assert_eq!(blur(&px, w as i32, h as i32, 2), blur_all(&px, w, h, 2));
        assert_eq!(blur(&vec![0; w * h], w as i32, h as i32, 2), vec![0; w * h]);
    }

    #[test]
    fn exact_box_blur_and_tiny_images() {
        let mut px = vec![0u32; 49];
        px[24] = 0xFF;
        let b = blur(&px, 7, 7, 1);
        let rows: Vec<&[u8]> = b.chunks(7).collect();
        assert_eq!(rows[3], [0, 9, 18, 28, 18, 9, 0]);
        assert_eq!((rows[1], rows[2], rows[0]), (&[0, 3, 6, 9, 6, 3, 0][..], &[0, 6, 12, 18, 12, 6, 0][..], &[0u8; 7][..]));
        assert_eq!(blur(&[0xFF; 4], 2, 2, 3), vec![1; 4]);
        let (w, h) = (9, 30);
        let mut px = vec![0u32; w * h];
        px[12 * w..13 * w].fill(0xFF);
        assert_eq!(blur(&px, w as i32, h as i32, 3), blur_all(&px, w, h, 3));
    }
}
