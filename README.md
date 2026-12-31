# WallMotion · 3A Dynamic Desktop

> **Real-time live wallpapers + a cleaner desktop, in one lightweight executable.** Every frame is rendered live by your own GPU — no video loops, no bundled media.

**WallMotion (3A Dynamic Desktop)** is a lightweight Windows desktop companion that combines GPU-rendered live wallpapers, a wallpaper library, a fenced desktop organizer, a macOS-style Dock and menu bar, desktop widgets, a desktop pet, phone-to-PC QR file transfer, a web navigator panel, and a playable **Fishing Master** wallpaper you can play directly on the desktop.

- **Official Website**: https://autoaiai.com/wallmotion/
- **Download (Portable, no account required)**: https://autoaiai.com/wallmotion/3A-WallMotion.exe
- **Source & Releases**: https://github.com/AutoAiAi/WallMotion
- **Issues & Feedback**: https://github.com/AutoAiAi/WallMotion/issues
- **License**: [GNU AGPLv3](./LICENSE)
- **Current Version**: v1.4.8
- **Language / 语言**: English (primary) · 简体中文（见文末中文说明）

---

## Features

### 1. Live Wallpapers — all rendered in real time

Every scene is drawn frame-by-frame by full-screen HLSL shaders: no video loops, no external assets. Move the mouse into the scene and it responds.

| Wallpaper | Highlights |
| --- | --- |
| **Fishing Master** (Windows default) | Seabed fish schools, seaweed, bubbles and caustic light; playable right on the desktop — left-click to cast a net, catch fish for coins and score, chain catches for combo bonuses. Golden arowana 60 pts, shark 100 pts. |
| **Nebula Field** (macOS default) | Ink-purple to indigo deep space with drifting nebulae and stardust; mouse movement lights up a violet-pink glow. |
| **Aurora Snowfield** | Four layers of aurora curtains, Milky Way mist, snowy mountains and a frozen lake reflection under gentle snowfall. |
| **Sakura Dusk** | Sunset, torii gate, golden water ripples and hanging cherry branches; petals swirl around the cursor. |
| **Cyber Neon** | Neon skyline on a rainy night, light trails of flying cars, and the whole city reflected on wet streets. |
| **Firefly Forest** | Moonlit conifer forest, slanted light shafts and swarms of fireflies attracted to the cursor. |
| **Planet Sunrise** | Orbital dawn: dark planet silhouette with a bright rim → golden diamond-ring sunrise → sunlit cream and orange cloud tops, with a ~32-second day cycle (auto-play, independent of mouse). |
| **Wolf Moon** | Deep blue night sky, full moon and scattered stars above blue mist and black cliffs; a wolf runs up the ridge, howls at the moon, and fades into the night — ~28-second loop (auto-play). |

**More wallpaper sources**

- **Local wallpaper**: mirrors the current Windows desktop wallpaper, updating within 2 seconds when the system changes.
- **Auto wallpaper**: rotates an online curated photo (Bing daily wallpaper) every 30 seconds; falls back to built-in wallpapers offline.
- **Image wallpaper**: any local PNG / JPG / BMP / GIF / TIFF, aspect-fill without stretching.
- **Video wallpaper**: local MP4 / MOV / WMV / AVI / MKV muted loop, aspect-fill; pauses freeze the frame.

**Wallpaper Picker (library)** — open from the tray menu「壁纸选择」, the top menu bar「壁纸」, or the tray menu. A centered frosted-glass panel with four tabs: **Live / Online / Local / Wallpaper LOGO**. Includes static covers, hover「▶ Preview」full-screen live preview, Bing daily online library with thumbnail caching and refresh, one-click local image/video selection, an Auto wallpaper toggle in the title bar, and a **Wallpaper LOGO** page for text and/or transparent PNG logos with nine-grid position and 50%–200% size. The picker never auto-hides; minimize it to a floating strip above the taskbar, or close with「×」/ Esc.

### 2. Two Desktop Modes, One-Click Switch

Switch the whole desktop setup from the tray menu — icon layout, taskbar behavior and default wallpaper all change together. Windows and macOS keep **fully separate desktop profiles** (icons, fences, search box and widgets), so changes on one desktop never affect the other.

**Windows Desktop · Icon Fences**

