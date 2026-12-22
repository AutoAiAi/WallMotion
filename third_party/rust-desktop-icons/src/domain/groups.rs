use super::{Config, Fence};

pub fn guid(b: &[u8]) -> Option<String> {
    let b: &[u8; 16] = b.get(..16)?.try_into().ok()?;
    let (d1, d2, d3) = (u32::from_le_bytes([b[0], b[1], b[2], b[3]]), u16::from_le_bytes([b[4], b[5]]), u16::from_le_bytes([b[6], b[7]]));
    let tail: String = b[10..].iter().map(|x| format!("{x:02X}")).collect();
    Some(format!("{{{d1:08X}-{d2:04X}-{d3:04X}-{:02X}{:02X}-{tail}}}", b[8], b[9]))
}

pub fn guids(b: &[u8]) -> Vec<String> {
    b.as_chunks::<16>().0.iter().filter_map(|c| guid(c)).collect()
}

pub fn utf16z(b: &[u8]) -> Option<String> {
    let w: Vec<u16> = b.as_chunks::<2>().0.iter().map(|c| u16::from_le_bytes(*c)).take_while(|c| *c != 0).collect();
    Some(String::from_utf16_lossy(&w).trim().to_string()).filter(|s| !s.is_empty())
}

impl Fence {
    pub fn shown_on(&self, current: Option<&str>, all: &[String]) -> bool {
        match (self.desktop.as_deref(), current) {
            (Some(d), Some(c)) if all.iter().any(|x| x.eq_ignore_ascii_case(d)) => d.eq_ignore_ascii_case(c),
            _ => true,
        }
    }
}

impl Config {
    pub fn mates(&self, id: u64) -> Vec<u64> {
        let Some(g) = self.fence(id).and_then(|f| f.group) else { return vec![] };
        self.fences.iter().filter(|f| f.id != id && f.group == Some(g)).map(|f| f.id).collect()
    }

    pub fn immovable(&self, id: u64) -> bool {
        std::iter::once(id).chain(self.mates(id)).any(|m| self.fence(m).is_some_and(|f| f.locked))
    }

    pub fn group_with(&mut self, a: u64, b: u64) {
        let (ga, gb) = (self.fence(a).and_then(|f| f.group), self.fence(b).and_then(|f| f.group));
        let used: Vec<u64> = self.fences.iter().filter_map(|f| f.group).collect();
        let g = ga.or(gb).unwrap_or_else(|| (1..).find(|g| !used.contains(g)).unwrap_or(1));
        for f in self.fences.iter_mut().filter(|f| f.id == a || f.id == b || (f.group.is_some() && (f.group == ga || f.group == gb))) {
            f.group = Some(g);
        }
    }

    pub fn ungroup(&mut self, id: u64) {
        let Some(g) = self.fence(id).and_then(|f| f.group) else { return };
        self.fence_mut(id).iter_mut().for_each(|f| f.group = None);
        if self.fences.iter().filter(|f| f.group == Some(g)).count() < 2 {
            self.fences.iter_mut().filter(|f| f.group == Some(g)).for_each(|f| f.group = None);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::domain::Look;

    #[test]
    fn registry_guids() {
        let mut b = vec![0x78, 0x56, 0x34, 0x12, 0xBC, 0x9A, 0xF0, 0xDE, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08];
        assert_eq!(guid(&b).as_deref(), Some("{12345678-9ABC-DEF0-0102-030405060708}"));
        b.extend([0u8; 16]);
        assert_eq!(guids(&b).len(), 2);
        assert_eq!(guid(&b[..10]), None);
        let name: Vec<u8> = "Travail\0x".encode_utf16().flat_map(|c| c.to_le_bytes()).collect();
        assert_eq!((utf16z(&name).as_deref(), utf16z(&[0, 0]), utf16z(&[32, 0])), (Some("Travail"), None, None));
        let mut f = Fence::new(1, "A", (0, 0, 100, 100), Look::default());
        let all = ["{ABC}".to_string(), "{DEF}".to_string()];
        assert!(f.shown_on(Some("{X}"), &all) && f.shown_on(None, &all));
        f.desktop = Some("{abc}".into());
        assert!(f.shown_on(Some("{ABC}"), &all) && !f.shown_on(Some("{DEF}"), &all) && f.shown_on(None, &all));
        assert!(f.shown_on(Some("{DEF}"), &all[1..]));
    }

    #[test]
    fn groups_merge_and_dissolve() {
        let fence = |id| Fence::new(id, "F", (0, 0, 100, 100), Look::default());
        let mut c = Config { fences: (1..=4).map(fence).collect(), ..Config::default() };
        c.group_with(1, 2);
        c.group_with(3, 4);
        assert_eq!((c.mates(1), c.mates(3)), (vec![2], vec![4]));
        c.group_with(2, 3);
        assert_eq!(c.mates(1), vec![2, 3, 4]);
        c.ungroup(4);
        assert_eq!((c.mates(1), c.mates(4)), (vec![2, 3], vec![]));
        c.ungroup(1);
        assert_eq!((c.mates(2), c.mates(1)), (vec![3], vec![]));
        c.ungroup(2);
        assert!(c.fences.iter().all(|f| f.group.is_none()));
    }

    #[test]
    fn a_locked_fence_holds_its_whole_group_in_place() {
        let fence = |id| Fence::new(id, "F", (0, 0, 100, 100), Look::default());
        let mut c = Config { fences: (1..=3).map(fence).collect(), ..Config::default() };
        c.fences[1].locked = true;
        assert!(!c.immovable(1) && c.immovable(2));
        c.group_with(1, 2);
        assert!(c.immovable(1) && c.immovable(2) && !c.immovable(3));
    }
}
