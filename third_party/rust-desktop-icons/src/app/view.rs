use crate::{
    domain::{Fence, side::Side},
    layered::Frame,
    shell,
};
use std::{collections::HashSet, path::PathBuf};
use windows::Win32::{Foundation::HWND, UI::Shell::IContextMenu};

#[derive(Clone, PartialEq)]
pub struct Item {
    pub path: PathBuf,
    pub name: Vec<u16>,
    pub icon: i32,
    pub thumb: Option<std::sync::Arc<crate::shell::thumb::Thumb>>,
    pub info: Option<Box<crate::shell::details::Info>>,
}

pub struct Filter {
    pub query: String,
    pub all: Vec<Item>,
    pub caret: bool,
}

pub enum Rename {
    Title(u64),
    Item(PathBuf),
}

pub struct Note {
    pub ed: crate::domain::note::Editor,
    pub tab: u64,
    pub caret: bool,
    pub palette: bool,
    pub drag: bool,
    pub goal: Option<i32>,
    pub hot: Option<usize>,
    pub before: Option<crate::domain::Config>,
}

pub struct View {
    pub hwnd: HWND,
    pub id: u64,
    pub items: Vec<Item>,
    pub shown: Option<(u64, Option<PathBuf>)>,
    pub scroll: i32,
    pub max_scroll: i32,
    pub edit: Option<(HWND, Rename)>,
    pub native: Option<IContextMenu>,
    pub hover: Option<usize>,
    pub inside: bool,
    pub hold: bool,
    pub unroll: f32,
    pub floor: i32,
    pub reach: i32,
    pub opening: bool,
    pub side: Side,
    pub glow: f32,
    pub tick: Option<f64>,
    pub frame: Option<Frame>,
    pub grow: Option<(i32, f32)>,
    pub reveal: bool,
    pub out: bool,
    pub arm: bool,
    pub labels: Option<crate::layered::Labels>,
    pub wall: Option<((i32, i32, i32, i32), u32)>,
    pub frost: Option<crate::render::frost::Cached>,
    pub filter: Option<Filter>,
    pub note: Option<Note>,
    pub cursor: Option<usize>,
    pub sizing: bool,
    pub busy: bool,
    pub drag: Option<([i32; 4], (i32, i32))>,
    pub watches: Vec<shell::Watch>,
    pub desk_watch: Vec<u64>,
    pub blind: Vec<usize>,
    pub cache: Vec<(u64, Vec<Item>)>,
    pub gens: Vec<(u64, u64)>,
    pub dirty: Vec<usize>,
    pub loading: Option<u64>,
    pub missing: bool,
    pub queued: Vec<crate::domain::Tab>,
    pub browse: Vec<PathBuf>,
    pub backed: bool,
    pub bar_tab: Option<usize>,
    pub selected: HashSet<PathBuf>,
    pub rename: Option<PathBuf>,
    pub fresh: bool,
    pub band: Option<((i32, i32), (i32, i32))>,
    pub band_base: HashSet<PathBuf>,
    pub gap_drag: Option<PathBuf>,
    pub live: Option<crate::domain::slide::Live<PathBuf>>,
    pub slide: Option<crate::domain::slide::Slide<PathBuf>>,
    pub stale: bool,
    pub resize: Option<(usize, Vec<crate::domain::columns::Column>, Vec<crate::domain::columns::Span>)>,
}

impl View {
    pub fn all(&self) -> &[Item] {
        self.filter.as_ref().map_or(&self.items, |f| &f.all)
    }

    pub(super) fn new(hwnd: HWND, f: &Fence) -> Self {
        let unroll = f.unrolled();
        let glow = if f.look.chameleon { 0. } else { 1. };
        Self {
            hwnd,
            id: f.id,
            items: vec![],
            shown: None,
            scroll: 0,
            max_scroll: 0,
            edit: None,
            native: None,
            hover: None,
            inside: false,
            hold: false,
            floor: 0,
            reach: 0,
            unroll,
            opening: false,
            side: Side::default(),
            glow,
            tick: None,
            frame: None,
            grow: None,
            reveal: false,
            out: false,
            arm: false,
            labels: None,
            wall: None,
            frost: None,
            filter: None,
            note: None,
            cursor: None,
            sizing: false,
            busy: false,
            drag: None,
            watches: vec![],
            desk_watch: vec![],
            blind: vec![],
            cache: vec![],
            gens: vec![],
            dirty: vec![],
            loading: None,
            missing: false,
            queued: vec![],
            browse: vec![],
            backed: false,
            bar_tab: None,
            selected: HashSet::new(),
            rename: None,
            fresh: false,
            band: None,
            band_base: HashSet::new(),
            gap_drag: None,
            live: None,
            slide: None,
            resize: None,
            stale: false,
        }
    }
}