- **Category boxes**: ships with default fences (Favorites / Folders / Shortcuts / Programs / Images / Documents / Media / Others); new desktop files will not create fences automatically, and only files matching auto-sort rules move into existing target fences.
- **Accurate right-click**: right-click on an icon shows the Windows 11 native modern menu in place; right-click on empty fence space shows the fence menu (new fence / lock / collapse / rename / rules / tidy…); right-click on empty desktop shows the desktop menu.
- **Drag & arrange**: drag icons between fences or back to the desktop; fences can be moved, resized, collapsed, locked and renamed; each fence supports large-icon grid or compact list view.
- **Grid snapping**: custom desktop uses a compact 76×90 icon grid (fences and loose icons), while the true desktop mirrors the measured Explorer grid; old locked fences are auto-fitted once on upgrade and positions re-align when the work area changes.
- **Auto-arrange icons**: honors「View → Auto Arrange Icons」for both fenced and loose icons.
- **Desktop search box**: a macOS Spotlight-style floating capsule, bottom-center by default and draggable anywhere.
- **Auto-sort rules**: combine extension, filename keyword, minimum size and modified-days conditions to route new desktop files into a target fence, without touching files on disk. Manage rules from tray menu / desktop menu / fence menu, including priority up/down ordering.
- **Folder portals**: map any local folder to a live fence — additions, deletions and renames sync within 2 seconds; double-click subfolders to browse down, or go back / open in Explorer / unbind from the context menu. Source files stay untouched.
- **Interactions**: hover a collapsed fence to peek; hide/show all icons and fences; drag files onto app icons/windows to open, onto folder icons/windows to drop (same behavior as Windows desktop: move on same drive, copy across drives, Ctrl to copy, Shift to force move); drag on empty space only draws a selection box; fences snap to work-area edges with 8 px attraction while moving/resizing.
- **Peek**: `Ctrl+Alt+Space` temporarily raises wallpapers and fences above all windows to glance at or drag files; press again, Esc, or double-click a file to dismiss.
- **Frosted-glass cards**: real frosted glass (two-pass separable Gaussian blur sampled from the live wallpaper, with white tint gradient and fine bright border) plus soft shadow.

**macOS Desktop · Dock + Menu Bar**

- **Frameless icons**: 64 px large icons aligned to the right on a roomy 112×116 grid; drag onto the Dock to add.
- **Frosted-glass Dock**: continuous bell-curve magnification wave under the pointer; drag to reorder or drag out to remove; running apps shown on the right.
- **Built-in transfer entry**: the blue two-way arrow button next to Launchpad opens the phone QR file-transfer page.
- **Top menu bar**: Apple, Finder, File, Edit, View, Go, Window, Help and Wallpaper — all working native menus.
- **Notification sync**: original-color icons mirror live Windows notification-area icons at top-right (including icons stored in the hidden-icons ⌃ overflow); clicking invokes the app's own tray callback, so it behaves exactly like clicking the system tray icon — no white/fake-dead windows.
- **True taskbar hiding**: hides the taskbar (not auto-hide) while keeping a 24 px top work area so maximized windows keep their title bar; the Dock is raised clear of the bottom edge and stays clickable.

### 3. Desktop Widgets (Small / Medium / Large / Expanded)

Sixteen independent borderless desktop widgets, each with four size levels and a right-click menu. The widget panel shows **4 spacious cards per row**, and every card has a direct **Small / Medium / Large (S / M / L)** dropdown menu — no need to right-click the widget on the desktop; desktop widgets stay visible while the panel is open:

- **Weather**: city selectable in the right-click menu「切换城市」(auto-locate or presets / custom city); silent auto-refresh every 2 hours with no visual jumping.
- **Calendar**: month grid with Chinese lunar calendar, 24 solar terms and festivals / public holidays.
- **Converter**: calculator plus mortgage, income tax and unit conversion tools.
- **To-Do**: editable task list with completed-item cleanup.
- **Countdown**: multiple countdowns with color themes.
- **Quick Links (Web Navigator widget)**: small / medium / large cards; double-click to expand (or single-click the small card) to open the full navigator panel. The medium and large cards show 8 clickable site tiles (hover highlight + hand cursor) — Chinese sites in Chinese UI (Baidu / Taobao / JD / Bilibili / Zhihu / Weibo / Douyin / QQ Mail), English sites in English UI (Google / YouTube / Gmail / Wikipedia / Reddit / X / Amazon / Netflix).
- **Screenshot**: triggers region capture and shows the current hotkey.
- **AI Translate**: translate text with the built-in online engine.
- **System Status**: CPU usage with 40-point sparkline, memory usage and live GPU utilization, refreshed every second.
- **Anniversary**: annual or one-off anniversaries with live day countdown, add/edit/delete in the expanded view.
- **Festivals**: upcoming Chinese lunar / solar festivals and solar terms with countdown.
- **Stocks**: watchlist of A-share indices / stocks with live quotes (price and percent change, red up / green down), add/remove codes and refresh.
- **Exchange Rate**: live CNY reference rates for 8 currencies (auto-refreshes every 30 minutes, offline reference fallback).
- **Habits**: daily habit check-ins with streaks and add/remove in the expanded view.
- **Cyber Muyu**: tap the wooden fish to gain merit (+1 per tap, total persisted, optional sound).
- **Expenses**: monthly expense / income / balance tracking with categories, previous / next month browsing, and records grouped by month.
- **Pomodoro**: 25 / 5 / 15-minute focus / short break / long break timer with ring progress and daily completion count.

