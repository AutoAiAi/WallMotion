use std::sync::OnceLock;
use windows::{
    Win32::{
        Foundation::{CloseHandle, HANDLE, HLOCAL, LocalFree},
        Security::{
            Authorization::ConvertSidToStringSidW, GetTokenInformation, TOKEN_ELEVATION, TOKEN_INFORMATION_CLASS, TOKEN_QUERY, TOKEN_USER,
            TokenElevation, TokenUser,
        },
        System::Threading::{GetCurrentProcess, OpenProcessToken},
    },
    core::PWSTR,
};

fn info(class: TOKEN_INFORMATION_CLASS) -> Option<Vec<u64>> {
    info_of(unsafe { GetCurrentProcess() }, class)
}

fn info_of(process: HANDLE, class: TOKEN_INFORMATION_CLASS) -> Option<Vec<u64>> {
    unsafe {
        let mut token = HANDLE::default();
        OpenProcessToken(process, TOKEN_QUERY, &mut token).ok()?;
        let mut n = 0;
        let _ = GetTokenInformation(token, class, None, 0, &mut n);
        let mut buf = vec![0u64; (n as usize).div_ceil(8).max(1)];
        let ok = GetTokenInformation(token, class, Some(buf.as_mut_ptr().cast()), n, &mut n).is_ok();
        let _ = CloseHandle(token);
        ok.then_some(buf)
    }
}

pub fn elevated() -> bool {
    static ELEVATED: OnceLock<bool> = OnceLock::new();
    *ELEVATED.get_or_init(|| info(TokenElevation).is_some_and(|b| unsafe { (*b.as_ptr().cast::<TOKEN_ELEVATION>()).TokenIsElevated != 0 }))
}

pub fn elevated_pid(pid: u32) -> Option<bool> {
    use windows::Win32::System::Threading::{OpenProcess, PROCESS_QUERY_LIMITED_INFORMATION};
    let process = unsafe { OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, false, pid) }.ok()?;
    let b = info_of(process, TokenElevation);
    let _ = unsafe { CloseHandle(process) };
    b.map(|b| unsafe { (*b.as_ptr().cast::<TOKEN_ELEVATION>()).TokenIsElevated != 0 })
}

pub fn user_sid() -> Option<String> {
    let b = info(TokenUser)?;
    unsafe {
        let mut s = PWSTR::null();
        ConvertSidToStringSidW((*b.as_ptr().cast::<TOKEN_USER>()).User.Sid, &mut s).ok()?;
        let out = s.to_string().ok();
        let _ = LocalFree(Some(HLOCAL(s.0.cast())));
        out
    }
}
