# build-recorder.ps1 —— 可选：把 recorder\recorder.cpp 单独编译成独立小工具（主程序已内置屏幕录像，无需单独分发）
# 产出：dist\3AWallMotion-ScreenRecorder-x64.exe
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$toolchain = "C:\msys64\mingw64\bin"
if (-not (Test-Path "$toolchain\g++.exe")) { $toolchain = "C:\msys64\ucrt64\bin" }
$env:Path = "$toolchain;" + $env:Path

$tmp = Join-Path $env:TEMP "wm_recorder_build"
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
New-Item -ItemType Directory -Force -Path "$root\dist" | Out-Null

Push-Location "$root\recorder"
try {
  & windres -i recorder.rc -o "$tmp\recorder_icon.o" -O coff
  if ($LASTEXITCODE -ne 0) { Write-Host "recorder icon build FAILED"; exit 1 }
  $libs = @("-lmfplat","-lmfreadwrite","-lmfuuid","-lole32","-loleaut32","-luuid","-lgdi32","-luser32","-lshell32","-lshlwapi","-lgdiplus")
  & g++ -std=c++17 -O2 -municode -mwindows -DNOMINMAX -Wall -Wno-unused-variable `
        "$root\recorder\recorder.cpp" "$tmp\recorder_icon.o" `
        -o "$tmp\3AWallMotion-ScreenRecorder-x64.exe" @libs -static -s
  if ($LASTEXITCODE -ne 0) { Write-Host "recorder build FAILED"; exit 1 }
} finally { Pop-Location }

Copy-Item -LiteralPath "$tmp\3AWallMotion-ScreenRecorder-x64.exe" -Destination "$root\dist\3AWallMotion-ScreenRecorder-x64.exe" -Force
$f = Get-Item -LiteralPath "$root\dist\3AWallMotion-ScreenRecorder-x64.exe"
Write-Host ("RECORDER BUILD OK: " + $f.FullName + "  (" + $f.Length + " bytes)")