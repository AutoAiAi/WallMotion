use super::columns::Mode;
use super::{Config, Fence, Look};
use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum Field {
    Color,
    Alpha,
    Icon,
    Tint,
    Chameleon,
    AutoHeight,
    Labels,
    Align,
    LabelSize,
    LabelColor,
    Spacing,
    Browse,
    TitleAlign,
    TitleSize,
    BarColor,
    BarHover,
    Wallpaper,
    Thumbs,
    Corner,
    Home,
    List,
    Glass,
    Borderless,
    Click,
}

impl Field {
    pub const ALL: [Field; 24] = [
        Field::Color,
        Field::Alpha,
        Field::Icon,
        Field::Tint,
        Field::Chameleon,
        Field::AutoHeight,
        Field::Labels,
        Field::Align,
        Field::LabelSize,
        Field::LabelColor,
        Field::Spacing,
        Field::Browse,
        Field::TitleAlign,
        Field::TitleSize,
        Field::BarColor,
        Field::BarHover,
        Field::Wallpaper,
        Field::Thumbs,
        Field::Corner,
        Field::Home,
        Field::List,
        Field::Glass,
        Field::Borderless,
        Field::Click,
    ];

    fn copy(self, from: &Look, to: &mut Look) {
        match self {
            Field::Color => to.color = from.color,
            Field::Alpha => to.alpha = from.alpha,
            Field::Icon => to.icon = from.icon,
            Field::Tint => to.tint = from.tint,
            Field::Chameleon => to.chameleon = from.chameleon,
            Field::AutoHeight => to.auto_height = from.auto_height,
            Field::Labels => to.labels = from.labels,
            Field::Align => to.align = from.align,
            Field::LabelSize => to.label_size = from.label_size,
            Field::LabelColor => to.label_color = from.label_color,
            Field::Spacing => to.spacing = from.spacing,
            Field::Browse => to.browse = from.browse,
            Field::TitleAlign => to.title_align = from.title_align,
            Field::TitleSize => to.title_size = from.title_size,
            Field::BarColor => to.bar_color = from.bar_color,
            Field::BarHover => to.bar_hover = from.bar_hover,
            Field::Wallpaper => to.wallpaper = from.wallpaper,
            Field::Thumbs => to.thumbs = from.thumbs,
            Field::Corner => (to.corner, to.corners) = (from.corner, from.corners),
            Field::Home => to.home = from.home,
            Field::List => to.list = from.list,
            Field::Glass => to.glass = from.glass,
            Field::Borderless => to.borderless = from.borderless,
            Field::Click => to.click = from.click,
        }
    }

    fn differs(self, a: &Look, b: &Look) -> bool {
        let mut c = b.clone();
        self.copy(a, &mut c);
        c != *b
    }
}

impl Fence {
    pub fn set(&mut self, field: Field, edit: impl FnOnce(&mut Look)) {
        edit(&mut self.look);
        let custom = self.custom.get_or_insert_with(Vec::new);
        if !custom.contains(&field) {
            custom.push(field);
        }
    }

    pub fn customized(&self) -> bool {
        self.custom.as_ref().is_some_and(|c| !c.is_empty())
    }
}

impl Config {
    pub fn inherit(&mut self) {
        let base = self.look.clone();
        for f in &mut self.fences {
            let mut custom = f.custom.take().unwrap_or_else(|| Field::ALL.into_iter().filter(|x| x.differs(&f.look, &base)).collect());
            if custom.contains(&Field::List) {
                let mode = if f.look.list { Mode::List } else { Mode::Icons };
                f.tabs.iter_mut().filter(|t| t.view.is_none()).for_each(|t| t.view = Some(mode));
                custom.retain(|x| *x != Field::List);
            }
            for field in Field::ALL.into_iter().filter(|x| !custom.contains(x)) {
                field.copy(&base, &mut f.look);
            }
            f.custom = Some(custom);
        }
    }

    pub fn restyle(&mut self, fence: u64, edit: impl FnOnce(&mut Look)) {
        let Some(f) = self.fence_mut(fence) else { return };
        let mut look = f.look.clone();
        edit(&mut look);
        let changed: Vec<Field> = Field::ALL.into_iter().filter(|x| x.differs(&look, &f.look)).collect();
        for field in changed {
            f.set(field, |l| field.copy(&look, l));
        }
    }

    pub fn own(&self, fence: u64, field: Field) -> bool {
        self.fence(fence).and_then(|f| f.custom.as_ref()).is_some_and(|c| c.contains(&field))
    }

    pub fn unset(&mut self, fence: u64, field: Field) {
        if let Some(c) = self.fence_mut(fence).and_then(|f| f.custom.as_mut()) {
            c.retain(|x| *x != field);
        }
        self.inherit();
    }

    pub fn reset_look(&mut self, fence: Option<u64>) {
        for f in self.fences.iter_mut().filter(|f| fence.is_none_or(|id| f.id == id)) {
            f.custom = Some(vec![]);
        }
        self.inherit();
    }
}

#[cfg(test)]
#[path = "inherit_tests.rs"]
mod tests;
