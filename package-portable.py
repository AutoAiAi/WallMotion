# -*- coding: utf-8 -*-
"""3A动态桌面 —— 免安装版（Portable）打包脚本

用法：python package-portable.py
产出：dist/WallMotion-Portable-<版本>.zip
内容：3A Wall Motion.exe + shader_cache/*.cso + 使用说明.txt
"""
import os
import sys
import shutil
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
VERSION = "1.3.0"
EXE = ROOT / "build" / "3A Wall Motion.exe"
RDI = ROOT / "build" / "rust-desktop-icons.exe"
CACHE = ROOT / "build" / "shader_cache"
DIST = ROOT / "dist"
OUT = DIST / f"WallMotion-Portable-{VERSION}.zip"

# build.ps1 的 Copy-WithVerify 偶尔因 exe 被占用而跳过，导致 build 目录留着旧 exe。
# 若临时编译目录有更新的 release exe，先同步过来，保证打的是最新代码。
tmp_exe = Path(os.environ.get("TEMP", "")) / "nebula_build" / "3A WallMotion.exe"
if tmp_exe.exists() and (not EXE.exists() or tmp_exe.stat().st_mtime > EXE.stat().st_mtime):
    shutil.copy2(tmp_exe, EXE)
    print(f"[sync] 已同步最新 exe: {tmp_exe}")

if not EXE.exists():
    sys.exit(f"找不到主程序: {EXE}")
if not RDI.exists():
    sys.exit(f"找不到桌面整理引擎: {RDI}（从 third_party/rust-desktop-icons 构建后复制到 build/）")
if not CACHE.exists():
    sys.exit(f"找不到着色器缓存: {CACHE}")
DIST.mkdir(exist_ok=True)

readme = (
    f"3A WallMotion {VERSION} 免安装版\r\n\r\n"
    "1. 双击「3A Wall Motion.exe」即可运行，无需安装。\r\n"
    "2. 程序没有主窗口，入口在右上角白色小鱼图标或右下角托盘图标。\r\n"
    "3. 桌面整理由同目录的 rust-desktop-icons.exe（Rust Desktop Icons，MIT）接管，随主程序自动启动/关闭；\r\n"
    "   托盘菜单「桌面整理」里可新建整理框、打开引擎设置；两个 exe 必须保持在同一目录，否则桌面整理不可用。\r\n"
    "4. 配置保存在 %LOCALAPPDATA%\\3A Wall Motion\\config，删除该目录即可恢复默认设置。\r\n"
)

base = "3A WallMotion"
with zipfile.ZipFile(OUT, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    z.writestr(f"{base}/使用说明.txt", readme.encode("utf-8-sig"))
    z.write(EXE, f"{base}/3A Wall Motion.exe")
    z.write(RDI, f"{base}/rust-desktop-icons.exe")
    n = 0
    for f in sorted(CACHE.rglob("*")):
        if f.is_file():
            z.write(f, f"{base}/shader_cache/{f.name}")
            n += 1

print(f"PACK OK: {OUT}")
print(f"  exe          : {EXE.stat().st_size} bytes")
print(f"  rdi          : {RDI.stat().st_size} bytes")
print(f"  shader_cache : {n} files")
print(f"  zip          : {OUT.stat().st_size} bytes")
