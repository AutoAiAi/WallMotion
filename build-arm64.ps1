# build-arm64.ps1 —— 使用 x64 宿主 Clang 交叉编译 Windows ARM64 版本
# 需要 MSYS2：ucrt64（x64 宿主的 clang++ / windres）与 clangarm64（ARM64 目标头文件、库与 CRT）。
# 产物：build-arm64\3A Wall Motion.exe、WebView2Loader.dll（ARM64）、shader_cache\*.cso
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$ucrt = "C:\msys64\ucrt64\bin"
$arm  = "C:\msys64\clangarm64"
$clang = "$ucrt\clang++.exe"
$windres = "$ucrt\windres.exe"
if (-not (Test-Path $clang)) { Write-Host "ARM64 build FAILED: clang++ not found at $clang"; exit 1 }
if (-not (Test-Path "$arm\lib\clang")) { Write-Host "ARM64 build FAILED: clangarm64 sysroot not found at $arm"; exit 1 }
$env:Path = "$ucrt;" + $env:Path

$srcs = @(
  "$root\src\main.cpp",
  "$root\src\renderer.cpp",
  "$root\src\particles.cpp",
  "$root\src\config.cpp",
  "$root\src\textlayer.cpp",
  "$root\src\scene_ocean.cpp",
  "$root\src\scene_nebula.cpp",
  "$root\src\scene_styles.cpp",
  "$root\src\walllogo.cpp",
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
  "$root\src\components.cpp",
  "$root\src\casting.cpp",
  "$root\recorder\recorder.cpp",
  "$root\src\kantu.cpp",
  "$root\src\pet.cpp",
  "$root\src\transfer.cpp",
  "$root\src\widget.cpp",
  "$root\src\nav.cpp",
  "$root\src\navbrowser.cpp",
  "$root\src\webwall.cpp",
  "$root\src\vault.cpp"
)
$libs = @("-ld3d11","-ldxgi","-ldcomp","-ld3dcompiler","-lshell32","-luser32","-lgdi32","-lole32","-luuid","-lshlwapi","-luxtheme","-lcomctl32","-lcomdlg32","-loleaut32","-luiautomationcore","-lwindowscodecs","-lmfplat","-lmfreadwrite","-lmfuuid","-lpropsys","-lwininet","-lmsimg32","-lgdiplus","-lws2_32","-liphlpapi","-ladvapi32","-lsetupapi","-lcfgmgr32","-lbcrypt","-lpdh","-lwinmm","-lwbemuuid","-lz")

$resDir = (Get-ChildItem "$arm\lib\clang" -Directory | Sort-Object Name -Descending | Select-Object -First 1).FullName
$armFwd = $arm -replace '\\','/'
$common = @(
  "--target=aarch64-w64-mingw32",
  "--sysroot=$armFwd",
  "-resource-dir=$($resDir -replace '\\','/')",
  "-stdlib=libc++",
  "-isystem", "$armFwd/include/c++/v1",
  "-L$armFwd/lib",
  "-fuse-ld=lld",
  "-rtlib=compiler-rt",
  "-unwindlib=libunwind",
  "-std=c++17", "-O2", "-municode", "-DNOMINMAX", "-DWM_RECORDER_AS_MODULE", "-w",
  "-I", "$root\src", "-I", "$root\third_party\webview2"
)

$tmp = Join-Path $env:TEMP "wm_arm64_build"
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
New-Item -ItemType Directory -Force -Path "$root\build-arm64" | Out-Null

Push-Location $tmp
try {
  # 生成资源 COFF 对象：windres 默认按 x64 输出，仅包含 .rsrc 资源段，改写 COFF Machine 为 ARM64 (0xAA64)
  $iconRes = "$tmp\app_icon.o"
  Push-Location "$root\src"
  & $windres -i app.rc -o $iconRes -O coff
  Pop-Location
  if ($LASTEXITCODE -ne 0 -or -not (Test-Path $iconRes)) { Write-Host "ARM64 icon resource build FAILED"; exit 1 }
  $rb = [IO.File]::ReadAllBytes($iconRes)
  if ($rb.Length -lt 2) { Write-Host "ARM64 icon resource build FAILED (empty)"; exit 1 }
  $rb[0] = 0x64; $rb[1] = 0xAA
  [IO.File]::WriteAllBytes($iconRes, $rb)

  Write-Host "[1/2] release build (arm64) ..."
  & $clang @common @srcs $iconRes -o "$tmp\3A Wall Motion.exe" @libs -static -s -mwindows
  if ($LASTEXITCODE -ne 0) { Write-Host "ARM64 release build FAILED"; exit 1 }

  function Copy-WithVerify([string]$src, [string]$dst) {
    $hash = (Get-FileHash -LiteralPath $src -Algorithm SHA256).Hash
    for ($try = 0; $try -lt 6; $try++) {
      try { Copy-Item -LiteralPath $src -Destination $dst -Force -ErrorAction Stop } catch { }
      if ((Test-Path -LiteralPath $dst) -and ((Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash -eq $hash)) { return $true }
      Start-Sleep -Milliseconds 250
    }
    return $false
  }
  $outExe = "$root\build-arm64\3A Wall Motion.exe"
  if (-not (Copy-WithVerify "$tmp\3A Wall Motion.exe" $outExe)) {
    Write-Host "copy ARM64 release exe FAILED (target locked?)"; exit 1
  }
  Copy-Item "$root\third_party\webview2\arm64\WebView2Loader.dll" "$root\build-arm64\WebView2Loader.dll" -Force

  # 着色器缓存与 CPU 架构无关：直接复用 x64 构建预热好的 .cso
  Write-Host "[2/2] copy shader cache ..."
  $cacheSrc = "$root\build\shader_cache"
  $cacheDst = "$root\build-arm64\shader_cache"
  if (Test-Path $cacheSrc) {
    New-Item -ItemType Directory -Force -Path $cacheDst | Out-Null
    Copy-Item "$cacheSrc\*" $cacheDst -Recurse -Force
  } else {
    Write-Warning "shader_cache missing (run build.ps1 first)"
  }
}
finally { Pop-Location }

Write-Host "ARM64 BUILD OK"
