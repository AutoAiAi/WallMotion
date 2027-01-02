#define MyAppName "3A动态桌面"
#define MyAppVersion "1.5.0"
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
Source: "F:\动态壁纸\build\PawnIO_setup.exe"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\RAMSPDToolkit-NDD.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\DiskInfoToolkit.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\BlackSharp.Core.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\System.Memory.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\System.Buffers.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\System.Numerics.Vectors.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\System.Runtime.CompilerServices.Unsafe.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\System.Threading.Tasks.Extensions.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "F:\动态壁纸\build\shader_cache\*"; DestDir: "{app}\shader_cache"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[InstallDelete]
Type: files; Name: "{app}\WmCpuTemp.sys"

[Run]
Filename: "{app}\WmCpuTemp.exe"; Parameters: "--install"; Flags: runhidden; StatusMsg: "Configuring CPU temperature component..."
Filename: "{app}\{#MyAppExeName}"; Description: "Launch {#MyAppName}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{sys}\sc.exe"; Parameters: "stop WmCpuTempSvc"; Flags: runhidden; RunOnceId: "StopCpuTempSvc"
Filename: "{sys}\sc.exe"; Parameters: "delete WmCpuTempSvc"; Flags: runhidden; RunOnceId: "DeleteCpuTempSvc"
Filename: "taskkill.exe"; Parameters: "/F /IM ""{#MyAppExeName}"""; Flags: runhidden; RunOnceId: "KillApp"
