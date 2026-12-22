# build.ps1 —— 一键编译（需要 MSYS2 MinGW64 的 g++）
# 说明：gcc 在 Windows 下对非 ASCII 输出路径支持不佳，先编到临时 ASCII 目录再拷回。
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
# 优先用本机实际存在的 MSYS2 工具链（旧脚本写死 mingw64，但很多机器只装了 ucrt64）
$toolchain = "C:\msys64\mingw64\bin"
if (-not (Test-Path "$toolchain\g++.exe")) { $toolchain = "C:\msys64\ucrt64\bin" }
$env:Path = "$toolchain;" + $env:Path

$srcs = @(
  "$root\src\main.cpp",
  "$root\src\renderer.cpp",
  "$root\src\particles.cpp",
  "$root\src\config.cpp",
  "$root\src\textlayer.cpp",
  "$root\src\scene_ocean.cpp",
    "$root\src\scene_nebula.cpp",
  "$root\src\scene_styles.cpp",
  "$root\src\scene_video.cpp",
  "$root\src\scene_image.cpp",
  "$root\src\scene_desktop.cpp",
  "$root\src\onlinephotos.cpp",
  "$root\src\video.cpp",
  "$root\src\icons.cpp",
  "$root\src\search.cpp",
  "$root\src\macbar.cpp",
  "$root\src\overlay.cpp",
  "$root\src\update.cpp",
  "$root\src\kantu.cpp",
  "$root\src\pet.cpp",
  "$root\src\transfer.cpp"
)
$libs = @("-ld3d11","-ldxgi","-ldcomp","-ld3dcompiler","-lshell32","-luser32","-lgdi32","-lole32","-luuid","-lshlwapi","-luxtheme","-lcomctl32","-lcomdlg32","-loleaut32","-lwindowscodecs","-lmfplat","-lmfreadwrite","-lmfuuid","-lpropsys","-lwininet","-lmsimg32","-lgdiplus","-lws2_32","-liphlpapi")
$common = @("-std=c++17","-O2","-municode","-DNOMINMAX","-Wall","-Wno-unused-variable","-I","$root\src")

$tmp = Join-Path $env:TEMP "nebula_build"
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
New-Item -ItemType Directory -Force -Path "$root\build" | Out-Null

Push-Location $tmp
try {
  # 编译应用图标资源（windres 从 src 目录解析 app.ico 的相对路径）
  $iconRes = "$tmp\app_icon.o"
  Push-Location "$root\src"
  & windres -i app.rc -o $iconRes -O coff
  Pop-Location
  if ($LASTEXITCODE -ne 0 -or -not (Test-Path $iconRes)) {
    Write-Host "icon resource build FAILED"; exit 1
  }

  Write-Host "[1/2] console debug build ..."
  & g++ @common @srcs $iconRes -o "$tmp\3A WallMotion_dbg.exe" @libs -static
  if ($LASTEXITCODE -ne 0) { Write-Host "debug build FAILED"; exit 1 }

  Write-Host "[2/2] release build ..."
  & g++ @common "-mwindows" @srcs $iconRes -o "$tmp\3A WallMotion.exe" @libs -static -s
  if ($LASTEXITCODE -ne 0) { Write-Host "release build FAILED"; exit 1 }

  # 注意：发布产物的文件名里带空格（3A Wall Motion.exe），快捷方式和开机启动都指向它；
  # 之前脚本写成了不带空格的 3A WallMotion.exe，每次构建都写到了另一个文件，
  # 真正被启动的旧 exe 根本没被替换（改了代码却像没生效）。
  # 目标 exe 偶尔被杀软/资源管理器短暂占用，Copy-Item 会静默跳过（实测：debug 更新了、release 还是旧文件）
  # 所以拷贝后按文件长度校验，不一致就重试几次，仍失败直接报错，避免“编译成功但跑的是旧程序”。
  function Copy-WithVerify([string]$src, [string]$dst) {
    $hash = (Get-FileHash -LiteralPath $src -Algorithm SHA256).Hash
    for ($try = 0; $try -lt 6; $try++) {
      try { Copy-Item -LiteralPath $src -Destination $dst -Force -ErrorAction Stop } catch { }
      if ((Test-Path -LiteralPath $dst) -and ((Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash -eq $hash)) { return $true }
      Start-Sleep -Milliseconds 250
    }
    return $false
  }
  if (-not (Copy-WithVerify "$tmp\3A WallMotion.exe" "$root\build\3A Wall Motion.exe")) {
    Write-Host "copy release exe FAILED (target locked?)"; exit 1
  }
  if (-not (Copy-WithVerify "$tmp\3A WallMotion_dbg.exe" "$root\build\3A WallMotion_dbg.exe")) {
    Write-Host "copy debug exe FAILED (target locked?)"; exit 1
  }
  # 清理旧版本误写出的无空格文件名（历史 bug 留下的副本）
  Remove-Item "$root\build\3A WallMotion.exe" -ErrorAction SilentlyContinue

  # 预热着色器缓存：让用户第一次启动也不必等 500ms 的 HLSL 编译。
  # 结果写到 build\shader_cache\*.cso，运行时按 exe 同目录查找，随 build 目录一起分发。
  Write-Host "[3/3] warming shader cache ..."
  $log = "$root\build\wallpaper_log.txt"
  Remove-Item $log -ErrorAction SilentlyContinue
  Start-Process -FilePath "$root\build\3A Wall Motion.exe" -ArgumentList "--precompile-shaders" -Wait -WindowStyle Hidden
  if ((Test-Path $log) -and ((Get-Content $log -Raw) -match "precompile shaders ok")) {
    Write-Host "shader cache warmed"
  } else {
    Write-Host "WARN: shader precompile did not confirm (see wallpaper_log.txt)"
  }
  Remove-Item $log -ErrorAction SilentlyContinue
  # Desktop organizer engine (Rust Desktop Icons): prebuilt exe shipped next to the app.
  # Source lives in third_party\rust-desktop-icons (cargo build --release); sync if a newer build exists there.
  $rdiDst = "$root\build\rust-desktop-icons.exe"
  $rdiSrc = "$root\third_party\rust-desktop-icons\target\release\rust-desktop-icons.exe"
  if ((Test-Path -LiteralPath $rdiSrc) -and ((!(Test-Path -LiteralPath $rdiDst)) -or ((Get-Item -LiteralPath $rdiSrc).LastWriteTimeUtc -gt (Get-Item -LiteralPath $rdiDst).LastWriteTimeUtc))) {
    Copy-Item -LiteralPath $rdiSrc -Destination $rdiDst -Force
  }
  if (-not (Test-Path -LiteralPath $rdiDst)) {
    Write-Host "WARN: build\rust-desktop-icons.exe missing (desktop organizer engine; desktop organizing will be unavailable)"
  }
}
finally { Pop-Location }

Write-Host "BUILD OK"
