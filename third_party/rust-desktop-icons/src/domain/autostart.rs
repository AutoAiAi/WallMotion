const APP: &str = "Rust Desktop Icons";

fn escape(s: &str) -> String {
    s.chars().fold(String::new(), |mut o, c| {
        match c {
            '&' => o.push_str("&amp;"),
            '<' => o.push_str("&lt;"),
            '>' => o.push_str("&gt;"),
            _ => o.push(c),
        }
        o
    })
}

pub fn name(sid: &str) -> String {
    match super::names::file_safe(sid).trim() {
        "" => APP.to_string(),
        u => format!("{APP} ({u})"),
    }
}

pub fn xml(exe: &str, dir: &str, sid: &str) -> String {
    let (exe, dir, user) = (escape(exe), escape(dir), escape(sid));
    format!(
        r#"<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <RegistrationInfo><Author>{APP}</Author><Description>Starts {APP} when you sign in.</Description></RegistrationInfo>
  <Triggers><LogonTrigger><Enabled>true</Enabled><UserId>{user}</UserId></LogonTrigger></Triggers>
  <Principals><Principal id="Author"><UserId>{user}</UserId><LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal></Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <AllowHardTerminate>false</AllowHardTerminate>
    <StartWhenAvailable>false</StartWhenAvailable>
    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>
    <IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>
    <AllowStartOnDemand>true</AllowStartOnDemand>
    <Enabled>true</Enabled>
    <Hidden>false</Hidden>
    <RunOnlyIfIdle>false</RunOnlyIfIdle>
    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
    <Priority>4</Priority>
  </Settings>
  <Actions Context="Author"><Exec><Command>{exe}</Command><WorkingDirectory>{dir}</WorkingDirectory></Exec></Actions>
</Task>"#
    )
}

pub fn points_to(xml: &str, exe: &str) -> bool {
    xml.to_lowercase().contains(&format!("<command>{}</command>", escape(exe)).to_lowercase())
}

pub fn disabled(approved: &[u8]) -> bool {
    approved.first().is_some_and(|b| b & 1 == 1)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_task_is_named_after_the_account_without_forbidden_characters() {
        assert_eq!(name("S-1-5-21-1-2-3-1000"), "Rust Desktop Icons (S-1-5-21-1-2-3-1000)");
        assert_eq!(name(r"a:b*c\d"), "Rust Desktop Icons (abcd)");
        assert_eq!((name(""), name(" ?")), (APP.into(), APP.into()));
    }

    #[test]
    fn the_task_starts_the_exe_at_sign_in_for_that_user_and_never_stops_it() {
        let x = xml(r"C:\O'Neil & B\rdi.exe", r"C:\O'Neil & B", "S-1-5-21-9<");
        assert!(x.contains(r"<Command>C:\O'Neil &amp; B\rdi.exe</Command>"));
        assert!(x.contains(r"<WorkingDirectory>C:\O'Neil &amp; B</WorkingDirectory>"));
        assert_eq!(x.matches("<UserId>S-1-5-21-9&lt;</UserId>").count(), 2);
        assert!(x.contains("<LogonTrigger>") && x.contains("<RunLevel>LeastPrivilege</RunLevel>"));
        assert!(x.contains("<ExecutionTimeLimit>PT0S</ExecutionTimeLimit>") && x.contains("<Priority>4</Priority>"));
        assert!(x.contains("<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"));
        assert!(points_to(&x, r"c:\o'neil & b\RDI.exe") && !points_to(&x, r"C:\O'Neil & B\other.exe"));
    }

    #[test]
    fn startup_apps_mark_an_entry_disabled_with_an_odd_first_byte() {
        assert!(disabled(&[3, 0, 0]) && disabled(&[1]));
        assert!(!disabled(&[2, 0, 0]) && !disabled(&[6]) && !disabled(&[]));
    }
}
