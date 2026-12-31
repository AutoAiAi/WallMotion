#define MyAppName "3A动态桌面"
#define MyAppVersion "1.4.9"
#define MyAppPublisher "AutoAiAi"
#define MyAppURL "https://autoaiai.com/wallmotion/"
#define MyAppExeName "3A Wall Motion.exe"

[Setup]
AppId={{9D3F6C2A-8B1E-4B7E-9C5D-3A57E6B1C9D2}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL=https://github.com/AutoAiAi/WallMotion/issues
AppUpdatesURL=https://github.com/AutoAiAi/WallMotion/releases
DefaultDirName={localappdata}\Programs\WallMotion
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputDir=F:\动态壁纸\dist
OutputBaseFilename=3AWallMotion-{#MyAppVersion}-x64-Setup
SetupIconFile=F:\动态壁纸\src\app.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Additional icons:"; Flags: checkedonce

[Files]
Source: "F:\动态壁纸\build\3A Wall Motion.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "F:\动态壁纸\build\WebView2Loader.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\WmCpuTemp.exe"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\LibreHardwareMonitorLib.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\HidSharp.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\WmCpuTemp.sys"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\shader_cache\*"; DestDir: "{app}\shader_cache"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "Launch {#MyAppName}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "taskkill.exe"; Parameters: "/F /IM ""{#MyAppExeName}"""; Flags: runhidden; RunOnceId: "KillApp"
