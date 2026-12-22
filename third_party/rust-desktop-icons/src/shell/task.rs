use crate::domain::autostart;
use crate::win::user_sid;
use std::path::Path;
use windows::{
    Win32::System::{
        Com::{CLSCTX_INPROC_SERVER, CoCreateInstance},
        TaskScheduler::{ITaskFolder, ITaskService, TASK_CREATE_OR_UPDATE, TASK_LOGON_INTERACTIVE_TOKEN, TaskScheduler},
        Variant::VARIANT,
    },
    core::BSTR,
};

fn root() -> Option<(ITaskFolder, BSTR)> {
    let (v, name) = (VARIANT::default(), BSTR::from(autostart::name(&user_sid()?)));
    unsafe {
        let svc: ITaskService = CoCreateInstance(&TaskScheduler, None, CLSCTX_INPROC_SERVER).ok()?;
        svc.Connect(&v, &v, &v, &v).ok()?;
        Some((svc.GetFolder(&BSTR::from("\\")).ok()?, name))
    }
}

pub fn register(exe: &Path) -> bool {
    let (Some((f, name)), Some(user), Some(dir)) = (root(), user_sid(), exe.parent()) else { return false };
    let xml = autostart::xml(&exe.display().to_string(), &dir.display().to_string(), &user);
    let v = VARIANT::default();
    unsafe { f.RegisterTask(&name, &BSTR::from(xml), TASK_CREATE_OR_UPDATE.0, &v, &v, TASK_LOGON_INTERACTIVE_TOKEN, &v) }.is_ok()
}

pub fn points_to(exe: &Path) -> bool {
    let Some((f, name)) = root() else { return false };
    unsafe { f.GetTask(&name).and_then(|t| t.Xml()) }.is_ok_and(|x| autostart::points_to(&x.to_string(), &exe.display().to_string()))
}

pub fn delete() -> bool {
    let Some((f, name)) = root() else { return false };
    unsafe { f.DeleteTask(&name, 0).is_ok() || f.GetTask(&name).is_err() }
}
