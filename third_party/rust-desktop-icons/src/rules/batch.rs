use crate::{domain::Config, fence, keep, store};
use std::path::{Path, PathBuf};

pub struct Batch {
    keep: bool,
    places: Vec<((u64, u64), Vec<PathBuf>)>,
    touched: Vec<u64>,
}

impl Batch {
    pub fn new(keep: bool) -> Self {
        Batch { keep, places: vec![], touched: vec![] }
    }

    pub fn put(&mut self, cfg: &Config, p: &Path, (f, t): (u64, u64)) -> Result<bool, (String, bool)> {
        if self.keep {
            match self.places.iter_mut().find(|(k, _)| *k == (f, t)) {
                Some((_, v)) => v.push(p.to_path_buf()),
                None => self.places.push(((f, t), vec![p.to_path_buf()])),
            }
            self.touched.push(f);
            return Ok(true);
        }
        let Some(tab) = cfg.tab(f, t) else { return Ok(false) };
        store::move_into(p, &store::tab_dir(tab)).map_err(|e| (format!("{} ({e})", store::name(p)), store::busy(&e)))?;
        self.touched.push(f);
        Ok(true)
    }

    pub fn from(&mut self, fence: u64) {
        self.touched.push(fence);
    }

    pub fn finish(mut self) -> Vec<String> {
        let errors = self.places.drain(..).flat_map(|((f, t), paths)| keep::place(&paths, f, t)).collect();
        self.touched.sort_unstable();
        self.touched.dedup();
        self.touched.iter().filter_map(|id| fence::window(*id)).for_each(fence::reload);
        errors
    }
}
