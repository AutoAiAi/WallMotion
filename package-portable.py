# -*- coding: utf-8 -*-
"""3A动态桌面 —— 免安装版（Portable）打包脚本

用法：python package-portable.py [--arch x64|arm64]
产出：
  x64   -> dist/WallMotion-Portable-<版本>.zip
  arm64 -> dist/WallMotion-Portable-<版本>-arm64.zip
内容：3A Wall Motion.exe + WebView2Loader.dll + shader_cache/*.cso + 使用说明.txt
"""
import os
import sys
import shutil
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
VERSION = "1.5.0"
ARCH = "x64"
args = sys.argv[1:]
for i, a in enumerate(args):
    if a == "--arch" and i + 1 < len(args):
        ARCH = args[i + 1].lower()
    elif a.startswith("--arch="):
        ARCH = a.split("=", 1)[1].lower()
if ARCH not in ("x64", "arm64"):
    sys.exit(f"不支持的架构: {ARCH}")

BUILD = ROOT / ("build-arm64" if ARCH == "arm64" else "build")
EXE = BUILD / "3A Wall Motion.exe"
CACHE = BUILD / "shader_cache"
DIST = ROOT / "dist"
OUT = DIST / (f"WallMotion-Portable-{VERSION}-arm64.zip" if ARCH == "arm64" else f"WallMotion-Portable-{VERSION}.zip")

# build.ps1 的 Copy-WithVerify 偶尔因 exe 被占用而跳过，导致 build 目录留着旧 exe。
# 若临时编译目录有更新的 release exe，先同步过来，保证打的是最新代码。
if ARCH == "x64":
    tmp_exe = Path(os.environ.get("TEMP", "")) / "nebula_build" / "3A Wall Motion.exe"
    if tmp_exe.exists() and (not EXE.exists() or tmp_exe.stat().st_mtime > EXE.stat().st_mtime):
        shutil.copy2(tmp_exe, EXE)
        print(f"[sync] 已同步最新 exe: {tmp_exe}")

if not EXE.exists():
    sys.exit(f"找不到主程序: {EXE}")
if not CACHE.exists():
    sys.exit(f"找不到着色器缓存: {CACHE}")
DIST.mkdir(exist_ok=True)

arch_note = "（Windows ARM64 版）" if ARCH == "arm64" else ""
readme = (
    f"3A WallMotion {VERSION} 免安装版 {arch_note}\r\n\r\n"
    "1. 双击「3A Wall Motion.exe」即可运行，无需安装，也不需要任何外部引擎。\r\n"
    "2. 程序没有主窗口，入口在右上角白色小鱼图标或右下角托盘图标。\r\n"
    "3. 桌面整理内置于主程序：托盘菜单「桌面整理」里可新建桌面格子、映射文件夹抽屉、\r\n"
    "   管理自动归类规则、整理桌面图标；桌面整理采用自绘图标、两行文件名与图片/视频/PDF 缩略图，自动对齐 RDI 图标格网。\r\n"
    "4. 配置保存在 %LOCALAPPDATA%\\3A Wall Motion\\config，删除该目录即可恢复默认设置。\r\n"
)

base = "3A WallMotion"
LOADER = BUILD / "WebView2Loader.dll"
with zipfile.ZipFile(OUT, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    z.writestr(f"{base}/使用说明.txt", readme.encode("utf-8-sig"))
    z.write(EXE, f"{base}/3A Wall Motion.exe")
    if LOADER.exists():
        z.write(LOADER, f"{base}/WebView2Loader.dll")
    if ARCH == "x64":
        for extra in ("WmCpuTemp.exe", "PawnIO_setup.exe", "LibreHardwareMonitorLib.dll", "HidSharp.dll", "RAMSPDToolkit-NDD.dll", "DiskInfoToolkit.dll", "BlackSharp.Core.dll", "System.Memory.dll", "System.Buffers.dll", "System.Numerics.Vectors.dll", "System.Runtime.CompilerServices.Unsafe.dll", "System.Threading.Tasks.Extensions.dll"):
            p = BUILD / extra
            if p.exists():
                z.write(p, f"{base}/{extra}")
    n = 0
    for f in sorted(CACHE.rglob("*")):
        if f.is_file():
            z.write(f, f"{base}/shader_cache/{f.name}")
            n += 1

print(f"PACK OK: {OUT}")
print(f"  arch         : {ARCH}")
print(f"  exe          : {EXE.stat().st_size} bytes")
print(f"  shader_cache : {n} files")
print(f"  zip          : {OUT.stat().st_size} bytes")