Expanded widget panels always stay on top of other widgets, the navigator and the wallpaper. Rounded corners use per-pixel anti-aliased alpha masking with no color fringe.

### 4. Desktop Pet

- **Skins**: Orange Cat and Whale Girl. Right-click menu: feed / pet / nap or wake, sync my activity (typing / mouse / video), always on top, size (small / medium / large), animation controls (pause, idle auto-show, speed, amplitude, hair sway, tail wag, auto blink, fin flap, sea bubbles, full-screen roam, mischief when idle), about and exit.
- The whale girl includes leg animation (idle sway, walking steps, dance / stomp / magic / head-pat linkage) and full-screen roaming.

### 5. Web Navigator Panel

A full-screen frosted-glass URL navigator with 10 categories × 8 curated sites, an embedded Edge WebView2 browser view, multi-engine search (engine selector at the left of the search box), custom shortcuts and categories, and right-click management (edit/new category, delete custom shortcut, pin to desktop, reset size, hide navigator).

- **Bilingual**: when UI language is English the panel recommends English common sites (Home / AI / Design / Video / Dev / Shop / Music / Games / Social / Tools) and English search engines (Google / Bing / DuckDuckGo / Yahoo / YouTube); custom shortcuts and categories are preserved across language switches.
- Closing an embedded web page returns to the navigator panel, which stays on the desktop.

### 6. Phone ⇄ PC File Transfer (QR Code)

Open from the top tray menu「文件互传」or the blue two-way arrow button in the macOS Dock. The default browser opens a PC page with a QR code and LAN address; scan it with a phone on the same Wi-Fi. Phone → PC and PC → phone transfers share one **Transfer** list with direction filters (`全部` / `手机 → 电脑` / `电脑 → 手机`), a single file picker, and one drop zone: phone uploads are saved directly to `Downloads\3A互传` on the PC, while files added on the PC can be downloaded on the phone. LAN-only direct connection, random 4-digit pairing code each launch, streaming transfer with progress for large files.

### 7. Launchpad & Local Search

- **Launchpad**: press `F10` to open a full-screen panel of popular apps; type to search all installed software (Chinese, English and pinyin aliases such as `weixin`, `wy`, `ps`); Enter launches the first result.
- **Local Search**: `Ctrl+Alt+F` searches the whole PC across Desktop, Documents, Downloads, Pictures, Music, Videos and Start Menu with instant filtering; category pills (All / Desktop / Documents / Apps / Pictures / Media / Archives / Folders / Others); context menu for open location and copy full path.

### 8. Screenshot & Screen Recorder

- **Region Screenshot (`Ctrl+Alt+A`)**: annotate with pen / rectangle / arrow / text and undo; on finish choose the save location (default `Pictures\Screenshots`, `Screenshot_date_time.png`), save as PNG and copy to clipboard (cancel copies to clipboard only). Remembers the last folder.
- **Screen Recorder**: open from tray menu「小组件 → 屏幕录像」. Full screen (`F6`), region (`F9`), pause / resume (`F7`), stop (`F8`); output folder button; microphone and system audio checkboxes (H.264 + AAC MP4). Default output `Videos\WallMotion录屏`.

### 9. Language (English / 简体中文)

Switch UI language from the tray menu **Language / 语言** submenu (with flag icons and a check mark on the active language). The setting is saved to `wallpaper.ini` (`lang=`). All menus — tray, wallpaper, desktop tidy, desktop pet, widgets, folder fences, desktop context menus, macOS menu bar menus — and the Web Navigator panel / Quick Links widget switch between Chinese and English. In English mode the navigator recommends English common sites and search engines.

---

## Global Hotkeys

| Key | Action |
| --- | --- |
| `F2` | Rename the selected desktop icon (inline edit in custom desktop mode; native in real-desktop mode) |
| `F10` | Open / close Launchpad |
| `F3` | Open local search |
| `F4` | Increase wallpaper density |
| `Space` | Pause / resume animation |
| `Ctrl+Alt+A` | Region screenshot with Save As on finish (falls back to `Alt+A` if occupied) |
| `Ctrl+Alt+F` | Local search |
| `Ctrl+Alt+Space` | Peek desktop fences (press again / Esc to dismiss) |
| `F9` | Exit |

## Usage Notes

- There is no main window: use the white fish icon in the top-right menu bar (macOS mode) or the tray icon at the bottom-right (Windows mode).
- **About 3A Wallpaper** in the tray / Apple menu checks for updates, downloads the new version and restarts to upgrade automatically.
- **Silent update check**: about 4 seconds after launch (then roughly every 6 hours, even when the desktop is covered by full-screen windows), a floating update card appears at the bottom-right when a new version exists; click it to download with progress and auto-restart into the new version; click「×」to skip that version (`[Update] SkipTag` in `wallpaper.ini`).
- Updates use multi-threaded chunked download with resume support.
- If right-click「New → Text Document」reports a file system error, the app automatically restores the missing `.txt\ShellNew` registry entry at launch (`HKCU\Software\Classes\.txt\ShellNew\NullFile`).

## Build from Source

Requires MSYS2 MinGW-w64 / UCRT64 g++ (C++17) on Windows:

```powershell
.\build.ps1
```

The release executable is written to `build\3A Wall Motion.exe`. Packaging scripts: `installer.iss` (Inno Setup), `package-portable.py`, `build-recorder.ps1`.

**Windows ARM64 build**: requires MSYS2 `ucrt64` (x64-host Clang, LLD and windres) plus the `clangarm64` sysroot. Run `.\build-arm64.ps1` to produce `build-arm64\3A Wall Motion.exe`; package with `installer-arm64.iss` and `python package-portable.py --arch arm64`.

## License

Released under **GNU Affero General Public License v3.0 (AGPL-3.0)**. See [LICENSE](./LICENSE) or https://www.gnu.org/licenses/agpl-3.0.html.

- You may use, modify and redistribute this software (including commercial use), but **derivative works must be open-sourced under AGPLv3** and retain copyright and license notices.
- Distributed executables must **include or offer the complete corresponding source code** (and build scripts).
- If you modify it and offer it as a **network service** (AGPLv3 Section 13), you must also provide the source to users.
- This software is provided **“AS IS”** without any express or implied warranty.

Third-party components keep their own licenses: `third_party/rust-desktop-icons` (MIT, reference archive) and `third_party/webview2` (Microsoft WebView2 SDK terms). The project as a whole remains AGPLv3.

---

## 中文说明（辅助）

**WallMotion（3A动态桌面）** 是一款轻量的 Windows 桌面增强工具，约 1.5 MB 单文件 exe。核心功能：

- **动态壁纸**：八款 GPU 实时渲染壁纸（捕鱼达人 / 星云磁场 / 极光雪原 / 樱色黄昏 / 赛博霓虹 / 萤火森林 / 星球日出 / 狼啸月），另支持本机壁纸、自动壁纸（必应美图每 30 秒切换）、图片壁纸、视频壁纸，以及带预览、在线壁纸库和壁纸 LOGO 的壁纸选择器。
- **两套桌面**：Windows 桌面（图标栅栏、自动归类规则、文件夹门户、桌面搜索框、毛玻璃卡片、自动排列、速览）与 macOS 桌面（Dock、顶部菜单栏、隐藏任务栏），托盘菜单一键切换。
- **桌面小组件**：天气、日历（农历 / 节气 / 假日）、换算器、待办、倒计时、网址导航、AI 翻译、系统状态、纪念日、节日、股票、汇率、习惯养成、赛博木鱼、记账、番茄时钟，均为小 / 中 / 大 / 展开四级视图；小组件面板 4 列横向卡片、尺寸使用下拉菜单，透明度 0% 为完全不透明、100% 为完全透明；展开面板始终位于最上层。
- **桌面宠物**：小橘猫、鲸鱼娘（含腿部动画、待机表演与动画调节菜单）。
- **网址导航面板**：10 个分类 × 8 个推荐站点、内嵌网页视图、多引擎搜索、自定义快捷方式，中英文界面自动切换推荐站点（中文常用站 ↔ 英文常用站）。
- **文件互传**：手机扫码局域网直连，双向传输文件。
- **Launchpad 与本地搜索**、**区域截图与屏幕录像**。
- **中英文切换**：托盘菜单「语言 / Language」（带国旗图标与选中勾），切换后全部菜单与导航内容同步切换，设置写入 `wallpaper.ini`。
- **全局热键**：`F2` 重命名、`F10` Launchpad、`F3` 本地搜索、`F4` 壁纸密度、`空格` 暂停动画、`Ctrl+Alt+A` 截图、`Ctrl+Alt+F` 本地搜索、`Ctrl+Alt+Space` 速览、`F9` 退出。

---

Website: https://autoaiai.com/wallmotion/ · GitHub: https://github.com/AutoAiAi/WallMotion