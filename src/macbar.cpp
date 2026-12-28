// macbar.cpp —— macOS 风格顶部菜单栏
#include "macbar.h"
#include "config.h"

#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <uiautomation.h>      // 点「真托盘图标」用（UI Automation）
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <mutex>
#include <algorithm>
#include <map>

#ifndef SEE_MASK_FLAG_NOERROR
#define SEE_MASK_FLAG_NOERROR 0x00004000   // 出错也不弹系统对话框（MinGW 头文件里没有）
#endif

namespace {

HWND      g_wnd  = nullptr;
HWND      g_menuHost = nullptr;     // 隐藏窗口：承载原生菜单，保证 TrackPopupMenu 能接收命令
HINSTANCE g_inst = nullptr;
macbar::Callback g_cb = nullptr;
bool      g_on   = false;
int       g_w    = 1920;
const int kBarH  = 24;

// —— 顶部工作区保留：最大化窗口不盖住菜单栏
RECT      g_origWorkArea = {};
bool      g_workSaved = false;      // AppBar 不可用时的兜底路径
bool      g_appbar    = false;      // 已注册为系统 AppBar
const UINT kAppBarMsg = WM_APP + 2; // shell 的 ABN_* 通知消息
void ReserveWorkArea();
void RestoreWorkArea();

HFONT g_font = nullptr;
HFONT g_fontBold = nullptr;

// 命中区域（x 起点 / 宽度）
struct Hit { int x, w, action; };
Hit g_hits[40] = {};
int g_hitCount = 0;
int g_hoverHit = -1;       // 当前高亮的命中项（macOS 悬停圆角高亮）
bool g_trayOn = true;      // 菜单栏右上角显示「通知区/运行中软件」图标（默认开）
// 是否连 Windows 任务栏一起藏掉（只在 macOS 桌面模式下有意义）。
// 默认跟以前一样：macOS 桌面把任务栏收起来、Windows 桌面一律不碰它。
// 想在 macOS 桌面下也保留任务栏，右键菜单勾「保留 Windows 任务栏」。
bool g_hideTaskbar = true;

std::wstring IniPath()
{
    return UserCfgFile(L"macbar.ini");
}

void LoadFlag()
{
    g_on = false;
    g_trayOn = true;                 // 默认显示通知区（运行中软件）图标
    g_hideTaskbar = true;            // 默认：macOS 桌面下收起任务栏
    FILE* f = _wfopen(IniPath().c_str(), L"rb");
    if (!f) return;
    char buf[8] = {};
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n == 0) return;
    g_on = (buf[0] == '1');
    int seen = 0;
    for (size_t i = 1; i < n; ++i) {
        if (buf[i] != '1' && buf[i] != '0') continue;
        if (seen == 0) g_trayOn = (buf[i] == '1');
        else if (seen == 1) g_hideTaskbar = (buf[i] == '1');
        ++seen;
    }
}

void SaveFlag()
{
    FILE* f = _wfopen(IniPath().c_str(), L"wb");
    if (!f) return;
    fprintf(f, "%c\n%c\n%c\n", g_on ? '1' : '0', g_trayOn ? '1' : '0', g_hideTaskbar ? '1' : '0');
    fclose(f);
}

HWND FindTaskbar()
{
    HWND found = nullptr;
    EnumWindows([](HWND h, LPARAM p) -> BOOL {
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (wcscmp(cls, L"Shell_TrayWnd") == 0) { *(HWND*)p = h; return FALSE; }
        return TRUE;
    }, (LPARAM)&found);
    return found;
}

// 任务栏彻底隐藏（不是「自动隐藏」）。
// 关键点：Windows 的自动隐藏是任务栏窗口自己接鼠标悬停来滑出的，窗口一旦被
// SW_HIDE，就收不到任何鼠标输入，屏幕底边怎么蹭都不会再冒出来。所以这里做两件事：
//   ① ABM_SETSTATE 设成 ABS_AUTOHIDE（万一被系统短暂显示，也会立刻滑回去）；
//   ② ShowWindow(SW_HIDE) 真正把窗口藏掉，并由看门狗定时器维持（explorer 重启、
//      按 Win 键 / Win+D 之后系统会把它重新显示出来，必须在 100 多毫秒内再藏回去）。
void LogLine(const char* msg);            // 定义在后面
static HWND BestWindowByExe(const std::wstring& exe);   // 定义在后面
static bool PlausibleAppWindow(HWND w);                  // 定义在后面
static bool g_taskbarHidden = false;      // 是否处于「完全不显示任务栏」模式
static HWND g_tbList[8] = {};             // 缓存的任务栏窗口（主 + 多显示器副栏）
static int  g_tbCount = 0;
static int  g_tbHideCount = 0;            // 诊断：看门狗一共藏回多少次
static DWORD g_tbHidByUs = 0;             // 上次由我们主动藏任务栏的时刻（诊断用）
static bool  g_tbLastVisible = true;      // 上一次采样到的任务栏可见状态（诊断用）

static bool IsTaskbarClass(const wchar_t* cls)
{
    return !wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd");
}

static void RefreshTaskbarCache()
{
    g_tbCount = 0;
    EnumWindows([](HWND h, LPARAM) -> BOOL {
        if (g_tbCount >= (int)(sizeof(g_tbList) / sizeof(g_tbList[0]))) return FALSE;
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (IsTaskbarClass(cls)) g_tbList[g_tbCount++] = h;
        return TRUE;
    }, 0);
}

// 看门狗每 120ms 跑一次：命中缓存只做几个 IsWindowVisible，几乎不耗 CPU；
// 窗口句柄失效（explorer 重启）时才重新枚举。
static void HideTaskbars()
{
    g_tbHidByUs = GetTickCount();
    bool stale = (g_tbCount == 0);
    for (int i = 0; i < g_tbCount && !stale; ++i) if (!IsWindow(g_tbList[i])) stale = true;
    if (stale) RefreshTaskbarCache();
    for (int i = 0; i < g_tbCount; ++i) {
        if (IsWindowVisible(g_tbList[i])) {
            ShowWindow(g_tbList[i], SW_HIDE);
            char b[96];
            sprintf(b, "taskbar re-hidden #%d hwnd=%p", ++g_tbHideCount, (void*)g_tbList[i]);
            LogLine(b);
        }
    }
}

// 我们为了藏任务栏给它开过「自动隐藏」（ABS_AUTOHIDE），这个开关会写进
// HKCU\...\Explorer\StuckRects3。不擦掉的话，explorer 重启或打开「任务栏设置」之后，
// 用户的 Windows 任务栏就一直是自动隐藏的——鼠标一离开就往下缩，看着就是「任务栏老跳动」。
static bool g_touchedAutoHide = false;
static bool g_origAutoHide = false;          // 启动前用户原本的任务栏自动隐藏状态（退出时还原）
static bool g_origAutoHideCaptured = false;

static bool ReadAutoHideFlagInRegistry()
{
    HKEY k = nullptr;
    bool on = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StuckRects3",
            0, KEY_READ, &k) == ERROR_SUCCESS) {
        DWORD type = 0, size = 0;
        if (RegQueryValueExW(k, L"Settings", nullptr, &type, nullptr, &size) == ERROR_SUCCESS &&
            type == REG_BINARY && size >= 12) {
            std::vector<BYTE> buf(size);
            if (RegQueryValueExW(k, L"Settings", nullptr, &type, buf.data(), &size) == ERROR_SUCCESS)
                on = (buf[8] & 0x01) != 0;
        }
        RegCloseKey(k);
    }
    return on;
}

static void SetAutoHideFlagInRegistry(bool on)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StuckRects3",
            0, KEY_READ | KEY_WRITE, &k) != ERROR_SUCCESS) return;
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(k, L"Settings", nullptr, &type, nullptr, &size) != ERROR_SUCCESS ||
        type != REG_BINARY || size < 12 || size > 4096) { RegCloseKey(k); return; }
    std::vector<BYTE> buf(size);
    if (RegQueryValueExW(k, L"Settings", nullptr, &type, buf.data(), &size) != ERROR_SUCCESS) {
        RegCloseKey(k);
        return;
    }
    const bool cur = (buf[8] & 0x01) != 0;
    if (cur != on) {
        buf[8] = on ? (BYTE)(buf[8] | 0x01) : (BYTE)(buf[8] & ~0x01);
        RegSetValueExW(k, L"Settings", 0, REG_BINARY, buf.data(), size);
    }
    RegCloseKey(k);
}

static void ClearAutoHideFlagInRegistry()
{
    SetAutoHideFlagInRegistry(false);
}

void ApplyTaskbar(bool hide)
{
    // 模式规则（硬约定）：
    //   · Windows 桌面：任务栏永远保留，绝不收起/隐藏它（仅把自动隐藏状态还原为正常显示）；
    //   · macOS 桌面：默认收起底部 Windows 任务栏（Dock 才是底部栏）。
    if (!g_on) {
        g_taskbarHidden = false;
        HWND tb = FindTaskbar();
        if (tb) {
            APPBARDATA abd = {};
            abd.cbSize = sizeof(abd);
            abd.hWnd   = tb;
            abd.lParam = ABS_ALWAYSONTOP;
            SHAppBarMessage(ABM_SETSTATE, &abd);
        }
        if (g_touchedAutoHide) { ClearAutoHideFlagInRegistry(); g_touchedAutoHide = false; }
        if (g_wnd) KillTimer(g_wnd, 4);
        if (tb && !IsWindowVisible(tb)) { ShowWindow(tb, SW_SHOW); ShowWindowAsync(tb, SW_SHOW); }
        return;
    }
    g_taskbarHidden = hide;

    HWND tray = FindTaskbar();
    if (tray) {
        // 始终还原为「始终显示」，绝不把任务栏设成 ABS_AUTOHIDE：
        // 自动隐藏会让鼠标靠近屏幕底部时任务栏自己弹出来，盖住 macOS Dock 并抢走点击。
        // 隐藏桌面任务栏只靠下面的 SW_HIDE + 看门狗维持。
        APPBARDATA abd = {};
        abd.cbSize = sizeof(abd);
        abd.hWnd   = tray;
        abd.lParam = ABS_ALWAYSONTOP;
        SHAppBarMessage(ABM_SETSTATE, &abd);
    }
    if (g_touchedAutoHide) { ClearAutoHideFlagInRegistry(); g_touchedAutoHide = false; }

    if (hide) {
        // macOS 桌面：Windows 任务栏只做彻底隐藏（不改自动隐藏状态），由 150ms 看门狗维持
        // （explorer 重启 / 按 Win 键 / Win+D 把它放出来后很快再收回去）。
        // Windows 桌面绝不会走到这里（上面已经提前返回）。
        RefreshTaskbarCache();
        g_tbHidByUs = GetTickCount();
        HideTaskbars();
        if (g_wnd) SetTimer(g_wnd, 4, 150, nullptr);
    } else {
        if (g_wnd) KillTimer(g_wnd, 4);
        // 不看旧缓存（可能已过期 / 多显示器副栏新出现），重新枚举一遍逐个显示
        RefreshTaskbarCache();
        for (int i = 0; i < g_tbCount; ++i) {
            if (!IsWindowVisible(g_tbList[i])) {
                ShowWindow(g_tbList[i], SW_SHOW);
                ShowWindowAsync(g_tbList[i], SW_SHOW);
            }
        }
        g_tbCount = 0;
        if (tray && !IsWindowVisible(tray)) { ShowWindow(tray, SW_SHOW); ShowWindowAsync(tray, SW_SHOW); }
    }
}

// ---------------------------------------------------------------- 工作区保留
// 菜单栏置顶在 y=0..24。必须让系统工作区顶部让出这 24px，否则任何最大化窗口的
// 标题栏（最小化/最大化/关闭按钮）都会被菜单栏盖住。
//
// 用 Windows 官方的 AppBar 机制（SHAppBarMessage），不用 SPI_SETWORKAREA：
//   · SPI_SETWORKAREA 只是改一次值，Explorer 在任务栏自动隐藏切换 / 重启 /
//     分辨率变化时会重算工作区把它覆盖掉——这就是反复失效的原因；
//   · AppBar 由 shell 自己维护，任务栏重算时会把我们的 24px 一并算进去，重启
//     explorer 后重新注册即可。
//
// 实测结论（务必记住，别再退回旧做法）：
//   · AppBar 生效后「新最大化」的窗口会从 y=24 开始，符合预期；
//   · 「在 AppBar 生效之前就已经最大化」的窗口不会自己重排，必须逐个
//     还原+最大化一次——只在开启菜单栏时做一次性修正，并按 HWND 去重；
//     绝不能放进每秒定时器，也不能每秒重设工作区（会导致窗口不停乱跳）。

static void AppBarReserve(HWND hwnd)
{
    if (!hwnd) return;
    MONITORINFO mi = { sizeof(MONITORINFO) };
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return;

    if (g_appbar) {
        APPBARDATA abd = { sizeof(APPBARDATA) };
        abd.hWnd  = hwnd;
        abd.uEdge = ABE_TOP;
        abd.rc    = mi.rcMonitor;
        abd.rc.bottom = abd.rc.top + kBarH;
        SHAppBarMessage(ABM_QUERYPOS, &abd);
        abd.rc.bottom = abd.rc.top + kBarH;      // 顶部 appbar 只锁定高度
        SHAppBarMessage(ABM_SETPOS, &abd);
        return;
    }
    // 兜底：极少数 shell 替代品不支持 AppBar 时直接改工作区（会被覆盖，聊胜于无）
    RECT wa = g_workSaved ? g_origWorkArea : mi.rcMonitor;
    wa.top += kBarH;
    if (wa.top >= wa.bottom) wa.top = wa.bottom - 1;
    SystemParametersInfoW(SPI_SETWORKAREA, 0, &wa, SPIF_SENDCHANGE);
}

static bool AppBarRegister(HWND hwnd)
{
    if (!hwnd) return false;
    if (g_appbar) return true;
    APPBARDATA abd = { sizeof(APPBARDATA) };
    abd.hWnd = hwnd;
    abd.uCallbackMessage = kAppBarMsg;
    g_appbar = SHAppBarMessage(ABM_NEW, &abd) != FALSE;
    if (g_appbar) AppBarReserve(hwnd);
    return g_appbar;
}

static void AppBarRelease(HWND hwnd)
{
    if (g_appbar) {
        APPBARDATA abd = { sizeof(APPBARDATA) };
        abd.hWnd = hwnd;
        SHAppBarMessage(ABM_REMOVE, &abd);       // shell 会把工作区还回去
        g_appbar = false;
        return;
    }
    if (g_workSaved) {
        SystemParametersInfoW(SPI_SETWORKAREA, 0, &g_origWorkArea, SPIF_SENDCHANGE);
        g_workSaved = false;
    }
}

// 记住原始工作区，供 AppBar 不可用时还原
static void RememberOriginalWorkArea()
{
    if (g_workSaved) return;
    RECT wa = {};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) return;
    g_origWorkArea = wa;
    g_workSaved = true;
}

// 已修正过的窗口，避免重复「还原+最大化」造成闪烁循环
HWND g_nudged[64] = {};
int  g_nudgedCount = 0;

static bool MarkNudged(HWND h)
{
    for (int i = 0; i < g_nudgedCount; ++i) if (g_nudged[i] == h) return true;
    if (g_nudgedCount < 64) { g_nudged[g_nudgedCount++] = h; return false; }
    memmove(g_nudged, g_nudged + 1, sizeof(HWND) * 63);
    g_nudged[63] = h;
    return false;
}

// 让「菜单栏出现之前就已最大化」的窗口贴到新工作区里。
// 只处理真正盖住菜单栏的最大化窗口，且每个窗口一生只做一次。
static void NudgeCoveringWindows()
{
    RECT wa = {};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) return;
    struct Ctx { int barBottom; } ctx{ wa.top };

    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        const int barBottom = ((Ctx*)lp)->barBottom;
        if (!IsWindowVisible(h) || IsZoomed(h) == FALSE) return TRUE;
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (wcscmp(cls, L"DynamicWallpaperMacBar") == 0 ||
            wcscmp(cls, L"DynamicWallpaperMenuHost") == 0) return TRUE;
        if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
        RECT r = {};
        if (!GetWindowRect(h, &r)) return TRUE;
        if (r.top >= barBottom) return TRUE;              // 已经让开了
        if (MarkNudged(h)) return TRUE;                   // 修过一次就不再动它
        SendNotifyMessageW(h, WM_SYSCOMMAND, SC_RESTORE, 0);
        SendNotifyMessageW(h, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
        return TRUE;
    }, (LPARAM)&ctx);
}

void ReserveWorkArea()
{
    RememberOriginalWorkArea();
    if (!g_wnd) return;
    AppBarRegister(g_wnd);
    // 等 shell 把工作区定下来（约 1 秒内），再修正「之前就已最大化」的老窗口。
    // 一次性定时器，不做轮询。
    SetTimer(g_wnd, 2, 900, nullptr);
}

// 一次性延迟修正（定时器 ID 2），执行后销毁该定时器。
static void DelayedWorkAreaFix(HWND hwnd, UINT_PTR id)
{
    if (id != 2) return;
    KillTimer(hwnd, 2);
    if (g_appbar) AppBarReserve(hwnd);
    NudgeCoveringWindows();
    if (g_taskbarHidden) {                       // explorer 重启后任务栏会自己冒出来，再藏一次
        ApplyTaskbar(true);
    }
}

void RestoreWorkArea()
{
    if (g_wnd) KillTimer(g_wnd, 2);
    AppBarRelease(g_wnd);
    g_nudgedCount = 0;
}

// ---------------------------------------------------------------- 原生菜单
// 顶部每一项都弹出真实的 Win32 菜单，命令落到真实操作（打开系统设置/文件管理器、
// 发送快捷键给前台窗口、退出本程序等），对齐 macOS 的「可操作菜单栏」。
    enum MenuKind {
    MK_NONE = 0,
    MK_APPLE, MK_APP, MK_FILE, MK_EDIT, MK_VIEW, MK_GO, MK_WINDOW, MK_HELP,
    MK_CTRLCENTER, MK_WIFI, MK_BATTERY, MK_TIME, MK_SPOTLIGHT, MK_WALLPAPER,
    MK_APPSTATUS,          // 本程序的状态图标（macOS：应用状态项在菜单栏右上角）
    MK_TRAY0 = 700,        // +i：通知区（运行中的软件）图标，最多 8 个
};
const UINT CMD_BASE = 2000;
enum {
    CMD_ABOUT = CMD_BASE + 1, CMD_SETTINGS, CMD_APPSTORE, CMD_FORCEQUIT,
    CMD_SLEEP, CMD_REBOOT, CMD_SHUTDOWN, CMD_QUITAPP,
    CMD_NEWFOLDER, CMD_OPEN_DESKTOP, CMD_DOCS, CMD_DOWNLOADS, CMD_PICTURES,
    CMD_MUSIC, CMD_MOVIES, CMD_NETWORK, CMD_COMPUTER,
    CMD_UNDO, CMD_REDO, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_SELECTALL, CMD_FIND,
    CMD_REFRESH, CMD_TIDY, CMD_RESCAN, CMD_SEARCH, CMD_HELP,
    CMD_MINIMIZE, CMD_WIFICFG, CMD_BTCFG, CMD_DND, CMD_SOUND, CMD_DISPLAY,
    CMD_POWERSAVE, CMD_DATETIME, CMD_LOCK
};

static void RunShell(const wchar_t* target)
{
    ShellExecuteW(nullptr, L"open", target, nullptr, nullptr, SW_SHOWNORMAL);
}

// 给当前前台窗口发一个快捷键（Ctrl+Key / Alt+Key），实现真实的编辑/窗口命令
static void SendKeyToFront(bool ctrl, bool alt, BYTE vk)
{
    HWND fg = GetForegroundWindow();
    if (!fg) return;
    SetForegroundWindow(fg);
    if (ctrl) keybd_event(VK_CONTROL, 0, 0, 0);
    if (alt)  keybd_event(VK_MENU, 0, 0, 0);
    keybd_event(vk, 0, 0, 0);
    keybd_event(vk, 0, KEYEVENTF_KEYUP, 0);
    if (alt)  keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
    if (ctrl) keybd_event(VK_CONTROL, 0, KEYEVENTF_KEYUP, 0);
}

static void NewFolderOnDesktop()
{
    wchar_t desk[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, desk))) return;
    std::wstring dir = std::wstring(desk) + L"\\新建文件夹";
    std::wstring candidate = dir;
    for (int i = 2; GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES; ++i) {
        candidate = dir + L" (" + std::to_wstring(i) + L")";
    }
    CreateDirectoryW(candidate.c_str(), nullptr);
    ShellExecuteW(nullptr, L"open", candidate.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static void PostBarAction(int action)
{
    if (g_wnd) PostMessageW(g_wnd, WM_APP + 21, (WPARAM)action, 0);
}

static void HandleMenuCmd(UINT cmd)
{
    switch (cmd) {
    case CMD_ABOUT: {
        // 打开「关于」小窗（软件更新 / 官网 / 交流群），在进程主界面线程弹
        PostBarAction(macbar::ACTION_ABOUT);
        break;
    }
    case CMD_SETTINGS:      RunShell(L"ms-settings:"); break;
    case CMD_APPSTORE:      RunShell(L"ms-windows-store:"); break;
    case CMD_FORCEQUIT:     RunShell(L"taskmgr.exe"); break;
    case CMD_SLEEP:         RunShell(L"rundll32.exe powrprof.dll,SetSuspendState 0,1,0"); break;
    case CMD_REBOOT:        ExitWindowsEx(EWX_REBOOT | EWX_FORCEIFHUNG, 0); break;
    case CMD_SHUTDOWN:      ExitWindowsEx(EWX_SHUTDOWN | EWX_FORCEIFHUNG, 0); break;
    case CMD_QUITAPP:       PostBarAction(macbar::ACTION_QUIT); break;
    case CMD_NEWFOLDER:     NewFolderOnDesktop(); break;
    case CMD_OPEN_DESKTOP:  RunShell(L"shell:Desktop"); break;
    case CMD_DOCS:          RunShell(L"shell:Personal"); break;
    case CMD_DOWNLOADS:     RunShell(L"shell:Downloads"); break;
    case CMD_PICTURES:      RunShell(L"shell:My Pictures"); break;
    case CMD_MUSIC:         RunShell(L"shell:My Music"); break;
    case CMD_MOVIES:        RunShell(L"shell:My Video"); break;
    case CMD_NETWORK:       RunShell(L"shell:NetworkPlacesFolder"); break;
    case CMD_COMPUTER:      RunShell(L"shell:MyComputerFolder"); break;
    case CMD_UNDO:          SendKeyToFront(true, false, 'Z'); break;
    case CMD_REDO:          SendKeyToFront(true, false, 'Y'); break;
    case CMD_CUT:           SendKeyToFront(true, false, 'X'); break;
    case CMD_COPY:          SendKeyToFront(true, false, 'C'); break;
    case CMD_PASTE:         SendKeyToFront(true, false, 'V'); break;
    case CMD_SELECTALL:     SendKeyToFront(true, false, 'A'); break;
    case CMD_FIND:          PostBarAction(macbar::ACTION_SEARCH); break;
    case CMD_REFRESH:       PostBarAction(macbar::ACTION_RESCAN); break;
    case CMD_TIDY:          PostBarAction(macbar::ACTION_TIDY); break;
    case CMD_RESCAN:        PostBarAction(macbar::ACTION_RESCAN); break;
    case CMD_SEARCH:        PostBarAction(macbar::ACTION_SEARCH); break;
    case CMD_HELP:          PostBarAction(macbar::ACTION_HELP); break;
    case CMD_MINIMIZE: { HWND fg = GetForegroundWindow(); if (fg) ShowWindow(fg, SW_MINIMIZE); break; }
    case CMD_WIFICFG:       RunShell(L"ms-settings:network-wifi"); break;
    case CMD_BTCFG:         RunShell(L"ms-settings:bluetooth"); break;
    case CMD_DND:           RunShell(L"ms-settings:notifications"); break;
    case CMD_SOUND:         RunShell(L"ms-settings:sound"); break;
    case CMD_DISPLAY:       RunShell(L"ms-settings:display"); break;
    case CMD_POWERSAVE:     RunShell(L"ms-settings:batterysaver"); break;
    case CMD_DATETIME:      RunShell(L"timedate.cpl"); break;
    case CMD_LOCK:          LockWorkStation(); break;
    }
}

static void AddItem(HMENU m, const wchar_t* text, UINT id, bool enabled = true)
{
    AppendMenuW(m, MF_STRING | (enabled ? 0 : MF_DISABLED), id, text);
}

static HMENU BuildBarMenu(int kind)
{
    HMENU m = CreatePopupMenu();
    switch (kind) {
    case MK_APPLE:
        AddItem(m, Tr(L"关于本机", L"About This PC"), CMD_ABOUT);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"系统设置…", L"System Settings…"), CMD_SETTINGS);
        AddItem(m, L"App Store…", CMD_APPSTORE);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"强制退出…", L"Force Quit…"), CMD_FORCEQUIT);
        AddItem(m, Tr(L"锁屏", L"Lock Screen"), CMD_LOCK);
        AddItem(m, Tr(L"睡眠", L"Sleep"), CMD_SLEEP);
        AddItem(m, Tr(L"重新启动…", L"Restart…"), CMD_REBOOT);
        AddItem(m, Tr(L"关机…", L"Shut Down…"), CMD_SHUTDOWN);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"退出 3A动态桌面", L"Quit 3A Wallpaper"), CMD_QUITAPP);
        break;
    case MK_APP:
        AddItem(m, Tr(L"关于 Finder", L"About Finder"), CMD_ABOUT);
        AddItem(m, Tr(L"设置…", L"Settings…"), CMD_SETTINGS);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"清空废纸篓…", L"Empty Trash…"), CMD_FORCEQUIT);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"隐藏 Finder", L"Hide Finder"), CMD_MINIMIZE);
        AddItem(m, Tr(L"退出 Finder", L"Quit Finder"), CMD_QUITAPP);
        break;
    case MK_FILE:
        AddItem(m, Tr(L"新建窗口", L"New Window"), CMD_OPEN_DESKTOP);
        AddItem(m, Tr(L"新建文件夹", L"New Folder"), CMD_NEWFOLDER);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"打开…", L"Open…"), CMD_COMPUTER);
        AddItem(m, Tr(L"关闭窗口", L"Close Window"), CMD_MINIMIZE);
        break;
    case MK_EDIT:
        AddItem(m, Tr(L"撤销", L"Undo"), CMD_UNDO); AddItem(m, Tr(L"重做", L"Redo"), CMD_REDO);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"剪切", L"Cut"), CMD_CUT); AddItem(m, Tr(L"复制", L"Copy"), CMD_COPY);
        AddItem(m, Tr(L"粘贴", L"Paste"), CMD_PASTE); AddItem(m, Tr(L"全选", L"Select All"), CMD_SELECTALL);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"查找…", L"Find…"), CMD_FIND);
        break;
    case MK_VIEW:
        AddItem(m, Tr(L"重新扫描图标", L"Rescan Icons"), CMD_REFRESH);
        AddItem(m, Tr(L"整理桌面", L"Tidy Desktop"), CMD_TIDY);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"刷新", L"Refresh"), CMD_REFRESH);
        break;
    case MK_GO:
        AddItem(m, Tr(L"个人", L"Home"), CMD_OPEN_DESKTOP);
        AddItem(m, Tr(L"桌面", L"Desktop"), CMD_OPEN_DESKTOP);
        AddItem(m, Tr(L"文档", L"Documents"), CMD_DOCS);
        AddItem(m, Tr(L"下载", L"Downloads"), CMD_DOWNLOADS);
        AddItem(m, Tr(L"图片", L"Pictures"), CMD_PICTURES);
        AddItem(m, Tr(L"音乐", L"Music"), CMD_MUSIC);
        AddItem(m, Tr(L"影片", L"Movies"), CMD_MOVIES);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"网络", L"Network"), CMD_NETWORK);
        AddItem(m, Tr(L"此电脑", L"This PC"), CMD_COMPUTER);
        break;
    case MK_WINDOW:
        AddItem(m, Tr(L"最小化", L"Minimize"), CMD_MINIMIZE);
        AddItem(m, Tr(L"前置全部窗口", L"Bring All to Front"), CMD_OPEN_DESKTOP);
        break;
    case MK_HELP:
        AddItem(m, Tr(L"3A动态桌面帮助", L"3A Wallpaper Help"), CMD_HELP);
        break;
    case MK_WALLPAPER:
        DestroyMenu(m);
        PostBarAction(macbar::ACTION_WALLPAPER);
        return nullptr;
    case MK_CTRLCENTER:
        AddItem(m, L"Wi-Fi", CMD_WIFICFG);
        AddItem(m, Tr(L"蓝牙", L"Bluetooth"), CMD_BTCFG);
        AddItem(m, Tr(L"勿扰模式", L"Do Not Disturb"), CMD_DND);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"声音", L"Sound"), CMD_SOUND);
        AddItem(m, Tr(L"显示器", L"Displays"), CMD_DISPLAY);
        AddItem(m, Tr(L"节能", L"Energy Saver"), CMD_POWERSAVE);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AddItem(m, Tr(L"系统设置…", L"System Settings…"), CMD_SETTINGS);
        AddItem(m, Tr(L"锁屏", L"Lock Screen"), CMD_LOCK);
        break;
    case MK_WIFI:
        AddItem(m, Tr(L"Wi-Fi 设置…", L"Wi-Fi Settings…"), CMD_WIFICFG);
        AddItem(m, Tr(L"网络设置…", L"Network Settings…"), CMD_SETTINGS);
        break;
    case MK_BATTERY:
        AddItem(m, Tr(L"节能模式", L"Energy Saver"), CMD_POWERSAVE);
        AddItem(m, Tr(L"电源设置…", L"Power Settings…"), CMD_SETTINGS);
        break;
    case MK_TIME:
        AddItem(m, Tr(L"打开日期与时间设置", L"Open Date & Time Settings"), CMD_DATETIME);
        break;
    case MK_SPOTLIGHT:
        AddItem(m, Tr(L"本地搜索…", L"Local Search…"), CMD_SEARCH);
        break;
    default:
        DestroyMenu(m);
        return nullptr;
    }
    return m;
}

// ---- 菜单在独立线程弹出：TrackPopupMenu 是模态的；以前在主线程（BarProc）直接弹菜单，
// 菜单开着期间整个壁纸渲染循环停转，点菜单栏/任务就像「软件假死」。选中命令再 PostMessage 回主线程。
struct BarMenuHostState { bool prevDown; DWORD startTick; };
struct BarMenuHitCtx { DWORD pid; POINT pt; bool inside; };

static BOOL CALLBACK BarMenuHitProc(HWND w, LPARAM lp)
{
    BarMenuHitCtx* c = (BarMenuHitCtx*)lp;
    wchar_t cls[32] = {};
    GetClassNameW(w, cls, 32);
    if (wcscmp(cls, L"#32768") != 0) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid != c->pid) return TRUE;
    RECT r;
    if (IsWindowVisible(w) && GetWindowRect(w, &r) && PtInRect(&r, c->pt)) {
        c->inside = true;
        return FALSE;
    }
    return TRUE;
}

static LRESULT CALLBACK BarMenuHostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_TIMER) {
        BarMenuHostState* st = (BarMenuHostState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (st) {
            const bool down = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) ||
                              ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
            if (down && !st->prevDown && GetTickCount() - st->startTick > 300) {
                POINT cur = {};
                GetCursorPos(&cur);
                BarMenuHitCtx c = { GetCurrentProcessId(), cur, false };
                EnumWindows(BarMenuHitProc, (LPARAM)&c);
                if (!c.inside) EndMenu();     // 菜单没拿到前台 / 点别处收不到消息：兜底收起
            }
            st->prevDown = down;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND CreatePopupHost()
{
    static volatile LONG reg = 0;
    if (InterlockedCompareExchange(&reg, 1, 0) == 0) {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = BarMenuHostProc;
        wc.hInstance     = g_inst;
        wc.lpszClassName = L"WallMotionBarMenuHost";
        RegisterClassExW(&wc);
    }
    return CreateWindowExW(WS_EX_TOOLWINDOW, L"WallMotionBarMenuHost", L"", WS_POPUP,
                           0, 0, 1, 1, nullptr, nullptr, g_inst, nullptr);
}

volatile LONG g_barMenuBusy = 0;

static DWORD WINAPI BarMenuThread(LPVOID param)
{
    const int kind = (int)(INT_PTR)param;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    HMENU m = BuildBarMenu(kind);
    if (m) {
        HWND host = CreatePopupHost();
        UINT cmd = 0;
        if (host) {
            POINT pt = {};
            GetCursorPos(&pt);
            HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi = { sizeof(mi) };
            RECT wa = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
            if (GetMonitorInfoW(mon, &mi)) wa = mi.rcWork;
            const int mw = 300, mh = 460;
            if (pt.x + mw > wa.right) pt.x = wa.right - mw;
            if (pt.x < wa.left) pt.x = wa.left;
            if (pt.y + mh > wa.bottom) pt.y = wa.bottom - mh;
            if (pt.y < wa.top) pt.y = wa.top;

            BarMenuHostState st = { false, GetTickCount() };
            SetWindowLongPtrW(host, GWLP_USERDATA, (LONG_PTR)&st);
            SetForegroundWindow(host);
            SetTimer(host, 1, 40, nullptr);
            cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                   pt.x, pt.y, host, nullptr);
            KillTimer(host, 1);
            PostMessageW(host, WM_NULL, 0, 0);
            DestroyWindow(host);
        }
        DestroyMenu(m);
        if (cmd) HandleMenuCmd(cmd);
    }
    CoUninitialize();
    InterlockedExchange(&g_barMenuBusy, 0);
    return 0;
}

static void ShowMenu(HWND hwnd, int kind)
{
    (void)hwnd;
    if (InterlockedCompareExchange(&g_barMenuBusy, 1, 0) != 0) return;
    HANDLE th = CreateThread(nullptr, 0, BarMenuThread, (LPVOID)(INT_PTR)kind, 0, nullptr);
    if (th) { CloseHandle(th); return; }
    InterlockedExchange(&g_barMenuBusy, 0);
}

void EnsureFonts()
{
    if (g_font) return;
    LOGFONTW lf = {};
    lf.lfHeight  = -13;
    lf.lfWeight  = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = ANTIALIASED_QUALITY;      // 灰度抗锯齿：分层窗口逐像素 alpha 下不会出彩边
    // 中文菜单：用微软雅黑（macOS 苹方在 Windows 上的最接近替代）
    lstrcpynW(lf.lfFaceName, L"Microsoft YaHei UI", LF_FACESIZE);
    g_font = CreateFontIndirectW(&lf);
    lf.lfWeight = FW_BOLD;
    g_fontBold = CreateFontIndirectW(&lf);
}

// ---------------------------------------------------------------- 通知区软件图标同步
// Windows 11 的通知区是 XAML 实现的（没有 ToolbarWindow32），拿不到「别的程序」的托盘位图；
// 这里改为枚举「正在运行、有可见窗口」的软件，取它的程序图标画到菜单栏右上角——
// 这就是 Windows 上「托盘里有哪些软件在跑」最接近、也最稳定的等价实现。
// Windows 自己那几个系统项（蓝牙/打印机/输入法）没有对外接口，不在此列。

const int kTrayIconSize = 18;      // 图标边长（菜单栏高 24）
const int kTrayStride   = 23;      // 相邻图标间距
const int kTrayMax      = 8;

struct TrayItem {
    std::wstring key;              // exe 小写路径；空 = 这个槽位空闲
    HWND hwnd = nullptr;
    std::wstring exe;
    std::vector<unsigned> px;      // 预乘 ARGB：A<<24 | R<<16 | G<<8 | B
    bool present = false;          // 这一轮扫描还能找到（短暂找不到时保留槽位、暂不画）
    DWORD missingSince = 0;
};

// 图标自动排列（不留空隙）：只把「当前正在运行」的程序紧凑地从右往左排（靠小鱼的那格在最右），
// 某个程序退出后后面的图标立即补位，新程序排到队尾——不再保留已退出程序的固定空槽。
// 上一轮 / 上次启动记住的顺序（tray_order.txt）只用来决定同一批运行中程序的相对先后，不占空位。
TrayItem g_traySlots[kTrayMax];      // 始终紧凑：0..n-1 全是当前运行中的程序，其余为空
std::wstring g_trayDebug;
DWORD g_trayScan = 0;
RECT  g_trayRects[kTrayMax] = {};
int   g_trayCount = 0;             // 当前实际画出来的图标数（诊断用）
// 绘制那一刻每个位置对应哪个程序（点击时按它解析，避免 3 秒扫描换序后点到隔壁）
std::wstring g_trayHitKey[kTrayMax];
HWND  g_trayHitHwnd[kTrayMax] = {};

// 相对顺序跨启动记住：同一批运行中的程序按上次的顺序排（不保留空位）。
std::vector<std::wstring> g_trayOrderSaved;
bool g_trayOrderLoaded = false;

std::wstring TrayOrderPath()
{
    return UserCfgFile(L"tray_order.txt");
}

void LoadTrayOrder()
{
    if (g_trayOrderLoaded) return;
    g_trayOrderLoaded = true;
    FILE* f = _wfopen(TrayOrderPath().c_str(), L"rb");
    if (!f) return;
    char line[4096] = {};
    const char* got = fgets(line, sizeof(line), f);
    fclose(f);
    if (!got) return;
    std::string s(line);
    size_t p = 0;
    while (p < s.size()) {
        size_t q = s.find('|', p);
        if (q == std::string::npos) q = s.size();
        std::string item = s.substr(p, q - p);
        while (!item.empty() && (item.back() == '\n' || item.back() == '\r' || item.back() == ' ')) item.pop_back();
        if (!item.empty()) g_trayOrderSaved.push_back(std::wstring(item.begin(), item.end()));
        p = q + 1;
    }
}

void SaveTrayOrder()
{
    std::wstring all;
    for (int i = 0; i < kTrayMax; ++i) {
        if (g_traySlots[i].key.empty()) continue;
        if (!all.empty()) all += L"|";
        all += g_traySlots[i].key;
    }
    const int need = WideCharToMultiByte(CP_UTF8, 0, all.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (need <= 1) return;
    std::string u((size_t)need - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, all.c_str(), -1, &u[0], need, nullptr, nullptr);
    FILE* f = _wfopen(TrayOrderPath().c_str(), L"wb");
    if (!f) return;
    fwrite(u.c_str(), 1, u.size(), f);
    fclose(f);
}

struct CachedIcon { std::wstring key; std::vector<unsigned> px; };
std::vector<CachedIcon> g_iconCache;

// 把 HICON 转成「预乘 ARGB」。GDI 的 DrawIconEx 不写目标 alpha，
// 所以同一个图标在黑底、白底各画一次，用两帧的差值反推 alpha。
void IconToARGB(HICON ic, int S, std::vector<unsigned>& out)
{
    out.clear();
    if (!ic || S <= 0) return;

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = S;
    bmi.bmiHeader.biHeight      = -S;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screen = GetDC(nullptr);
    void* b1 = nullptr;
    void* b2 = nullptr;
    HBITMAP d1 = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &b1, nullptr, 0);
    HBITMAP d2 = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &b2, nullptr, 0);
    if (!d1 || !d2) {
        if (d1) DeleteObject(d1);
        if (d2) DeleteObject(d2);
        ReleaseDC(nullptr, screen);
        return;
    }

    HDC c1 = CreateCompatibleDC(screen);
    HDC c2 = CreateCompatibleDC(screen);
    HGDIOBJ o1 = SelectObject(c1, d1);
    HGDIOBJ o2 = SelectObject(c2, d2);

    RECT r = { 0, 0, S, S };
    HBRUSH kb = CreateSolidBrush(RGB(0, 0, 0));
    HBRUSH wb = CreateSolidBrush(RGB(255, 255, 255));
    FillRect(c1, &r, kb);
    FillRect(c2, &r, wb);
    DeleteObject(kb);
    DeleteObject(wb);

    SetStretchBltMode(c1, HALFTONE);
    SetStretchBltMode(c2, HALFTONE);
    DrawIconEx(c1, 0, 0, ic, S, S, 0, nullptr, DI_NORMAL);
    DrawIconEx(c2, 0, 0, ic, S, S, 0, nullptr, DI_NORMAL);

    const BYTE* p1 = (const BYTE*)b1;
    const BYTE* p2 = (const BYTE*)b2;
    out.resize((size_t)S * (size_t)S);
    for (int i = 0; i < S * S; ++i) {
        const int bb = p1[i * 4 + 0], gg = p1[i * 4 + 1], rr = p1[i * 4 + 2];
        const int wB = p2[i * 4 + 0], wG = p2[i * 4 + 1], wR = p2[i * 4 + 2];
        int a = 255 - ((wB - bb) + (wG - gg) + (wR - rr)) / 3;   // 白底与黑底之差 = 透出的底色
        if (a < 0) a = 0;
        if (a > 255) a = 255;
        out[(size_t)i] = ((unsigned)a << 24) | ((unsigned)rr << 16) |
                         ((unsigned)gg << 8) | (unsigned)bb;
    }

    SelectObject(c1, o1);
    SelectObject(c2, o2);
    DeleteDC(c1);
    DeleteDC(c2);
    DeleteObject(d1);
    DeleteObject(d2);
    ReleaseDC(nullptr, screen);
}

void LogLine(const char* msg)
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    for (int i = (int)wcslen(path) - 1; i > 0; --i) if (path[i] == L'\\') { path[i + 1] = 0; break; }
    wcscat_s(path, L"wallpaper_log.txt");
    FILE* f = _wfopen(path, L"ab");
    if (!f) return;
    static const DWORD t0 = GetTickCount();
    fprintf(f, "[tray %7.3f s] %s\n", (GetTickCount() - t0) / 1000.0, msg);
    fclose(f);
}

// 系统「宿主」进程：它们本来就只是替别的程序托管窗口/输入，
// 单独 ShellExecute 这些 exe 会弹错误框（输入体验、ApplicationFrameHost…），
// 所以菜单栏的通知区里不要出现，点击时也不会去启动它们。
static bool IsSystemHostExe(const std::wstring& exe)
{
    static const wchar_t* kHosts[] = {
        L"textinputhost.exe", L"applicationframehost.exe", L"shellexperiencehost.exe",
        L"startmenuexperiencehost.exe", L"searchhost.exe", L"searchapp.exe",
        L"runtimebroker.exe", L"dllhost.exe", L"svchost.exe", L"conhost.exe",
        L"wwahost.exe", L"backgroundtaskhost.exe", L"widgetservice.exe",
        L"lockapp.exe", L"sihost.exe", L"ctfmon.exe", L"smartscreen.exe",
        L"securityhealthsystray.exe", L"gamebar.exe", L"gamingservices.exe",
        L"useroobebroker.exe", L"musnotification.exe", L"systemsettingsbroker.exe",
        // 桌面外壳本身（蓝牙通知等一堆隐藏消息窗口挂在 explorer.exe 下），
        // 不能当成「运行中的软件」显示，更不能点一下就 ShellExecute 打开「此电脑」。
        L"explorer.exe", L"imeservice.exe", L"imewatchdog.exe",
    };
    std::wstring name = exe;
    // 注意必须是字符串字面量：L'\\/' 是多字符宽字符，GCC/MSVC 会编成一个奇怪的
    // wchar_t，find_last_of 永远找不到斜杠，导致整段路径拿去和 "explorer.exe" 比较，
    // 系统宿主进程（explorer / 输入体验）就漏进了菜单栏图标列表。
    const size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) name = name.substr(slash + 1);
    for (wchar_t& c : name) c = (wchar_t)towlower(c);
    for (const wchar_t* h : kHosts) if (name == h) return true;
    return false;
}

// 托盘助手类 exe：acrotray / HipsTray / *helper / *agent / *service …
// 这些进程只能由它自己的主程序带起来，单独 ShellExecute 会弹错误框。
// 处理办法：找同目录里同前缀的主程序（acrotray → Acrobat，HipsTray → HipsMain），
// 找不到就干脆不启动（点背景助手本来也没有界面可开）。
static bool IsHelperName(const std::wstring& base)
{
    static const wchar_t* kW[] = { L"tray", L"helper", L"agent", L"daemon", L"service",
                                   L"notify", L"update", L"store", L"watchdog", L"broker" };
    std::wstring b = base;
    for (wchar_t& c : b) c = (wchar_t)towlower(c);
    for (const wchar_t* w : kW) if (b.find(w) != std::wstring::npos) return true;
    return false;
}

static std::wstring BaseNameNoExtLow(const std::wstring& exe)
{
    const size_t slash = exe.find_last_of(L"\\/");
    std::wstring b = (slash == std::wstring::npos) ? exe : exe.substr(slash + 1);
    const size_t dot = b.find_last_of(L'.');
    if (dot != std::wstring::npos) b = b.substr(0, dot);
    for (wchar_t& c : b) c = (wchar_t)towlower(c);
    return b;
}

// 这个 exe 本身是「托盘助手」类（vmware-tray / HipsTray / acrotray…）而不是真正的软件界面。
// 它们通常会挂一个隐藏的内部窗口（如 vmware-tray 的 “vmware-tray Main UI Window”），
// 那个窗口只是内部实现，ShowWindow 出来是一个空白、无法操作的白窗，不能当成主窗口去激活。
static bool IsTrayHelperExe(const std::wstring& exe)
{
    if (exe.empty()) return false;
    return IsHelperName(BaseNameNoExtLow(exe));
}

static std::wstring FindSiblingMainExeRaw(const std::wstring& exe)
{
    const size_t slash = exe.find_last_of(L'\\');
    if (slash == std::wstring::npos) return std::wstring();
    const std::wstring dir = exe.substr(0, slash + 1);
    std::wstring base = exe.substr(slash + 1);
    const size_t dot = base.find_last_of(L'.');
    if (dot != std::wstring::npos) base = base.substr(0, dot);
    std::wstring low = base;
    for (wchar_t& c : low) c = (wchar_t)towlower(c);

    static const wchar_t* kMark[] = { L"tray", L"helper", L"agent", L"daemon", L"service",
                                      L"notify", L"update", L"store", L"watchdog", L"broker" };
    size_t cut = std::wstring::npos;
    for (const wchar_t* m : kMark) {
        const size_t p = low.find(m);
        if (p != std::wstring::npos && p < cut) cut = p;
    }
    if (cut == std::wstring::npos || cut == 0) return std::wstring();
    const std::wstring prefix = low.substr(0, cut);          // "acro" / "hips" / "sayall"

    // 最直接的主程序：把助手的后缀去掉再试一次（vmware-tray → vmware.exe）。
    // 找不到再按前缀去同目录里挑（acrotray → Acrobat.exe，HipsTray → HipsMain.exe）。
    {
        std::wstring p = prefix;
        while (!p.empty() && (p.back() == L'-' || p.back() == L'_' || p.back() == L'.' || p.back() == L' '))
            p.pop_back();
        if (!p.empty()) {
            const std::wstring cand = dir + p + L".exe";
            if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) return cand;
        }
    }

    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"*.exe").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return std::wstring();
    std::wstring best;
    size_t bestLen = (size_t)-1;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring nm = fd.cFileName;
        std::wstring ln = nm;
        for (wchar_t& c : ln) c = (wchar_t)towlower(c);
        if (ln.find(L".exe") != ln.size() - 4) continue;
        if (ln.compare(0, prefix.size(), prefix) != 0) continue;
        if (IsHelperName(ln.substr(0, ln.size() - 4))) continue;
        // 同目录里的次要程序（日志/信息/分发/卸载/报表/皮肤…）也排除，只留真正的主程序
        static const wchar_t* kMinor[] = { L"log", L"info", L"dist", L"_sl", L"rd32",
                                           L"extract", L"setup", L"install", L"uninst",
                                           L"crash", L"report", L"skin", L"tool", L"icon",
                                           L"readme", L"support", L"activate" };
        bool minor = false;
        for (const wchar_t* m : kMinor) if (ln.find(m) != std::wstring::npos) { minor = true; break; }
        if (minor) continue;
        if (ln.size() < bestLen) { bestLen = ln.size(); best = nm; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (best.empty()) return std::wstring();
    return dir + best;
}

// 结果缓存：3 秒扫描每次都会对 tray 助手查同目录主程序，缓存后只做一次目录遍历。
static std::wstring FindSiblingMainExe(const std::wstring& exe)
{
    static std::vector<std::pair<std::wstring, std::wstring>> cache;
    for (const auto& kv : cache) if (kv.first == exe) return kv.second;
    const std::wstring r = FindSiblingMainExeRaw(exe);
    if (cache.size() >= 64) cache.erase(cache.begin());
    cache.push_back({ exe, r });
    return r;
}

// 通知区去重用的「规范 exe」：托盘助手（HipsTray / vmware-tray）与它的主程序
// （HipsMain / vmware）是同一个软件，只占一个图标槽位，避免点开主程序后通知区多出一个重复图标。
static std::wstring CanonicalTrayKey(const std::wstring& exe)
{
    std::wstring key = exe;
    if (IsTrayHelperExe(exe)) {
        const std::wstring main = FindSiblingMainExe(exe);
        if (!main.empty()) key = main;
    }
    for (wchar_t& c : key) c = (wchar_t)towlower(c);
    return key;
}

// 系统/输入法之类没有实际界面的窗口，混进「软件」里只会让人点出一堆错
static bool IsSystemUiTitle(const wchar_t* title)
{
    static const wchar_t* kBad[] = {
        L"Microsoft Text Input Application", L"Windows 输入体验", L"Windows Input Experience",
        L"MSCTFIME UI", L"Default IME", L"\u9ed8\u8ba4 IME", L"Program Manager",
        L"GDI+ Window", L"CicMarshalWnd", L"Hidden Window", L"PopupHost",
        L"Windows Shell Experience Host", L"Windows Push Notifications Platform",
    };
    if (!title || !title[0]) return false;
    for (const wchar_t* b : kBad) if (!wcscmp(title, b)) return true;
    return false;
}

std::wstring ExeOfWindow(HWND h)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid) return std::wstring();
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return std::wstring();
    wchar_t buf[MAX_PATH] = {};
    DWORD len = MAX_PATH;
    std::wstring out;
    if (QueryFullProcessImageNameW(p, 0, buf, &len)) out = buf;
    CloseHandle(p);
    return out;
}

bool GetTrayIcon(const std::wstring& key, const std::wstring& exe, std::vector<unsigned>& out)
{
    for (const auto& c : g_iconCache) {
        if (c.key == key) { out = c.px; return !out.empty(); }
    }
    std::vector<unsigned> px;
    SHFILEINFOW sfi = {};
    if (SHGetFileInfoW(exe.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON) && sfi.hIcon) {
        IconToARGB(sfi.hIcon, kTrayIconSize, px);
        DestroyIcon(sfi.hIcon);
    }
    if (g_iconCache.size() >= 64) g_iconCache.erase(g_iconCache.begin());
    g_iconCache.push_back({ key, px });
    out = px;
    return !px.empty();
}

// 通知区里「真正活着、能点」的托盘图标：注册表 NotifyIconSettings 里的记录逐个用
// Shell_NotifyIconGetRect 验证，拿得到矩形才算（Muelle 同款）。被 Windows 关掉托盘图标的
// 程序（如 Acrobat / 火绒）这里返回失败，不再放进菜单栏——否则点它们只能硬拉窗口，出现白屏/假死。
struct LiveTrayIcon {
    std::wstring key;      // exe 小写路径（去 \\?\，斜杠统一）
    std::wstring exe;      // 真实 exe 路径（取图标用）
    HWND owner = nullptr;  // 托盘图标的宿主窗口
    RECT rect = {};
};
static void CollectLiveTrayIcons(std::vector<LiveTrayIcon>& out);

// 3 秒扫描一次：只收「真实托盘图标」（Shell_NotifyIconGetRect 成功），图标按 exe 缓存。
static void EnsureTrayAppsBody()
{
    const DWORD now = GetTickCount();
    if (g_trayScan && (now - g_trayScan) < 3000) return;
    g_trayScan = now ? now : 1;
    LoadTrayOrder();

    struct Found { std::wstring key, exe; HWND hwnd; };
    std::vector<Found> found;
    g_trayDebug.clear();
    int nnoicon = 0;
    {
        std::vector<LiveTrayIcon> live;
        CollectLiveTrayIcons(live);
        for (const LiveTrayIcon& lt : live) {
            bool dup = false;
            for (const Found& f : found) if (f.key == lt.key) { dup = true; break; }
            if (dup) continue;
            found.push_back({ lt.key, lt.exe, lt.owner });
            g_trayDebug += L"[live:" + lt.exe + L"]";
        }
        wchar_t b[80] = {};
        swprintf(b, 80, L"[live=%d]", (int)found.size());
        g_trayDebug = std::wstring(b) + g_trayDebug;
    }

    // 自动排列（无空隙）：只保留本轮扫描到的运行中程序。
    // 相对顺序：沿用上一轮列表里的先后 → 其次按上次记下的顺序（tray_order.txt）→ 新程序排到队尾。
    // 程序退出后不留空槽，后面的图标立即补位；新程序直接从右侧接上。
    std::vector<TrayItem> next;
    next.reserve(kTrayMax);
    auto savedRank = [](const std::wstring& key) -> size_t {
        for (size_t i = 0; i < g_trayOrderSaved.size(); ++i)
            if (g_trayOrderSaved[i] == key) return i;
        return g_trayOrderSaved.size() + 1;
    };
    for (int i = 0; i < kTrayMax; ++i) {
        TrayItem& s = g_traySlots[i];
        if (s.key.empty()) continue;
        const Found* hit = nullptr;
        for (const Found& f : found) if (f.key == s.key) { hit = &f; break; }
        if (!hit) continue;                  // 已退出：直接丢弃，不留空位
        s.present = true;
        s.missingSince = 0;
        s.hwnd = hit->hwnd;
        s.exe  = hit->exe;
        if (s.px.empty() && !GetTrayIcon(s.key, hit->exe, s.px)) continue;
        next.push_back(s);
    }
    // 新出现的程序：按「上次记下的顺序」排一下再追加到队尾（没有记录的保持发现顺序）
    std::vector<const Found*> fresh;
    for (const Found& f : found) {
        bool have = false;
        for (const TrayItem& s : next) if (s.key == f.key) { have = true; break; }
        if (!have) fresh.push_back(&f);
    }
    std::stable_sort(fresh.begin(), fresh.end(), [&](const Found* a, const Found* b) {
        return savedRank(a->key) < savedRank(b->key);
    });
    for (const Found* f : fresh) {
        if ((int)next.size() >= kTrayMax) break;
        TrayItem s;
        s.key = f->key;
        s.exe = f->exe;
        s.hwnd = f->hwnd;
        s.present = true;
        if (!GetTrayIcon(f->key, f->exe, s.px)) {
            ++nnoicon; g_trayDebug += L"[noicon:" + f->exe + L"]";
            continue;                        // 没图标的程序不占位
        }
        next.push_back(s);
    }
    bool dirty = false;
    for (int i = 0; i < kTrayMax; ++i) {
        TrayItem want;
        if (i < (int)next.size()) want = next[(size_t)i];
        if (want.key != g_traySlots[i].key) dirty = true;
        g_traySlots[i] = want;
    }
    if (dirty) SaveTrayOrder();
    g_trayCount = (int)next.size();
    {
        wchar_t b[64] = {};
        swprintf(b, 64, L" noicon=%d", nnoicon);
        g_trayDebug += b;
    }
}

// 外面包一层计时：这个函数跑在绘制线程上，里面要 EnumWindows + 逐个查进程 exe + 取图标，
// 一旦某一轮卡住几百毫秒，整个桌面（图标 / Dock / 菜单栏）都会点不动，用户看到的就是「假死」。
void EnsureTrayApps()
{
    const DWORD t0 = GetTickCount();
    EnsureTrayAppsBody();
    const DWORD dt = GetTickCount() - t0;
    static DWORD lastLog = 0;
    const DWORD now = GetTickCount();
    if (dt > 60 && (now - lastLog) > 3000) {
        lastLog = now;
        char b[96];
        sprintf(b, "tray scan slow %d ms", (int)dt);
        LogLine(b);
    }
}

// 通知区图标常挂在一个「有标题、IsWindowVisible 为真、但完全在屏幕外」的隐藏消息窗口上
// （新版微信就是 WxTrayIconMessageWindow / Qt...TrayIconMessageWindowClass）。
// 这类窗口 160x28 且最小化在 -32000，绝不能当成主窗口去激活——否则点了像没反应 / 像点错程序。
static bool IsTrayMessageWindow(HWND h)
{
    if (!h || !IsWindow(h)) return false;
    wchar_t cls[128] = {}, title[256] = {};
    GetClassNameW(h, cls, 128);
    GetWindowTextW(h, title, 256);
    std::wstring s = std::wstring(cls) + L" " + title;
    for (wchar_t& ch : s) ch = (wchar_t)towlower(ch);
    if (s.find(L"trayicon") != std::wstring::npos ||
        s.find(L"notifyicon") != std::wstring::npos ||
        s.find(L"messagewindow") != std::wstring::npos ||
        s.find(L"systray") != std::wstring::npos) return true;
    // 最小化到托盘的主窗口（微信 / QQ 等）：最小化后屏幕上只剩 -32000 处 160x28 的占位矩形，
    // 但它是真正的主窗口，不是托盘消息窗口。这里必须先排除，否则点通知区图标时找不到目标窗口，
    // 会走 ShellExecute 再启动一份程序（腾讯系软件会弹出第二个「进入微信」窗口，看着像假死）。
    if (IsIconic(h)) return false;
    RECT r = {};
    if (GetWindowRect(h, &r) && (r.right <= -10000 || r.bottom <= -10000 ||
        r.left >= 10000 || r.top >= 10000)) return true;
    return false;
}

// 窗口的「正常位置与尺寸」：最小化到托盘的窗口（微信 / QQ 等）实际 GetWindowRect 是
// -32000 处 160x28 的占位矩形，GetWindowPlacement 的 rcNormalPosition 才是它还原后的真实大小，
// 用它来判定「像不像主窗口」和比较面积。
static bool NormalWindowRect(HWND h, RECT* out)
{
    if (!h || !IsWindow(h) || !out) return false;
    if (IsIconic(h)) {
        WINDOWPLACEMENT wp = { sizeof(wp) };
        if (GetWindowPlacement(h, &wp)) { *out = wp.rcNormalPosition; return true; }
    }
    return GetWindowRect(h, out) != FALSE;
}

// 同一个进程里「真正能看见」的主窗口。
// 托盘图标挂的 hwnd 往往是一个隐藏的消息窗口（WxTrayIconMessageWindow / ...TrayIcon），
// 对它 SetForegroundWindow 什么都不会发生——用户看到的就是「点了没反应」。
HWND VisibleMainWindowOf(DWORD pid)
{
    struct Ctx { DWORD pid; HWND best; LONG area; };
    Ctx ctx = { pid, nullptr, -1 };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        if (p != c->pid) return TRUE;
        if (IsTrayMessageWindow(h)) return TRUE;
        if (!IsWindowVisible(h)) return TRUE;
        if (GetWindow(h, GW_OWNER)) return TRUE;
        if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
        if (GetWindowTextLengthW(h) <= 0) return TRUE;
        RECT r = {};
        if (!NormalWindowRect(h, &r)) return TRUE;
        const LONG a = (r.right - r.left) * (r.bottom - r.top);
        if (a > c->area) { c->area = a; c->best = h; }
        return TRUE;
    }, (LPARAM)&ctx);
    return ctx.best;
}

// 有些程序把「关到托盘」的窗口摆在 (-32000,-32000)：WS_VISIBLE 还是置位的，
// 但屏幕上根本没有它。IsWindowVisible 判断不出来，用户点了就是「什么都没发生」。
static bool WindowParkedOffscreen(HWND h)
{
    if (!h) return true;
    RECT r = {};
    if (!GetWindowRect(h, &r)) return true;
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (r.right <= -10000 || r.bottom <= -10000) return true;
    if (r.left >= sw + 10000 || r.top >= sh + 10000) return true;
    return false;
}

// 停在屏幕外的窗口搬回屏幕正中（只有真的在屏幕外才动它）
static void EnsureWindowOnScreen(HWND h)
{
    if (!h || !IsWindow(h)) return;
    if (!WindowParkedOffscreen(h)) return;
    RECT r = {};
    GetWindowRect(h, &r);
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int w = r.right - r.left, hh = r.bottom - r.top;
    if (w < 320 || w > sw) w = sw * 3 / 4;
    if (hh < 240 || hh > sh) hh = sh * 3 / 4;
    SetWindowPos(h, nullptr, (sw - w) / 2, (sh - hh) / 2, w, hh,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    LogLine("tray: parked-offscreen window moved on screen");
}

// 把窗口抬到 z 序最上面并且拿到前台焦点。
// 只 SetForegroundWindow 是不够的：菜单栏是 WS_EX_NOACTIVATE 窗口，点它不会给本进程前台权限，
// Windows 的「前台锁」会静默忽略我们的 SetForegroundWindow——用户看到的现象就是
// 「点了图标，程序窗口在后面，点不到、点不动」。
static void BringToFront(HWND h)
{
    if (!h || !IsWindow(h)) return;
    if (IsHungAppWindow(h)) {                 // 目标自己没响应：别再给它塞同步消息，免得连我们一起卡住
        LogLine("tray: target not responding, skip bring-front");
        return;
    }
    EnsureWindowOnScreen(h);
    if (GetForegroundWindow() != h) {
        // 先抬 z 序：拿不到前台焦点也不能让窗口压在别人下面
        BringWindowToTop(h);
        SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER);

        SetForegroundWindow(h);
        for (int i = 0; i < 4 && GetForegroundWindow() != h; ++i) Sleep(15);
        if (GetForegroundWindow() == h) return;

        // 敲一下 ALT（按下+抬起，不产生任何实际输入）解开前台锁，再抢一次。
        // 这是任务栏/输入法同款做法，不像 AttachThreadInput 那样会把别人的输入队列挂死。
        keybd_event(VK_MENU, 0, 0, 0);
        keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
        SetForegroundWindow(h);
        for (int i = 0; i < 4 && GetForegroundWindow() != h; ++i) Sleep(15);
        if (GetForegroundWindow() == h) return;

        typedef void (WINAPI *SwitchFn)(HWND, BOOL);
        static SwitchFn sw = (SwitchFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SwitchToThisWindow");
        if (sw) sw(h, TRUE);
        if (GetForegroundWindow() != h) SetForegroundWindow(h);
        return;
    }
    BringWindowToTop(h);
}

// WindowLooksBlank 每次采样后的诊断数据（亮度最低/最高、主色占比%），点图标时打进日志
static int g_blankLo = -1, g_blankHi = -1, g_blankDom = -1;

// 屏幕上这块窗口的「客户区」是不是一整块纯色白板（= 程序没真正画出来）。
// 只采客户区、不采标题栏：Chromium/Tauri 白屏时标题栏是正常的深色，
// 把标题栏算进去反而会让白板被判成「有内容」。
static bool WindowLooksBlank(HWND h)
{
    g_blankLo = -1; g_blankHi = -1; g_blankDom = -1;
    if (!h || !IsWindow(h) || !IsWindowVisible(h) || IsIconic(h)) return false;
    RECT rc = {};
    if (!GetClientRect(h, &rc)) return false;
    const int w = rc.right - rc.left, hh = rc.bottom - rc.top;
    if (w < 160 || hh < 120) return false;
    POINT o = { rc.left, rc.top };
    if (!ClientToScreen(h, &o)) return false;

    // 注意：不能用 GetPixel 逐点采。每次 GetPixel 都是一次跨进程的 GDI 调用，
    // 40x40=1600 次要好几秒——这就是「点图标后半天没反应」的真正来源。
    // 改成一次 StretchBlt 把它们缩成 40x40 的小图，再在本地内存里扫。
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    HDC mem = CreateCompatibleDC(screen);
    if (!mem) { ReleaseDC(nullptr, screen); return false; }
    const int N = 40;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = N;
    bi.bmiHeader.biHeight = -N;             // 负高度 = 自上而下
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(mem);
        ReleaseDC(nullptr, screen);
        return false;
    }
    HGDIOBJ old = SelectObject(mem, bmp);
    SetStretchBltMode(mem, HALFTONE);       // 缩小时做平均，纯色区依然是纯色
    SetBrushOrgEx(mem, 0, 0, nullptr);
    const BOOL okBlit = StretchBlt(mem, 0, 0, N, N, screen, o.x, o.y, w, hh, SRCCOPY);

    int lo = 255, hi = 0;
    int dom = 0;                            // 落在「主色 ±8」内的采样点数
    int ar = 0, ag = 0, ab = 0;
    if (okBlit) {
        const BYTE* p = (const BYTE*)bits;      // 必须在删掉 DIB 之前扫完
        for (int i = 0; i < N * N; ++i) {
            const int L = (p[i * 4 + 2] * 299 + p[i * 4 + 1] * 587 + p[i * 4] * 114) / 1000;
            if (L < lo) lo = L;
            if (L > hi) hi = L;
            ar += p[i * 4 + 2];
            ag += p[i * 4 + 1];
            ab += p[i * 4];
        }
        ar /= N * N; ag /= N * N; ab /= N * N;
        for (int i = 0; i < N * N; ++i) {
            if (abs((int)p[i * 4 + 2] - ar) <= 8 && abs((int)p[i * 4 + 1] - ag) <= 8 &&
                abs((int)p[i * 4] - ab) <= 8) ++dom;
        }
    }
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    if (!okBlit) return false;
    // 诊断用：把这次采样的亮度区间 / 主色占比记下来，点图标时直接打进日志
    g_blankLo = lo; g_blankHi = hi; g_blankDom = dom * 100 / (N * N);
    // 判据一：客户区里所有采样点几乎是同一个颜色。
    // 真实界面（白的、灰的、深色的都一样）一定有文字、图标、边框、分割线，亮度必然拉开档次；
    // 程序「藏起来过」的窗口被外部还原后，渲染表面已经销毁，
    // 露出的是窗口背景色——纯白(255)或浅灰(242~243)都见过，所以不能只认纯白。
    if ((hi - lo) <= 10) return true;
    // 判据二：96% 以上的采样点都是同一个颜色，剩下那点只是左边一条没画干净的细边。
    // （网易UU远程被外部 ShowWindow 唤出来就是这样：一大片白 + 左侧一窄条有内容的边。）
    return dom >= (N * N * 96) / 100;
}

// 这个 exe 现在还有没有进程在跑（按文件名比对，够用且便宜）。
// 用途：只有「程序根本没运行」时才值得 ShellExecute 去启动它；
// 已经在运行还去启动第二次，微信会直接弹出一个新的登录窗口，UU 这类还会抢掉正在进行的远控会话。
static bool IsExeRunning(const std::wstring& exePath)
{
    const std::wstring base = BaseNameNoExtLow(exePath);
    if (base.empty()) return false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;   // 查不到就当作在跑，宁可不启动
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            std::wstring nm = pe.szExeFile;
            for (wchar_t& c : nm) c = (wchar_t)towlower(c);
            if (nm.size() > 4 && nm.compare(nm.size() - 4, 4, L".exe") == 0) nm.erase(nm.size() - 4);
            if (nm == base) { found = true; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

// 窗口「白板化」时的抢救动作：把尺寸改大 8px 再改回来，逼程序重新分配渲染表面。
// Qt（UU/微信）和 Chromium 的绘制面都跟窗口尺寸绑着，尺寸一变就会重建。
static void NudgeRepaint(HWND h)
{
    RECT r = {};
    if (!h || !IsWindow(h) || !GetWindowRect(h, &r)) return;
    const int w = r.right - r.left, ht = r.bottom - r.top;
    if (w < 200 || ht < 150) return;
    SetWindowPos(h, nullptr, r.left, r.top, w + 8, ht + 8, SWP_NOZORDER | SWP_NOACTIVATE);
    Sleep(260);
    SetWindowPos(h, nullptr, r.left, r.top, w, ht, SWP_NOZORDER | SWP_NOACTIVATE);
    RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

// 收集「能用来认出这个程序的词」：窗口标题的每一段（标题常是「文件 - 软件名」）+ exe 文件名。
// 用来跟 Windows 通知区里那个图标按钮的名字对上（UU 的图标名就是「网易UU远程」，跟窗口标题一致；
// 豆包的是「打开豆包窗口」，靠标题里的「豆包」这一段对上）。
static void CollectTrayNameKeys(const std::wstring& exeLow, std::vector<std::wstring>& keys)
{
    struct Ctx { const std::wstring* exe; std::vector<std::wstring>* keys; };
    Ctx c = { &exeLow, &keys };
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        if (GetWindowLongPtrW(w, GWL_STYLE) & WS_CHILD) return TRUE;
        std::wstring e = ExeOfWindow(w);
        for (wchar_t& ch : e) ch = (wchar_t)towlower(ch);
        if (e.empty() || e != *c->exe) return TRUE;
        wchar_t t[256] = {};
        GetWindowTextW(w, t, 256);
        std::wstring cur;
        for (const wchar_t* p = t;; ++p) {
            const wchar_t ch = *p;
            if (!ch || ch == L'-' || ch == L'—' || ch == L'|' || ch == L'·' || ch == L'[') {
                const size_t b = cur.find_first_not_of(L" \t");
                const size_t e2 = cur.find_last_not_of(L" \t");
                if (b != std::wstring::npos && e2 != std::wstring::npos && e2 + 1 > b) {
                    std::wstring tok = cur.substr(b, e2 - b + 1);
                    if (tok.size() >= 2) c->keys->push_back(tok);
                    // 再按空格拆一层：「SayAll 1.9.90」→「SayAll」，才能对上托盘按钮名「无线麦 SayAll」
                    if (tok.find(L' ') != std::wstring::npos) {
                        size_t p0 = 0;
                        while (p0 < tok.size()) {
                            size_t p1 = tok.find(L' ', p0);
                            if (p1 == std::wstring::npos) p1 = tok.size();
                            if (p1 > p0 && p1 - p0 >= 2) c->keys->push_back(tok.substr(p0, p1 - p0));
                            p0 = p1 + 1;
                        }
                    }
                }
                cur.clear();
                if (!ch) break;
            } else {
                cur.push_back(ch);
            }
        }
        return TRUE;
    }, (LPARAM)&c);
}

// 在屏幕坐标处真点一下左键（点完把光标放回原处）——这就是用户在任务栏托盘里
// 用鼠标点图标的动作本身。有些程序的托盘图标没有实现 UIA 的 Invoke，
// 只对它 Invoke 会失败；而真点一下它自己的消息回调一定会收到鼠标消息。
static void ClickScreenPoint(POINT p)
{
    POINT old = { 0, 0 };
    GetCursorPos(&old);
    SetCursorPos(p.x, p.y);
    Sleep(40);
    INPUT in[2] = {};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[1].type = INPUT_MOUSE;
    in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    if (SendInput(2, in, sizeof(INPUT)) == 0) {
        mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
        mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
    }
    Sleep(80);
    SetCursorPos(old.x, old.y);
}

// ---- 真托盘图标定位（Muelle 同款：注册表 NotifyIconSettings -> Shell_NotifyIconGetRect） ----
// Windows 11 的 UIA 托盘按钮很多没有 Name（探针里除了 3A/EPSON/NVIDIA 外全是空名），
// 只按名字匹配会失败，然后退回 ShowWindow 把 Qt/Tauri 程序唤成白板或假死。
// 注册表 HKCU\Control Panel\NotifyIconSettings 记着每个托盘图标的 ExecutablePath + UID/GUID，
// Shell_NotifyIconGetRect 能拿到它在屏幕上的真实矩形；再用这个矩形去匹配 UIA 按钮，
// 哪怕按钮 Name 为空也能准确点到程序自己的托盘图标。
static std::wstring TrayNormPath(std::wstring s)
{
    while (!s.empty() && (s.front() == L' ' || s.front() == L'"')) s.erase(s.begin());
    while (!s.empty() && (s.back() == L' ' || s.back() == L'"')) s.pop_back();
    if (s.rfind(L"\\\\?\\", 0) == 0) s.erase(0, 4);
    else if (s.rfind(L"\\??\\", 0) == 0) s.erase(0, 4);
    for (wchar_t& c : s) {
        if (c == L'/') c = L'\\';
        c = (wchar_t)towlower(c);
    }
    return s;
}

static bool TrayRegText(HKEY k, const wchar_t* name, std::wstring& out)
{
    wchar_t buf[2048] = {};
    DWORD sz = sizeof(buf), typ = 0;
    if (RegQueryValueExW(k, name, nullptr, &typ, (LPBYTE)buf, &sz) != ERROR_SUCCESS) return false;
    if (typ != REG_SZ && typ != REG_EXPAND_SZ) return false;
    out = buf;
    return true;
}

static bool TrayRegDword(HKEY k, const wchar_t* name, DWORD& out)
{
    DWORD v = 0, sz = sizeof(v), typ = 0;
    if (RegQueryValueExW(k, name, nullptr, &typ, (LPBYTE)&v, &sz) != ERROR_SUCCESS) return false;
    if (typ != REG_DWORD) return false;
    out = v;
    return true;
}

// 注册表里有些路径写成 {已知文件夹GUID}\Tencent\Weixin\Weixin.exe，先展开成真实路径
static std::wstring TrayExpandExecutable(const std::wstring& raw)
{
    if (raw.empty() || raw[0] != L'{') return raw;
    size_t end = raw.find(L'}');
    if (end == std::wstring::npos) return raw;
    std::wstring g = raw.substr(0, end + 1);
    GUID guid = {};
    if (FAILED(CLSIDFromString(g.c_str(), &guid))) return raw;
    PWSTR p = nullptr;
    if (FAILED(SHGetKnownFolderPath(guid, 0, nullptr, &p)) || !p) return raw;
    std::wstring out = p;
    CoTaskMemFree(p);
    std::wstring rest = raw.substr(end + 1);
    while (!rest.empty() && (rest.front() == L'\\' || rest.front() == L'/')) rest.erase(rest.begin());
    if (!rest.empty()) out += L"\\" + rest;
    return out;
}

static bool TrayExePathsEqual(const std::wstring& rawReg, const std::wstring& exeLow)
{
    return TrayNormPath(TrayExpandExecutable(rawReg)) == exeLow;
}

static bool TrayRegBasenameEqual(const std::wstring& rawReg, const std::wstring& exeLow)
{
    std::wstring p = TrayNormPath(TrayExpandExecutable(rawReg));
    size_t a = p.find_last_of(L'\\');
    std::wstring bn = (a == std::wstring::npos) ? p : p.substr(a + 1);
    size_t b = exeLow.find_last_of(L'\\');
    std::wstring want = (b == std::wstring::npos) ? exeLow : exeLow.substr(b + 1);
    return bn.size() >= 4 && bn == want;
}

// 主程序窗口的 exe 和托盘图标的 exe 常常不是同一个（vmware.exe vs vmware-tray.exe、
// acrobat.exe vs acrotray.exe、hipsmain.exe vs hipstray.exe），同目录且名字相近/带 tray 的也认。
static bool TrayRegRelated(const std::wstring& rawReg, const std::wstring& exeLow)
{
    std::wstring p = TrayNormPath(TrayExpandExecutable(rawReg));
    size_t a = p.find_last_of(L'\\'), b = exeLow.find_last_of(L'\\');
    if (a == std::wstring::npos || b == std::wstring::npos) return false;
    if (p.substr(0, a) != exeLow.substr(0, b)) return false;
    std::wstring rn = p.substr(a + 1), wn = exeLow.substr(b + 1);
    size_t rd = rn.find_last_of(L'.'), wd = wn.find_last_of(L'.');
    std::wstring rs = rd == std::wstring::npos ? rn : rn.substr(0, rd);
    std::wstring ws = wd == std::wstring::npos ? wn : wn.substr(0, wd);
    if (rs.size() < 4 || ws.size() < 4) return false;
    if (rs.rfind(ws, 0) == 0 || ws.rfind(rs, 0) == 0) return true;
    if (rs.substr(0, 4) == ws.substr(0, 4)) return true;
    return rs.find(L"tray") != std::wstring::npos || rs.find(L"helper") != std::wstring::npos ||
           ws.find(L"tray") != std::wstring::npos || ws.find(L"helper") != std::wstring::npos;
}

static bool FindTrayIconRectByExe(const std::wstring& exePath, RECT& out)
{
    const std::wstring exeLow = TrayNormPath(exePath);
    if (exeLow.empty()) return false;
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings",
                      0, KEY_READ, &root) != ERROR_SUCCESS || !root) return false;

    struct Match { DWORD uid; bool hasUid; std::wstring guid; std::wstring exe; };
    std::vector<Match> exact, byName, related;
    for (DWORD i = 0; i < 1024; ++i) {
        wchar_t name[256] = {};
        DWORD len = 256;
        if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY k = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ, &k) != ERROR_SUCCESS || !k) continue;
        std::wstring regExe, guid;
        DWORD uid = 0;
        if (TrayRegText(k, L"ExecutablePath", regExe) && !regExe.empty()) {
            Match m = { 0, false, L"", regExe };
            m.hasUid = TrayRegDword(k, L"UID", m.uid);
            if (TrayRegText(k, L"IconGuid", guid)) m.guid = guid;
            if (TrayExePathsEqual(regExe, exeLow)) exact.push_back(m);
            else if (TrayRegBasenameEqual(regExe, exeLow)) byName.push_back(m);
            else if (TrayRegRelated(regExe, exeLow)) related.push_back(m);
        }
        RegCloseKey(k);
    }
    RegCloseKey(root);

    std::vector<Match> cand = !exact.empty() ? exact : (!byName.empty() ? byName : related);
    if (cand.empty()) return false;

    // 先试 GUID 图标（不依赖窗口句柄）
    for (const auto& m : cand) {
        if (m.guid.empty()) continue;
        std::wstring g = m.guid;
        if (g.front() != L'{') g = L"{" + g;
        if (g.back() != L'}') g += L"}";
        GUID guid = {};
        if (FAILED(CLSIDFromString(g.c_str(), &guid))) continue;
        NOTIFYICONIDENTIFIER ni = {};
        ni.cbSize = sizeof(ni);
        ni.guidItem = guid;
        RECT r = {};
        if (SUCCEEDED(Shell_NotifyIconGetRect(&ni, &r)) && r.right > r.left && r.bottom > r.top) {
            out = r;
            return true;
        }
    }

    // 再试 hWnd + uID：枚举顶层窗口 + message-only 窗口里属于该记录 exe 的句柄
    // （注意用记录自己的 ExecutablePath：主程序 exe 和托盘助手 exe 可能是两个文件）
    for (const auto& m : cand) {
        if (m.guid.empty() && !m.hasUid) continue;
        const std::wstring recExe = TrayNormPath(TrayExpandExecutable(m.exe));
        if (recExe.empty()) continue;
        std::vector<HWND> wins;
        struct Ctx { const std::wstring* exe; std::vector<HWND>* out; } c = { &recExe, &wins };
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            Ctx* c = (Ctx*)lp;
            if (TrayNormPath(ExeOfWindow(h)) == *c->exe) c->out->push_back(h);
            return c->out->size() < 512;
        }, (LPARAM)&c);
        HWND prev = nullptr;
        for (int i = 0; i < 4096 && wins.size() < 1024; ++i) {
            HWND mw = FindWindowExW(HWND_MESSAGE, prev, nullptr, nullptr);
            if (!mw) break;
            prev = mw;
            if (TrayNormPath(ExeOfWindow(mw)) == recExe) wins.push_back(mw);
        }
        for (HWND w : wins) {
            NOTIFYICONIDENTIFIER ni = {};
            ni.cbSize = sizeof(ni);
            ni.hWnd = w;
            ni.uID = m.uid;
            RECT r = {};
            if (SUCCEEDED(Shell_NotifyIconGetRect(&ni, &r)) && r.right > r.left && r.bottom > r.top) {
                out = r;
                return true;
            }
        }
    }
    return false;
}

// 一次性收集当前所有窗口（顶层 + message-only）按 exe 小写路径分组，
// 后面逐条注册表记录只需分组查表，不必对每个记录重复 EnumWindows。
struct TrayWinScan {
    std::map<std::wstring, std::vector<HWND>> byExe;
    std::map<DWORD, std::wstring> pidExe;
    void add(HWND h) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (!pid) return;
        auto it = pidExe.find(pid);
        std::wstring e;
        if (it != pidExe.end()) e = it->second;
        else {
            e = TrayNormPath(ExeOfWindow(h));
            pidExe[pid] = e;
        }
        if (!e.empty()) byExe[e].push_back(h);
    }
};
static BOOL CALLBACK TrayWinScanProc(HWND h, LPARAM lp)
{
    ((TrayWinScan*)lp)->add(h);
    return TRUE;
}

// 菜单栏要显示的托盘图标 = 注册表里有记录 且 Shell_NotifyIconGetRect 现在能给出矩形的
// （包括被 Windows 收进 ⌃ 溢出浮层的图标——它们的矩形是 ⌃ 按钮，点击时走溢出浮层流程）。
// 没有真实托盘图标的程序（托盘图标被关掉/已退出）不显示，保证菜单栏里每个图标点下去
// 都是程序自己的托盘回调，不会再出现硬拉窗口导致的白屏/假死。
static void CollectLiveTrayIcons(std::vector<LiveTrayIcon>& out)
{
    out.clear();
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings",
                      0, KEY_READ, &root) != ERROR_SUCCESS || !root) return;

    TrayWinScan scan;
    EnumWindows(TrayWinScanProc, (LPARAM)&scan);
    HWND prev = nullptr;
    for (int i = 0; i < 4096; ++i) {
        HWND mw = FindWindowExW(HWND_MESSAGE, prev, nullptr, nullptr);
        if (!mw) break;
        prev = mw;
        scan.add(mw);
    }

    std::wstring selfExeLow;
    {
        wchar_t buf[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, buf, MAX_PATH);
        selfExeLow = TrayNormPath(buf);
    }

    for (DWORD i = 0; i < 1024; ++i) {
        wchar_t name[256] = {};
        DWORD len = 256;
        if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY k = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_READ, &k) != ERROR_SUCCESS || !k) continue;
        std::wstring regExe, guid;
        DWORD uid = 0;
        const bool hasExe = TrayRegText(k, L"ExecutablePath", regExe) && !regExe.empty();
        const bool hasUid = TrayRegDword(k, L"UID", uid);
        TrayRegText(k, L"IconGuid", guid);
        RegCloseKey(k);
        if (!hasExe) continue;

        const std::wstring exe = TrayExpandExecutable(regExe);
        const std::wstring exeLow = TrayNormPath(exe);
        if (exeLow.empty() || exeLow == selfExeLow || IsSystemHostExe(exeLow)) continue;
        bool dup = false;
        for (const LiveTrayIcon& li : out) if (li.key == exeLow) { dup = true; break; }
        if (dup) continue;

        RECT r = {};
        HWND owner = nullptr;
        bool live = false;

        // GUID 图标：不依赖窗口句柄
        if (!guid.empty()) {
            std::wstring g = guid;
            if (g.front() != L'{') g = L"{" + g;
            if (g.back() != L'}') g += L"}";
            GUID gd = {};
            if (SUCCEEDED(CLSIDFromString(g.c_str(), &gd))) {
                NOTIFYICONIDENTIFIER ni = {};
                ni.cbSize = sizeof(ni);
                ni.guidItem = gd;
                if (SUCCEEDED(Shell_NotifyIconGetRect(&ni, &r)) && r.right > r.left && r.bottom > r.top)
                    live = true;
            }
        }
        // hWnd + uID：在该 exe 名下所有窗口里找能响应的那一个
        if (!live && hasUid) {
            auto it = scan.byExe.find(exeLow);
            if (it != scan.byExe.end()) {
                for (HWND w : it->second) {
                    if (!IsWindow(w)) continue;
                    NOTIFYICONIDENTIFIER ni = {};
                    ni.cbSize = sizeof(ni);
                    ni.hWnd = w;
                    ni.uID = uid;
                    RECT tr = {};
                    if (SUCCEEDED(Shell_NotifyIconGetRect(&ni, &tr)) && tr.right > tr.left && tr.bottom > tr.top) {
                        r = tr;
                        owner = w;
                        live = true;
                        break;
                    }
                }
            }
        }
        if (live) out.push_back({ exeLow, exe, owner, r });
    }
    RegCloseKey(root);
}

static bool RectContainsRect(const RECT& outer, const RECT& inner, int slop = 4)
{
    return outer.left - slop <= inner.left && outer.top - slop <= inner.top &&
           outer.right + slop >= inner.right && outer.bottom + slop >= inner.bottom;
}

// 在某个 UIA 根（任务栏 / 隐藏图标浮层）底下找托盘按钮，找到就点一下。
// wantRect != nullptr 时优先按 Shell_NotifyIconGetRect 拿到的真实图标矩形匹配（Name 为空也有效），
// 否则退回按名字匹配。
// silent=true 时任务栏是被压在桌面下面的（用户看不见），只能用 UIA 的 Invoke，
// 不能动鼠标——否则那一下会点在盖住它的壁纸上。
static bool ClickTrayButtonInRoot(IUIAutomation* uia, HWND root,
                                  const std::vector<std::wstring>& keys, bool silent = false,
                                  const RECT* wantRect = nullptr)
{
    if (!uia || !root || (keys.empty() && !wantRect)) return false;
    bool done = false;
    IUIAutomationElement* bar = nullptr;
    if (FAILED(uia->ElementFromHandle(root, &bar)) || !bar) return false;

    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = UIA_ButtonControlTypeId;
    IUIAutomationCondition* cond = nullptr;
    if (SUCCEEDED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &cond)) && cond) {
        IUIAutomationElementArray* arr = nullptr;
        if (SUCCEEDED(bar->FindAll(TreeScope_Descendants, cond, &arr)) && arr) {
            int n = 0;
            arr->get_Length(&n);
            for (int i = 0; i < n && !done; ++i) {
                IUIAutomationElement* el = nullptr;
                if (FAILED(arr->GetElement(i, &el)) || !el) continue;
                // 只对可用、且 AutomationId 真的是 NotifyItemIcon 的按钮操作（Muelle 同款）。
// 关键：任务栏里 SystemTrayIcon 是「显示隐藏图标」的 ⌃ 按钮/系统状态图标，不是程序托盘图标；
// 隐藏到溢出区的程序，Shell_NotifyIconGetRect 返回的矩形恰好是 ⌃ 按钮的位置——
// 如果按矩形去匹配 SystemTrayIcon 就会把 ⌃ 点开（前台变成 Overflow 浮层），看着就是「点了没用」。
BOOL enabled = FALSE;
                if (FAILED(el->get_CurrentIsEnabled(&enabled)) || !enabled) { el->Release(); continue; }
                BSTR aid = nullptr;
                bool isNotify = false;
                if (SUCCEEDED(el->get_CurrentAutomationId(&aid)) && aid) {
                    isNotify = (_wcsicmp(aid, L"NotifyItemIcon") == 0);
                    SysFreeString(aid);
                }
                if (!isNotify) { el->Release(); continue; }
                RECT brc = {};
                bool hasBrc = SUCCEEDED(el->get_CurrentBoundingRectangle(&brc)) &&
                              brc.right > brc.left && brc.bottom > brc.top;
                auto trigger = [&](const char* how, const char* tag) {
                    if (done) return;
                    // 首选 UIA Invoke：不抢鼠标、任务栏被压在桌面下面时也能用，由 Shell 调程序自己的托盘回调。
                    // 调之前把前台权限让给托盘程序（Muelle #206/#122）：否则只蹲托盘的软件会缩在后面、
                    // Electron 弹出菜单后立刻被前台风锁关掉，用户看到的就是“点了没反应/不好用”。
                    AllowSetForegroundWindow(ASFW_ANY);
                    IUIAutomationInvokePattern* ip = nullptr;
                    if (SUCCEEDED(el->GetCurrentPatternAs(UIA_InvokePatternId,
                            IID_IUIAutomationInvokePattern, (void**)&ip)) && ip) {
                        done = SUCCEEDED(ip->Invoke());
                        ip->Release();
                    }
                    // 个别旧程序没实现 UIA Invoke：任务栏可见时再退回「像用户一样真点一下」
                    if (!done && !silent && hasBrc && brc.right - brc.left >= 4 && brc.bottom - brc.top >= 4) {
                        POINT pt = { (brc.left + brc.right) / 2, (brc.top + brc.bottom) / 2 };
                        ClickScreenPoint(pt);
                        done = true;
                    }
                    char b[320] = {};
                    sprintf(b, "tray: uia match %s (%s) -> %s", tag, how, done ? "clicked" : "failed");
                    LogLine(b);
                };

                // 1) 真实图标矩形匹配（注册表 + Shell_NotifyIconGetRect）：Win11 托盘按钮 Name 经常为空，
                //    但矩形是 Explorer 给它的真实通知区位置，能精确对上，不会再匹配失败退回 ShowWindow。
                if (wantRect && hasBrc && RectContainsRect(brc, *wantRect)) {
                    trigger("rect", "NotifyItemIcon");
                    el->Release();
                    continue;
                }
                // 2) 退回名字匹配
                BSTR nm = nullptr;
                if (SUCCEEDED(el->get_CurrentName(&nm)) && nm) {
                    std::wstring name = nm;
                    SysFreeString(nm);
                    for (wchar_t& c : name) c = (wchar_t)towlower(c);
                    for (const auto& k : keys) {
                        if (k.size() < 2 || name.find(k) == std::wstring::npos) continue;
                        char k8[200] = {};
                        WideCharToMultiByte(CP_UTF8, 0, k.c_str(), -1, k8, sizeof(k8), nullptr, nullptr);
                        trigger("name", k8);
                        break;
                    }
                }
                el->Release();
            }
            arr->Release();
        }
        cond->Release();
    }
    bar->Release();
    return done;
}

static HWND FindOverflowWindow();

// 图标在「隐藏的图标」溢出区时，Shell_NotifyIconGetRect 返回的是任务栏上 ⌃ 按钮的矩形。
// 用这个矩形在 UIA 树里找到对应的 SystemTrayIcon 按钮并 Invoke，打开溢出浮层；
// 随后在浮层里重新取 Shell_NotifyIconGetRect，就能得到图标在浮层里的真实矩形并点到它。
static bool OpenOverflowForRect(IUIAutomation* uia, HWND root, const RECT& wantRect)
{
    if (!uia || !root) return false;
    IUIAutomationElement* bar = nullptr;
    if (FAILED(uia->ElementFromHandle(root, &bar)) || !bar) return false;
    bool done = false;
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = UIA_ButtonControlTypeId;
    IUIAutomationCondition* cond = nullptr;
    if (SUCCEEDED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &cond)) && cond) {
        IUIAutomationElementArray* arr = nullptr;
        if (SUCCEEDED(bar->FindAll(TreeScope_Descendants, cond, &arr)) && arr) {
            int n = 0;
            arr->get_Length(&n);
            for (int i = 0; i < n && !done; ++i) {
                IUIAutomationElement* el = nullptr;
                if (FAILED(arr->GetElement(i, &el)) || !el) continue;
                BOOL en = FALSE;
                if (FAILED(el->get_CurrentIsEnabled(&en)) || !en) { el->Release(); continue; }
                BSTR aid = nullptr;
                bool isSys = false;
                if (SUCCEEDED(el->get_CurrentAutomationId(&aid)) && aid) {
                    isSys = (_wcsicmp(aid, L"SystemTrayIcon") == 0);
                    SysFreeString(aid);
                }
                RECT brc = {};
                if (isSys && SUCCEEDED(el->get_CurrentBoundingRectangle(&brc)) &&
                    brc.right > brc.left && brc.bottom > brc.top &&
                    RectContainsRect(brc, wantRect)) {
                    AllowSetForegroundWindow(ASFW_ANY);
                    IUIAutomationInvokePattern* ip = nullptr;
                    if (SUCCEEDED(el->GetCurrentPatternAs(UIA_InvokePatternId,
                            IID_IUIAutomationInvokePattern, (void**)&ip)) && ip) {
                        done = SUCCEEDED(ip->Invoke());
                        ip->Release();
                    }
                    if (done) LogLine("tray: overflow chevron clicked (icon is in hidden-icons flyout)");
                }
                el->Release();
            }
            arr->Release();
        }
        cond->Release();
    }
    bar->Release();
    return done;
}

static void CloseOverflowFlyout()
{
    for (int k = 0; k < 2 && FindOverflowWindow(); ++k) {
        INPUT in[2] = {};
        in[0].type = INPUT_KEYBOARD;
        in[0].ki.wVk = VK_ESCAPE;
        in[1].type = INPUT_KEYBOARD;
        in[1].ki.wVk = VK_ESCAPE;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
        Sleep(180);
    }
}

// Windows 11 的通知区是 XAML 实现的：Shell_TrayWnd 本身的 UIA 树可能只有旧的空节点，
// 真正带 NotifyItemIcon 按钮的是它下面的 DesktopWindowContentBridge / InputSite 子窗口
// （Muelle 的处理方式：逐个试这些桥窗口，谁底下能找到托盘按钮就用谁）。
static void CollectTrayRoots(HWND tb, std::vector<HWND>& roots)
{
    if (!tb) return;
    struct Ctx { HWND tb; std::vector<HWND>* out; } c = { tb, &roots };
    EnumChildWindows(tb, [](HWND w, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        wchar_t cls[128] = {};
        GetClassNameW(w, cls, 128);
        if (wcsstr(cls, L"Windows.UI.Composition.DesktopWindowContentBridge") ||
            wcsstr(cls, L"Windows.UI.Input.InputSite.WindowClass")) {
            c->out->push_back(w);
        }
        return c->out->size() < 8;
    }, (LPARAM)&c);
    roots.push_back(tb);   // 桥窗口都没命中时退回整条任务栏（老系统/Explorer 树完整）
}

// 「隐藏的图标」浮层（Win11 是 TopLevelWindowForOverflowXamlIsland）
static HWND FindOverflowWindow()
{
    struct Ctx { HWND found; } c = { nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        wchar_t cls[128] = {};
        GetClassNameW(h, cls, 128);
        if (wcsstr(cls, L"Overflow") && IsWindowVisible(h)) { c->found = h; return FALSE; }
        return TRUE;
    }, (LPARAM)&c);
    return c.found;
}

// 点开任务栏上的「显示隐藏的图标」按钮（⌃）。名字按中英文两种匹配，
// 找不到名字就退而求其次：点任务栏里最靠右的那个带箭头的小按钮。
static bool OpenHiddenIconsFlyout(IUIAutomation* uia, HWND tb)
{
    if (!uia || !tb) return false;
    IUIAutomationElement* bar = nullptr;
    if (FAILED(uia->ElementFromHandle(tb, &bar)) || !bar) return false;

    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = UIA_ButtonControlTypeId;
    IUIAutomationCondition* cond = nullptr;
    bool opened = false;
    if (SUCCEEDED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &cond)) && cond) {
        IUIAutomationElementArray* arr = nullptr;
        if (SUCCEEDED(bar->FindAll(TreeScope_Descendants, cond, &arr)) && arr) {
            int n = 0;
            arr->get_Length(&n);
            for (int i = 0; i < n && !opened; ++i) {
                IUIAutomationElement* el = nullptr;
                if (FAILED(arr->GetElement(i, &el)) || !el) continue;
                BSTR nm = nullptr;
                bool hit = false;
                if (SUCCEEDED(el->get_CurrentName(&nm)) && nm) {
                    std::wstring name = nm;
                    SysFreeString(nm);
                    for (wchar_t& c : name) c = (wchar_t)towlower(c);
                    if (name.find(L"隐藏") != std::wstring::npos ||
                        name.find(L"hidden") != std::wstring::npos ||
                        name.find(L"overflow") != std::wstring::npos) hit = true;
                }
                if (hit) {
                    RECT rc = {};
                    if (SUCCEEDED(el->get_CurrentBoundingRectangle(&rc)) &&
                        rc.right - rc.left >= 4 && rc.bottom - rc.top >= 4) {
                        POINT pt = { (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
                        ClickScreenPoint(pt);
                        opened = true;
                    } else {
                        IUIAutomationInvokePattern* ip = nullptr;
                        if (SUCCEEDED(el->GetCurrentPatternAs(UIA_InvokePatternId,
                                IID_IUIAutomationInvokePattern, (void**)&ip)) && ip) {
                            opened = SUCCEEDED(ip->Invoke());
                            ip->Release();
                        }
                    }
                    if (opened) LogLine("tray: hidden-icons flyout opened");
                }
                el->Release();
            }
            arr->Release();
        }
        cond->Release();
    }
    bar->Release();
    if (opened) Sleep(300);      // 等浮层把图标按钮建出来
    return opened;
}

// 关掉浮层：先按 Esc，还开着就再点一次那个按钮
static void CloseHiddenIconsFlyout(IUIAutomation* uia, HWND tb)
{
    if (!FindOverflowWindow()) return;
    INPUT in[2] = {};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_ESCAPE;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wVk = VK_ESCAPE;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
    Sleep(200);
    if (FindOverflowWindow()) { OpenHiddenIconsFlyout(uia, tb); Sleep(150); }
}

// 通过 UI Automation 找通知区里这个程序的图标按钮并触发它（走程序自己的托盘回调）。
// 为什么非这样不可：网易UU远程（Qt）被外部 ShowWindow 唤出来只是一块白板，
// 微信被重启会冒登录窗——只有它自己的托盘点击才是真正「原样叫出来」。
static bool InvokeTrayIconOfApp(const std::wstring& exePath, bool silent = false)
{
    if (exePath.empty()) return false;
    std::wstring exeLow = exePath;
    for (wchar_t& c : exeLow) c = (wchar_t)towlower(c);
    std::vector<std::wstring> keys;
    const std::wstring stem = BaseNameNoExtLow(exePath);
    if (stem.size() >= 4) keys.push_back(stem);
    CollectTrayNameKeys(exeLow, keys);
    for (auto& k : keys) for (wchar_t& c : k) c = (wchar_t)towlower(c);

    // 先按注册表 + Shell_NotifyIconGetRect 拿到真实图标矩形：UIA 按钮 Name 为空也能精确匹配
    RECT wantRect = {};
    const bool haveRect = FindTrayIconRectByExe(exePath, wantRect);
    if (haveRect) {
        char b[220] = {};
        sprintf(b, "tray: registry icon rect=(%ld,%ld,%ld,%ld)", wantRect.left, wantRect.top,
                wantRect.right, wantRect.bottom);
        LogLine(b);
    }
    if (keys.empty() && !haveRect) return false;

    HWND tb = FindTaskbar();
    if (!tb) return false;
    IUIAutomation* uia = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IUIAutomation, (void**)&uia);
    if (hr == CO_E_NOTINITIALIZED) {          // 调用线程还没初始化 COM：就地初始化再试一次
        if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
            hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IUIAutomation, (void**)&uia);
    }
    if (FAILED(hr) || !uia) return false;

    HWND tb2 = FindTaskbar();
    bool done = false;
    if (tb2) {
        std::vector<HWND> roots;
        CollectTrayRoots(tb2, roots);
        for (HWND r : roots) {
            if (ClickTrayButtonInRoot(uia, r, keys, silent, haveRect ? &wantRect : nullptr)) { done = true; break; }
        }
    }

    // 任务栏主行只显示「已固定显示的通知图标」；被 Windows 收进 ⌃ 溢出浮层的图标，
// Shell_NotifyIconGetRect 返回的是 ⌃ 按钮矩形。此时先点开 ⌃ 浮层，等浮层建出
// NotifyItemIcon 按钮后重新取矩形（此时才是图标在浮层里的真实位置），再 Invoke 目标图标。
// 这一步在 macOS 隐藏任务栏模式下也能用：任务栏主行是离屏的，但 ⌃ 浮层是可见窗口，
// UIA 能正常点击；点完立刻 Esc 关掉浮层，用户不会看到任务栏，只会看到目标程序自己弹出来。
if (!done && tb2) {
        bool openedByUs = false;
        if (!FindOverflowWindow() && haveRect) {
            std::vector<HWND> roots;
            CollectTrayRoots(tb2, roots);
            for (HWND r : roots) {
                if (OpenOverflowForRect(uia, r, wantRect)) { openedByUs = true; break; }
            }
            for (int i = 0; openedByUs && i < 14 && !FindOverflowWindow(); ++i) Sleep(40);
        }
        HWND ov = FindOverflowWindow();
        if (ov) {
            // 浮层打开后重新问一次真实图标矩形（隐藏图标在浮层里的位置此时才有效）
            RECT ovRect = {};
            const bool haveOvRect = FindTrayIconRectByExe(exePath, ovRect);
            std::vector<HWND> roots;
            CollectTrayRoots(ov, roots);
            for (HWND r : roots) {
                if (ClickTrayButtonInRoot(uia, r, keys, /*silent=*/true,
                                          haveOvRect ? &ovRect : (haveRect ? &wantRect : nullptr))) { done = true; break; }
            }
            if (openedByUs) CloseOverflowFlyout();
            LogLine(done ? "tray: clicked icon inside hidden-icons flyout"
                         : "tray: icon not in hidden-icons flyout either");
        }
    }
    uia->Release();
    return done;
}

// 这块窗口是不是真的「摆在屏幕上、并且没被别人压着」：
// 取客户区中心点做 WindowFromPoint，落点必须是它自己（或它的子窗口）。
// 能识破 IsWindowVisible 骗人的两种情况——窗口是空壳/透明的（屏幕上其实是后面的窗口）、
// 以及窗口明明可见却被别的窗口盖住（用户看到的就是「点了没反应、点不动」）。
static bool WindowOnScreen(HWND h)
{
    if (!h || !IsWindow(h) || !IsWindowVisible(h) || IsIconic(h)) return false;
    RECT rc = {};
    if (!GetClientRect(h, &rc)) return false;
    POINT p = { (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
    if (!ClientToScreen(h, &p)) return false;
    HWND at = WindowFromPoint(p);
    if (!at) return false;
    return at == h || GetAncestor(at, GA_ROOT) == h;
}

// 「像在 Windows 桌面上点那个托盘图标」——先把系统任务栏短暂放出来，再用 UIA 点程序自己的
// 托盘图标，点完立刻藏回去。
// 为什么非要露任务栏：我们平时把 Shell_TrayWnd 整个 SW_HIDE 掉了，被藏掉的任务栏在 UIA 里
// 连一棵树都建不出来，里面的图标按钮自然就找不到（以前这条路一直失败，就是这个原因）。
// 值不值得：这是唯一和「在 Windows 里点图标」完全一致的路径——动作由程序自己的托盘回调处理，
// 它想怎么显示窗口就怎么显示。实测微信走这条路是原有的已登录界面（不会弹新登录窗），
// 网易UU远程走这条路界面完整可操作（外部 ShowWindow 唤出来只是一块白板）。
static bool InvokeTrayIconViaTaskbar(const std::wstring& exeLow)
{
    if (exeLow.empty()) return false;

    // 任务栏本来就没被藏（用户选了 Windows 那套桌面）：什么都不用动，直接找到图标点一下。
    if (!g_taskbarHidden) {
        const bool ok = InvokeTrayIconOfApp(exeLow, false);
        LogLine(ok ? "tray: real tray icon clicked" : "tray: real tray icon not found");
        return ok;
    }

    // 平时任务栏是 SW_HIDE 掉的，但被藏起来的窗口在 UIA 里连树都没有，找不到图标按钮。
    // 这里改成「静默露出」：把它显示出来，但立刻压到 z 序最底下——被桌面壁纸整片盖住，
    // 屏幕上一点变化都没有（不再有那种任务栏一闪而过），而 UIA 树是完整的，
    // 直接对图标做 Invoke 就行，连鼠标都不用动。
    // 平时任务栏是 SW_HIDE 掉的，被藏起来的窗口在 UIA 里连树都没有，找不到图标按钮，
    // 所以只能把它露出来一下。这是「任务栏闪一下」的唯一来源，因此只在
    // 「自己显示窗口」失败以后才走到这里（见 ForceForeground）。
    RefreshTaskbarCache();
    HWND tray = FindTaskbar();
    if (g_wnd) KillTimer(g_wnd, 4);                 // 别让看门狗中途又把它藏回去
    // 注意：这里不能走 ApplyTaskbar(false)——那会恢复 ABM_SETSTATE 并让任务栏滑回屏幕。
    // 任务栏此时仍是 ABS_AUTOHIDE 状态，SW_SHOWNA 只把窗口标记为可见、建出 UIA 树，
    // Explorer 的自动隐藏位置让它继续停在屏幕下沿之外（实测图标 rect y=1102，屏幕高 1080），
    // 屏幕上不会闪任务栏；也绝不能把它 SetWindowPos 成 HWND_BOTTOM（会触发任务栏置顶守护逻辑）。
    if (tray) {
        ShowWindow(tray, SW_SHOWNA);
        ShowWindowAsync(tray, SW_SHOWNA);
    }
    for (HWND tb = FindTaskbar(); tb && !IsWindowVisible(tb); tb = FindTaskbar()) Sleep(30);
    Sleep(110);                                     // 等 XAML 把图标按钮建出来

    // 矩形匹配：上面刚把任务栏显示出来，图标坐标就是当前真实坐标。
// silent=true——此刻任务栏是压在壁纸底下（HWND_BOTTOM）看不见的，不能发真实鼠标点击，
// 只对按钮做 UIA Invoke（程序自己的托盘回调）。隐藏图标浮层交给后面的 Reveal 兜底。
    const bool ok = InvokeTrayIconOfApp(exeLow, /*silent=*/true);

    // 重新藏回去，并恢复 macOS 桌面的自动隐藏状态
    ApplyTaskbar(true);
    if (g_wnd) SetTimer(g_wnd, 4, 150, nullptr);
    LogLine(ok ? "tray: real tray icon clicked" : "tray: real tray icon not found");
    return ok;
}

// macOS 模式下任务栏是 ABS_AUTOHIDE 自动收起的：收着的时候它的 UIA 子树是空的（里面
// 一个托盘按钮都没有）。但光标一贴屏幕底边，explorer 会把它滑出来，这时 UIA 树才完整。
// 所以：光标临时贴底边 → 等任务栏滑出 → 用 UIA 点程序自己的托盘图标 → 光标放回原处
// （光标一离开，任务栏自己收回去）。真正干活的仍然是程序自己的托盘回调——
// 外部 ShowWindow 会把微信/Tauri 这类程序唤成「空壳」（框在、界面不响应）。
static bool InvokeTrayIconRevealTaskbar(const std::wstring& exeLow)
{
    if (exeLow.empty()) return false;
    HWND tb = FindTaskbar();
    if (!tb) return false;
    POINT oldCur = { 0, 0 };
    GetCursorPos(&oldCur);
    MONITORINFO mi = { sizeof(MONITORINFO) };
    if (!GetMonitorInfoW(MonitorFromWindow(tb, MONITOR_DEFAULTTOPRIMARY), &mi)) return false;
    const LONG midX  = (mi.rcMonitor.left + mi.rcMonitor.right) / 2;
    const LONG edgeY = mi.rcMonitor.bottom - 1;
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
        // 每次重试前都把光标贴回底边，任务栏才会滑出来/保持露着
        // （上一次操作后任务栏可能正滑到一半，rect 看着还在屏内其实已经收走，UIA 树是空的）
        SetCursorPos(midX, edgeY);
        RECT tr = {};
        bool up = false;
        for (int i = 0; i < 30 && !up; ++i) {
            Sleep(25);
            up = GetWindowRect(tb, &tr) && tr.top < mi.rcMonitor.bottom - 30;
        }
        if (!up) continue;
        Sleep(80);                                    // 等 XAML 把托盘按钮建出来
        ok = InvokeTrayIconOfApp(exeLow, false);
    }
    SetCursorPos(oldCur.x, oldCur.y);
    LogLine(ok ? "tray: own tray icon clicked (taskbar briefly revealed)"
               : "tray: own tray icon not found even after revealing taskbar");
    return ok;
}

// 把目标窗口显示出来并切到前台。
// 注意：以前这里用 AttachThreadInput 把「没有消息循环的后台线程」并进前台线程的输入队列，
// 再调 SetForegroundWindow——这种被并进去却不泵消息的线程会让对方在同步输入状态时一直等，
// 表现就是「点开的软件假死、点什么都没反应」。所以这里彻底不并输入队列：
// ShowWindowAsync 不阻塞；SetForegroundWindow 不成再用 SwitchToThisWindow（任务栏切换同款接口）。
void ForceForeground(HWND h)
{
    if (!h || !IsWindow(h)) return;
    if (IsHungAppWindow(h)) {
        LogLine("tray: target not responding, skip");
        return;
    }
    // 三种形态分开对待，别再一股脑做空板检测——
    // 普通最小化的窗口渲染表面是活的（SC_MINIMIZE→SC_RESTORE 从不出问题），
    // 对它做像素检测、判断成「空板」再重启，只会让用户觉得点了半天没反应、窗口还莫名消失。
    const bool parked = !IsIconic(h) && WindowParkedOffscreen(h);
    const bool hidden = !IsWindowVisible(h) || parked;
    if (hidden) {
        // 关到托盘的程序：主窗口其实还在，只是被藏起来了（微信/QQ/豆包/UU 都是这样）。
        //
        // 第一选择是「点它在 Windows 真托盘里的那个图标」，也就是用户在桌面上点图标的同一件事。
        // 为什么不能先自己 ShowWindow：Qt 程序被外部显示后，窗口是「壳」——框和旧画面都在，
        // 但它不认这是自己显示的，鼠标点进去没反应、标题栏 ✕ 也关不掉，用户看到的就是「假死」。
        // 走它自己的托盘回调，窗口才真正可用（微信还是原来那个已登录实例，不会冒登录窗）。
        const std::wstring exeLow = ExeOfWindow(h);

        // 第一选择：走程序自己的托盘图标。
        // 绝不能先自己 ShowWindow：外部把隐藏窗口改成 visible，Qt / Tauri(WebView2) 程序并不认这是
        // 自己显示的——画面是旧帧或整块白板，点进去没反应（用户说的「只打开一个壳、不能操作」）。
        //   · Windows 桌面：任务栏本来就可见，UIA 直接就是完整的，点图标即可；
        //   · macOS 桌面：任务栏被自动收起，先临时把光标贴底边让它滑出来，UIA 点完再把光标放回去。
        bool viaTray = false;
        auto waitShownByTray = [&](const char* okTag) -> bool {
            for (int i = 0; i < 28; ++i) {
                Sleep(80);
                HWND w = BestWindowByExe(exeLow);
                if (w && IsWindowVisible(w) && !IsIconic(w) && PlausibleAppWindow(w)) {
                    if (WindowParkedOffscreen(w)) EnsureWindowOnScreen(w);
                    BringToFront(w);
                    Sleep(180);
                    LogLine(WindowLooksBlank(w) ? "tray: woken via its own tray icon (still blank)"
                                                : (std::string("tray: woken via its own tray icon (") + okTag + ")").c_str());
                    return true;
                }
            }
            return false;
        };
        if (!exeLow.empty() && !IsSystemHostExe(exeLow)) {
            // 第一选择：走程序自己的托盘图标（真实通知区按钮，UIA Invoke）。
            // macOS 桌面下任务栏被隐藏，UIA 树为空——先把任务栏以「不可见方式」短暂显示出来
            // （HWND_BOTTOM 压在壁纸下，不闪屏）建出 UIA 树，按注册表真实图标矩形找到按钮再 Invoke。
            viaTray = g_taskbarHidden ? InvokeTrayIconViaTaskbar(exeLow)
                                      : InvokeTrayIconOfApp(exeLow, /*silent=*/false);
        }
        if (viaTray) {
            if (waitShownByTray("ok")) return;
            // 托盘回调已经成功送达：程序可能只是弹了自己的菜单/状态面板（macOS 状态项的语义），
            // 或窗口显示得较慢。绝不能再自己 ShowWindow/ShellExecute——那正是白板、假死的来源。
            LogLine("tray: own tray icon clicked (no main window; handled by app)");
            return;
        }

        // 第二选择（仅 macOS 隐藏任务栏）：上面静默 UIA 没点到（图标在 ⌃ 隐藏图标浮层里）时，
        // 临时把光标贴到屏幕底边/点开浮层，让 Explorer 建出按钮再 Invoke。
        if (!viaTray && g_taskbarHidden && !exeLow.empty() && !IsSystemHostExe(exeLow)) {
            if (InvokeTrayIconRevealTaskbar(exeLow)) {
                if (waitShownByTray("revealed")) return;
                LogLine("tray: own tray icon clicked via reveal (no main window; handled by app)");
                return;
            }
        }

        // 第三选择：自把窗口显示回来（任务栏全程不动）。
        // 只给注册表里找不到托盘图标的老程序兜底；对 Qt/Tauri 可能只得到旧画面/白板，
        // 所以必须排在真实托盘回调之后。
        if (!IsTrayMessageWindow(h)) {
            ShowWindowAsync(h, SW_SHOWNORMAL);
            PostMessageW(h, WM_SYSCOMMAND, SC_RESTORE, 0);
            bool back = false;
            for (int i = 0; i < 24; ++i) {
                Sleep(50);
                if (IsWindowVisible(h) && !IsIconic(h) && PlausibleAppWindow(h)) { back = true; break; }
            }
            if (back) {
                BringToFront(h);
                Sleep(160);
                if (WindowLooksBlank(h)) {                 // 框回来了但内容没画：逼它重画一次
                    NudgeRepaint(h);
                    Sleep(360);
                    LogLine(WindowLooksBlank(h) ? "tray: restored, still blank after nudge"
                                                : "tray: restored, blank fixed by nudge");
                } else {
                    LogLine("tray: restored directly (no taskbar reveal)");
                }
                return;
            }
            LogLine("tray: direct restore failed -> tray icon");
        }

        // 真实托盘图标这条路前面已经试过（静默 UIA + 光标露出/隐藏图标浮层），
        // 这里不再把任务栏整条顶到最前重试（会闪任务栏，也解决不了空名按钮）。
        // 窗口死活显示不出来：只有程序当前没在跑，才按「双击桌面图标」那样把它启动起来。
        // 已经在跑却找不到可用窗口时，重启只会换来一个登录界面/第二个实例，不如什么都不做。
        const std::wstring exe = ExeOfWindow(h);
        if (!exe.empty() && !IsExeRunning(exe)) {
            SHELLEXECUTEINFOW sei = { sizeof(sei) };
            sei.fMask  = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | SEE_MASK_NO_CONSOLE;
            sei.lpVerb = L"open";
            sei.lpFile = exe.c_str();
            sei.nShow  = SW_SHOWNORMAL;
            const BOOL launched = ShellExecuteExW(&sei);
            LogLine(launched ? "tray: hidden app not shown -> launch exe" : "tray: hidden app -> shell exec failed");
            for (int i = 0; i < 20; ++i) {
                Sleep(150);
                HWND w = BestWindowByExe(exe);
                if (w && IsWindowVisible(w) && !IsIconic(w) && PlausibleAppWindow(w)) {
                    char b[200];
                    sprintf(b, "tray: launched window=%p -> front", (void*)w);
                    LogLine(b);
                    BringToFront(w);
                    return;
                }
            }
        } else {
            LogLine("tray: hidden window not restorable, app running -> give up (no relaunch)");
        }
        return;
    }
    if (IsIconic(h)) {
        // 最小化窗口：SC_RESTORE 是任务栏按钮同款的还原动作。
        // 有的程序（Acrobat 这类重程序）要 1 秒以上才真的还原回来，
        // 等太短就会「请求发出去了、窗口还没回来」，用户看到的是点了没反应。
        PostMessageW(h, WM_SYSCOMMAND, SC_RESTORE, 0);
        for (int i = 0; i < 32; ++i) {
            Sleep(50);
            if (!IsIconic(h)) break;
        }
        if (IsIconic(h)) {                       // 还没回来就再推一次，用异步版避免卡住
            ShowWindowAsync(h, SW_RESTORE);
            for (int i = 0; i < 20; ++i) {
                Sleep(50);
                if (!IsIconic(h)) break;
            }
        }
        BringToFront(h);
        return;
    }
    // 本来就摆在屏幕上：抬到最前就够了。
    // 这里绝不做「空板 → 重启程序」：窗口刚被抬到前面时屏幕采样经常还是上一帧（白/灰），
    // 误判一次就会把用户正常的窗口藏起来重启，用户看到的是「点了没反应、窗口还乱跳」。
    BringToFront(h);
    if (!WindowOnScreen(h)) { Sleep(120); BringToFront(h); }
}

// 把通知区图标换算成「该切过去的那个窗口」
// 这个隐藏窗口像不像「关到托盘的真主窗口」（带标题、不是工具窗、尺寸正常）。
// 托盘消息窗口通常很小或者没有标题，不能把它 ShowWindow 出来（会冒出一个空窗口）。
bool LooksLikeMainWindow(HWND h)
{
    if (!h || !IsWindow(h)) return false;
    if (IsTrayMessageWindow(h)) return false;
    if (GetWindowTextLengthW(h) <= 0) return false;
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return false;
    if (GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD) return false;
    RECT r = {};
    if (!NormalWindowRect(h, &r)) return false;
    return (r.right - r.left) >= 220 && (r.bottom - r.top) >= 160;
}

// 同一个 exe 的所有窗口里挑「最像主窗口」的：
// 新版微信 / 浏览器 / Electron 是多进程架构，托盘图标所在的消息窗口常常属于渲染/辅助进程，
// 主窗口在另一个同路径 exe 的进程里——只按 pid 找会找不到，然后去 ShellExecute 第二个微信就弹错。
struct MainScan {
    DWORD pid = 0;
    std::wstring exeLow;
    bool matchExe = false;
    HWND visBest = nullptr; LONG visArea = -1;
    HWND hidBest = nullptr; LONG hidArea = -1;
};

static bool ScanConsider(HWND h, MainScan& c)
{
    if (!IsWindow(h)) return true;
    if (GetWindow(h, GW_OWNER)) return true;
    if (GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD) return true;
    if (GetWindowTextLengthW(h) <= 0) return true;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    bool hit = (c.pid && pid == c.pid);
    if (!hit && c.matchExe && !c.exeLow.empty()) {
        std::wstring e = ExeOfWindow(h);
        for (wchar_t& ch : e) ch = (wchar_t)towlower(ch);
        hit = (e == c.exeLow);
    }
    if (!hit) return true;

    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return true;
    wchar_t cls[128] = {}, title[256] = {};
    GetClassNameW(h, cls, 128);
    GetWindowTextW(h, title, 256);
    if (IsSystemUiTitle(title)) return true;
    std::wstring lc = cls;
    for (wchar_t& ch : lc) ch = (wchar_t)towlower(ch);
    if (lc.find(L"tray") != std::wstring::npos || lc.find(L"notify") != std::wstring::npos ||
        lc.find(L"tooltip") != std::wstring::npos || lc.find(L"ime") != std::wstring::npos)
        return true;

    RECT r = {};
    if (!NormalWindowRect(h, &r)) return true;
    const LONG w = r.right - r.left, hh = r.bottom - r.top;
    if (w < 180 || hh < 120) return true;
    const LONG area = w * hh;
    if (IsWindowVisible(h)) {
        if (area > c.visArea) { c.visArea = area; c.visBest = h; }
    } else {
        if (area > c.hidArea) { c.hidArea = area; c.hidBest = h; }
    }
    return true;
}

static HWND BestWindowByExe(const std::wstring& exe)
{
    if (exe.empty()) return nullptr;
    MainScan c;
    c.matchExe = true;
    c.exeLow = exe;
    for (wchar_t& ch : c.exeLow) ch = (wchar_t)towlower(ch);
    EnumWindows([](HWND h, LPARAM lp) -> BOOL { return ScanConsider(h, *(MainScan*)lp) ? TRUE : FALSE; },
                (LPARAM)&c);
    if (c.visBest) return c.visBest;
    return c.hidBest;
}

// 是不是「用户真的能用的窗口」：有标题、尺寸像个正常窗口。
// 用来挡掉托盘消息窗口（144x20、160x28 那种），以前它们会被当成主窗口去前置，表现就是点了没反应。
static bool PlausibleAppWindow(HWND w)
{
    if (!w || !IsWindow(w)) return false;
    if (GetWindowTextLengthW(w) <= 0) return false;
    RECT r = {};
    if (!NormalWindowRect(w, &r)) return false;
    return (r.right - r.left) >= 240 && (r.bottom - r.top) >= 160;
}

// 找到「现在就能显示出来」的窗口；找不到返回 nullptr（纯托盘程序）
HWND ResolveAppWindow(HWND h)
{
    if (!h || !IsWindow(h)) return nullptr;
    // 托盘助手（vmware-tray / HipsTray / acrotray…）自己挂的隐藏窗口是内部实现，
    // 不是用户能用的界面：不要去解析、更不要把它显示出来（会冒出一个空白白窗）。
    // 改去找它的主程序（vmware / HipsMain）已经在跑的窗口；没有就让调用方去启动主程序。
    if (IsTrayHelperExe(ExeOfWindow(h))) {
        const std::wstring helperExe = ExeOfWindow(h);
        const std::wstring mainExe = FindSiblingMainExe(helperExe);
        if (mainExe.empty()) return nullptr;
        return BestWindowByExe(mainExe);
    }
    // 关键：托盘消息窗口虽然 IsWindowVisible=1 且有标题，但它不是主窗口，
    // 直接返回会让「点微信」激活一个屏幕外的 160x28 空窗口（表现为点开是错误的）。
    if (!IsTrayMessageWindow(h) && IsWindowVisible(h) && !IsIconic(h) &&
        GetWindowTextLengthW(h) > 0) return h;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    HWND vis = VisibleMainWindowOf(pid);
    if (vis) return vis;
    if (LooksLikeMainWindow(h)) return h;         // 关到托盘但主窗口还在

    // 多进程程序（微信等）：托盘窗口所在进程里没有主窗口，按 exe 路径跨进程找
    const std::wstring exe = ExeOfWindow(h);
    if (!exe.empty()) {
        HWND other = BestWindowByExe(exe);
        if (other) return other;
    }
    return nullptr;
}

// 把这个程序所有摆在屏幕上的窗口一起收起来（微信会同时挂着主面板 + 独立聊天窗口，
// 只收其中一个，用户看到的就是「点了收不掉」）
static int MinimizeAllWindowsOfExe(const std::wstring& exeLow)
{
    struct Ctx { const std::wstring* exe; int n; };
    Ctx c = { &exeLow, 0 };
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        if (!IsWindowVisible(w) || IsIconic(w)) return TRUE;
        if (GetWindowLongPtrW(w, GWL_STYLE) & WS_CHILD) return TRUE;
        std::wstring e = ExeOfWindow(w);
        for (wchar_t& ch : e) ch = (wchar_t)towlower(ch);
        if (!e.empty() && e == *c->exe) {
            ShowWindowAsync(w, SW_MINIMIZE);
            ++c->n;
        }
        return TRUE;
    }, (LPARAM)&c);
    return c.n;
}

void ActivateAppWindow(HWND h, const std::wstring& keyIn)
{
    // 菜单栏现在只列「真实托盘图标」（EnsureTrayAppsBody 用 Shell_NotifyIconGetRect 验证过活着），
    // 所以点击只做一件事：走程序自己的托盘回调，和用户在 Windows 任务栏里点它完全一致。
    // 不再用外部 ShowWindow / ShellExecute 拉主窗口——那正是白屏、假死的来源（Muelle 同款做法）。
    if (!keyIn.empty()) {
        std::wstring exeLow = keyIn;
        for (wchar_t& c : exeLow) c = (wchar_t)towlower(c);
        AllowSetForegroundWindow(ASFW_ANY);
        LogLine(g_taskbarHidden ? "tray: invoke real tray icon (mac bar)"
                                : "tray: invoke real tray icon (mac bar, taskbar shown)");
        const bool via = g_taskbarHidden ? InvokeTrayIconViaTaskbar(exeLow)
                                         : InvokeTrayIconOfApp(exeLow, false);
        char b[160];
        sprintf(b, "tray: real tray callback %s", via ? "ok" : "failed");
        LogLine(b);
        return;
    }
    // 上一次「我们刚把它叫到前面」的窗口：用来实现「再点一下收起来」
    static HWND g_lastActive = nullptr;
    static DWORD g_lastActiveTick = 0;
    // 点击时优先按「这个程序」本身来找窗口，而不是死记上次扫到的托盘句柄：
    // 程序重启过 / 托盘图标重建过，旧句柄就作废了，以前这会让点击「什么都没发生」。
    std::wstring exe = keyIn;
    if (exe.empty() && h && IsWindow(h)) exe = ExeOfWindow(h);
    for (wchar_t& c : exe) c = (wchar_t)towlower(c);
    const bool helper = IsTrayHelperExe(exe);

    // 托盘助手（vmware-tray / HipsTray / acrotray…）的窗口是内部实现，不能直接显示，
    // 一律换算成它对应的主程序再来处理。
    std::wstring work = exe;
    if (helper) {
        const std::wstring main = FindSiblingMainExe(exe);
        if (!main.empty()) work = main;
    }

    if (!work.empty() && !IsSystemHostExe(work)) {
        HWND fg = GetForegroundWindow();
        // 前台窗口是不是这个程序的？（微信这类程序同时有主面板、聊天窗口好几个顶层窗口，
        // 只比对某一个句柄会漏，必须按 exe 归属判断）
        std::wstring fgExe = fg ? ExeOfWindow(fg) : std::wstring();
        for (wchar_t& c : fgExe) c = (wchar_t)towlower(c);
        const bool appInFront = (!fgExe.empty() && fgExe == work);

        // 目标窗口：优先用「这个程序此刻摆在前面的那个窗口」，否则用它的主窗口。
        HWND target = nullptr;
        if (appInFront) {
            HWND root = GetAncestor(fg, GA_ROOT);
            if (PlausibleAppWindow(root)) target = root;
        }
        if (!target) target = BestWindowByExe(work);
        if (!target && !helper && h && IsWindow(h)) {
            HWND r = ResolveAppWindow(h);
            if (PlausibleAppWindow(r)) target = r;
        }
        if (target) {
            char b[240];
            sprintf(b, "tray: activate target=%p fg=%p inFront=%d", (void*)target, (void*)fg, (int)appInFront);
            LogLine(b);
            // 和任务栏按钮一样的规矩：这个程序已经在眼前 → 再点一下收起来；否则 → 切到前面来。
            // 「在眼前」不能只看 GetForegroundWindow：菜单栏是 WS_EX_NOACTIVATE，点它不会让本进程拿到前台，
            // 而 SetForegroundWindow 有时又会失败（窗口其实已到前面、fg 却是别人）。
            // 所以再补一条：刚刚就是我们把某个窗口叫到前面的，短时间内再点同一个图标就当「收起来」。
            const bool justShown = (g_lastActive == target) && (GetTickCount() - g_lastActiveTick < 10000);
            if (!IsIconic(target) && IsWindowVisible(target) && (appInFront || justShown)) {
                // 整个程序一起收（微信的独立聊天窗口也算在内）
                const int n = MinimizeAllWindowsOfExe(work);
                if (!n) ShowWindowAsync(target, SW_MINIMIZE);
                char b[120];
                sprintf(b, "tray: app already in front -> minimize %d window(s)", n);
                LogLine(b);
                g_lastActive = nullptr;
                return;
            }
            ForceForeground(target);
            g_lastActive = target;
            g_lastActiveTick = GetTickCount();
            sprintf(b, "tray: after fg=%p target=%p", (void*)GetForegroundWindow(), (void*)target);
            LogLine(b);
            return;
        }
    }

    // 纯托盘程序（只剩隐藏的消息窗口）：直接把程序本身拉起来，
    // 单实例的软件会自己去把已有窗口显示出来。
    if (work.empty() || IsSystemHostExe(work)) {
        LogLine("tray: no window and no exe, ignored");
        return;   // 宿主进程不能单独启动（会弹错误框）
    }
    if (helper && work == exe) { LogLine("tray: helper without main exe, ignored"); return; }
    exe = work;

    // 找不到可操作主窗口（纯托盘程序/窗口句柄被重建）：也先点它自己的真托盘图标，
    // 让程序自己把窗口叫出来；直接 ShellExecute 重启对单实例软件经常换来登录窗或无窗口（假死）。
    {
        const bool via = g_taskbarHidden ? InvokeTrayIconViaTaskbar(exe)
                                         : InvokeTrayIconOfApp(exe, false);
        if (via) {
            for (int i = 0; i < 36; ++i) {
                Sleep(90);
                HWND w = BestWindowByExe(exe);
                if (w && IsWindowVisible(w) && !IsIconic(w) && PlausibleAppWindow(w)) {
                    BringToFront(w);
                    LogLine("tray: pure-tray app woken via its own tray icon");
                    return;
                }
            }
            // 托盘回调成功了但没出现主窗口：可能只是弹了程序自己的小面板/菜单。
            // 不再 ShellExecute 重启（会出登录窗/第二实例/白板假死）。
            LogLine("tray: pure-tray tray icon clicked (no main window; handled by app)");
            return;
        }
    }

    SHELLEXECUTEINFOW sei = { sizeof(sei) };
    sei.fMask  = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | SEE_MASK_FLAG_NOERROR;
    sei.lpVerb = L"open";
    sei.lpFile = exe.c_str();
    sei.nShow  = SW_SHOWNORMAL;
    const BOOL ok = ShellExecuteExW(&sei);
    if (!ok) {
        char b[300] = {};
        char nm[260] = {};
        WideCharToMultiByte(CP_UTF8, 0, exe.c_str(), -1, nm, sizeof(nm), nullptr, nullptr);
        sprintf(b, "launch failed (%lu) %s", (unsigned long)GetLastError(), nm);
        LogLine(b);
        return;
    }
    // 启动之后再把窗口盯一会儿：单实例程序被「再启动一次」时通常只是把窗口摆出来，
    // 不会自己抢前台；这里主动把它扶到前面，避免用户看到「点了没反应」。
    for (int i = 0; i < 16; ++i) {
        Sleep(150);
        HWND w = BestWindowByExe(exe);
        if (w) {
            char b[200];
            sprintf(b, "tray: after launch found window=%p -> front", (void*)w);
            LogLine(b);
            ForceForeground(w);
            return;
        }
    }
    LogLine("tray: launch done, still no window");
}

// 右键通知区图标 → 该窗口的系统菜单（还原/最小化/关闭…），和真实托盘的手感一致
void ShowAppSystemMenu(HWND h)
{
    HWND target = ResolveAppWindow(h);
    if (!target) target = h;      // 只剩消息窗口时，至少把这个窗口的系统菜单弹出来
    HMENU m = GetSystemMenu(target, FALSE);
    if (!m) return;
    POINT pt = {};
    GetCursorPos(&pt);
    HWND host = CreatePopupHost();
    int cmd = 0;
    if (host) {
        BarMenuHostState st = { false, GetTickCount() };
        SetWindowLongPtrW(host, GWLP_USERDATA, (LONG_PTR)&st);
        SetForegroundWindow(host);
        SetTimer(host, 1, 40, nullptr);
        cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, host, nullptr);
        KillTimer(host, 1);
        PostMessageW(host, WM_NULL, 0, 0);
        DestroyWindow(host);
    }
    if (!cmd) return;
    if (cmd == SC_RESTORE || cmd == SC_MINIMIZE || cmd == SC_MAXIMIZE) {
        if (IsIconic(target) && cmd != SC_MINIMIZE) ShowWindow(target, SW_RESTORE);
    }
    PostMessageW(target, WM_SYSCOMMAND, (WPARAM)cmd, 0);
}

// ---- 通知区图标点击 / 右键：全部丢到后台线程串行执行。
// 点图标要枚举窗口找主窗口、切前台，找不到窗口时还要 ShellExecuteEx 启动程序——
// 这些（特别是 ShellExecuteEx）可能阻塞数秒；以前在主线程干这些，一点图标整个壁纸就卡死。
struct TrayJob { HWND hwnd; bool right; std::wstring key; };
std::mutex g_tjMu;
std::vector<TrayJob> g_tjQ;
HANDLE g_tjEv = nullptr;
// 正在处理的那个程序：启动/还原可能要一两秒（火绒、Acrobat 拉起 UI 就 1.3s），
// 这期间用户着急会连点好几下。以前每一下都排进队列，于是窗口刚出来就被后面那一下收起来，
// 用户看到的就是「窗口闪一下就点不动了」。现在同一个程序在处理期间直接忽略后续点击。
std::wstring g_tjBusyKey;
DWORD g_tjBusyTick = 0;

static DWORD WINAPI TrayJobWorker(LPVOID)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    for (;;) {
        TrayJob job = { nullptr, false, std::wstring() };
        bool has = false;
        {
            std::lock_guard<std::mutex> lk(g_tjMu);
            if (!g_tjQ.empty()) {
                job = g_tjQ.front();
                g_tjQ.erase(g_tjQ.begin());
                has = true;
                g_tjBusyKey = job.key;
                g_tjBusyTick = GetTickCount();
            }
        }
        if (!has) {
            WaitForSingleObject(g_tjEv, INFINITE);
            continue;
        }
        if (job.right) {
            if (job.hwnd && IsWindow(job.hwnd)) ShowAppSystemMenu(job.hwnd);
        } else {
            // 托盘句柄可能已经作废（程序重启过），所以不再因为「句柄无效」就丢掉这次点击：
            // 交给 ActivateAppWindow 按 exe 路径重新找窗口。
            const HWND tgt = (job.hwnd && IsWindow(job.hwnd)) ? ResolveAppWindow(job.hwnd) : nullptr;
            char b[220];
            sprintf(b, "tray click hwnd=%p vis=%d -> target=%p (key resolved)",
                    (void*)job.hwnd, (int)(job.hwnd && IsWindowVisible(job.hwnd) != FALSE), (void*)tgt);
            LogLine(b);
            std::wstring key = job.key;
            if (key.empty() && job.hwnd && IsWindow(job.hwnd)) key = ExeOfWindow(job.hwnd);
            ActivateAppWindow(job.hwnd, key);
        }
        {
            std::lock_guard<std::mutex> lk(g_tjMu);
            if (g_tjBusyKey == job.key) g_tjBusyKey.clear();
        }
    }
    CoUninitialize();
    return 0;
}

static void PostTrayJob(HWND h, bool right, const std::wstring& key = std::wstring())
{
    std::lock_guard<std::mutex> lk(g_tjMu);
    if (!g_tjEv) {
        HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!ev) return;
        HANDLE th = CreateThread(nullptr, 0, TrayJobWorker, nullptr, 0, nullptr);
        if (!th) { CloseHandle(ev); return; }
        CloseHandle(th);
        g_tjEv = ev;
    }
    if (!right && !key.empty() && key == g_tjBusyKey && (GetTickCount() - g_tjBusyTick) < 5000) {
        LogLine("tray: same app busy, click ignored");
        return;
    }
    if (g_tjQ.size() >= 16) return;
    g_tjQ.push_back(TrayJob{ h, right, key });
    SetEvent(g_tjEv);
}

// ---- 通知区图标点击：照标准托盘程序的写法，全部走窗口消息
// 标准托盘程序的结构就是：一个隐藏的消息窗口 + Shell_NotifyIcon(uCallbackMessage)，点击到了就是
// 一条 TRAY_MSG（wParam=图标 ID，lParam=WM_LBUTTONUP/WM_RBUTTONUP），窗口过程里决定显示窗口还是弹菜单。
// 以前我们是在菜单栏窗口（WS_EX_NOACTIVATE 的顶置分层窗）的 WM_LBUTTONDOWN 里直接往下做——
// 找窗口、ShowWindow、取像素判空板，随便哪一步慢一点，菜单栏就"假死"：图标还在画，点什么都没反应。
// 现在菜单栏只把点击变成一条消息 PostMessage 出去就返回，处理都在这个专用消息窗口里做，
// 慢活（跨进程找窗口、切前台）照旧丢给后台线程。
#define TRAY_MSG (WM_USER + 100)
static HWND g_trayMsgWnd = nullptr;

static LRESULT CALLBACK TrayMsgProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == TRAY_MSG) {
        const int k = (int)wp;
        if (k < 0 || k >= kTrayMax) return 0;
        // 用「绘制那一刻」记录下来的程序（自动排列后位置会变，不能按实时下标取）
        const std::wstring key = g_trayHitKey[k];
        const HWND hwnd = g_trayHitHwnd[k];
        if (lp == WM_RBUTTONUP) {
            // 右键：和真实托盘一样弹窗口的系统菜单。
            // 必须在有消息循环的线程里做（TrackPopupMenu 要泵消息），所以放在这里而不是后台线程。
            if (!key.empty() && hwnd && IsWindow(hwnd)) {
                ShowAppSystemMenu(hwnd);
            } else if (!key.empty()) {
                HWND w = BestWindowByExe(key);
                if (w) ShowAppSystemMenu(w);
            }
            return 0;
        }
        {
            char b[200];
            sprintf(b, "tray: TRAY_MSG pos=%d hwnd=%p key=%d", k, (void*)hwnd, (int)!key.empty());
            LogLine(b);
        }
        // 左键：句柄失效也能靠 key（exe 路径）重新找回窗口，不会"点了没反应"
        // 同一个图标的连击去抖：鼠标按下/抬起或用户手抖会送进来两次，
        // 第一次把程序叫出来、第二次又把它收起来，看起来就是"点了闪一下又没了"。
        static std::wstring s_lastKey;
        static DWORD s_lastTick = 0;
        const DWORD nowTick = GetTickCount();
        if (!key.empty() && key == s_lastKey && s_lastTick && nowTick - s_lastTick < 400) return 0;
        s_lastKey = key;
        s_lastTick = nowTick;
        if (!key.empty() || (hwnd && IsWindow(hwnd)))
            PostTrayJob((hwnd && IsWindow(hwnd)) ? hwnd : nullptr, false, key);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// 创建（一次）这个专用消息窗口。用 HWND_MESSAGE 做父窗口：它不可见、不在任务栏、不参与 Z 序，
// 纯粹收消息用，正好符合"托盘回调窗口"的用途。
static bool EnsureTrayMsgWindow()
{
    if (g_trayMsgWnd && IsWindow(g_trayMsgWnd)) return true;
    static bool registered = false;
    HINSTANCE inst = g_inst ? g_inst : GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = TrayMsgProc;
        wc.hInstance     = inst;
        wc.lpszClassName = L"3AWallPaperTrayMsg";
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        registered = RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }
    if (!registered) return false;
    g_trayMsgWnd = CreateWindowExW(0, L"3AWallPaperTrayMsg", L"3A TrayMsg", 0,
                                   0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
    if (g_trayMsgWnd) LogLine("tray: message window ready");
    return g_trayMsgWnd != nullptr;
}

// 菜单栏 → 托盘消息窗口：只发消息，立刻返回，绝不在这里做任何可能阻塞的事
static void PostTrayClick(int slot, UINT mouseMsg)
{
    if (!EnsureTrayMsgWindow()) return;
    PostMessageW(g_trayMsgWnd, TRAY_MSG, (WPARAM)slot, (LPARAM)mouseMsg);
}

// 调试用：把菜单栏当前画面存成 BMP（--shot-bar 自检，不影响正常使用）
std::wstring g_shotPath;

void SaveBarBMP(const BYTE* bits, int w, int h, const std::wstring& path)
{
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    const int row = w * 4;
    BITMAPFILEHEADER fh = {};
    BITMAPINFOHEADER ih = {};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + (DWORD)row * (DWORD)h;
    ih.biSize = sizeof(ih);
    ih.biWidth = w;
    ih.biHeight = h;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biCompression = BI_RGB;
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    std::vector<BYTE> line((size_t)row);
    for (int y = h - 1; y >= 0; --y) {                 // BMP 自下而上
        const BYTE* src = bits + (size_t)y * (size_t)row;
        for (int x = 0; x < w; ++x) {
            const BYTE a = src[x * 4 + 3];
            // 分层窗口里是预乘色，存图时还原成直通 alpha 才好看
            const float k = a ? 255.0f / (float)a : 0.0f;
            for (int c = 0; c < 3; ++c) {
                float v = (float)src[x * 4 + c] * k;
                if (v > 255.0f) v = 255.0f;
                line[(size_t)x * 4 + c] = (BYTE)v;
            }
            line[(size_t)x * 4 + 3] = a;
        }
        fwrite(line.data(), line.size(), 1, f);
    }
    fclose(f);
}

void PaintBar(HWND hwnd)
{
    EnsureFonts();
    const int w = g_w;
    const int h = kBarH;

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = w;
    bmi.bmiHeader.biHeight      = -h;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) { ReleaseDC(nullptr, screen); DeleteDC(mem); return; }
    HGDIOBJ oldBmp = SelectObject(mem, dib);

    // 现代 macOS：黑底 + 白色内容遮罩，最后按亮度换成深色毛玻璃 + 白色文字/图标。
    RECT rc = { 0, 0, w, h };
    HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
    FillRect(mem, &rc, black);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(255, 255, 255));

    // 悬停高亮：macOS 里鼠标划过的菜单项会有一枚浅色圆角胶囊。
    // 用上一帧的命中矩形先画，再画内容盖在上面；一帧延迟肉眼不可见，位置稳定。
    HBRUSH hiBrush = CreateSolidBrush(RGB(66, 68, 72));
    if (g_hoverHit >= 0 && g_hoverHit < g_hitCount) {
        const Hit& hi = g_hits[g_hoverHit];
        HGDIOBJ ob = SelectObject(mem, hiBrush);
        HGDIOBJ op = SelectObject(mem, GetStockObject(NULL_PEN));
        RoundRect(mem, hi.x, 1, hi.x + hi.w, h - 1, 7, 7);
        SelectObject(mem, ob);
        SelectObject(mem, op);
    }

    g_hitCount = 0;

    int x = 14;

    // 苹果标（标准 Apple 剪影：果身 + 右侧咬痕 + 顶部叶子，全白）。
    // 用矢量轮廓点直接填充，不再拼椭圆，缩小到 15×18 也是干净的苹果形状。
    {
        static const short kAppleBody[][2] = { {836,528}, {837,508}, {840,489}, {844,471}, {850,453}, {859,436}, {869,420}, {881,405}, {895,390}, {910,376}, {928,363}, {948,351}, {969,339}, {956,325}, {942,311}, {927,299}, {911,288}, {893,278}, {875,269}, {856,262}, {835,255}, {814,249}, {792,245}, {768,242}, {744,240}, {720,239}, {696,241}, {673,244}, {649,249}, {627,254}, {605,260}, {585,266}, {566,272}, {548,278}, {533,282}, {520,285}, {509,286}, {498,285}, {485,283}, {470,279}, {454,274}, {437,269}, {419,264}, {401,258}, {381,253}, {362,249}, {343,245}, {324,243}, {306,242}, {269,244}, {232,251}, {195,261}, {161,276}, {128,294}, {97,317}, {70,344}, {46,375}, {27,409}, {12,449}, {3,492}, {0,539}, {0,557}, {2,575}, {3,592}, {6,610}, {10,628}, {14,647}, {19,665}, {24,683}, {31,702}, {38,720}, {49,743}, {62,770}, {79,799}, {99,830}, {121,861}, {145,892}, {172,921}, {200,947}, {229,969}, {260,986}, {291,997}, {323,1000}, {339,999}, {355,997}, {371,993}, {386,989}, {401,984}, {416,980}, {432,975}, {448,970}, {466,966}, {484,963}, {503,961}, {524,960}, {545,961}, {564,963}, {581,966}, {598,970}, {614,975}, {630,980}, {645,985}, {660,990}, {676,994}, {692,997}, {709,999}, {727,1000}, {759,996}, {790,985}, {820,969}, {848,949}, {875,924}, {900,897}, {923,868}, {944,839}, {962,810}, {978,782}, {990,756}, {1000,734}, {960,715}, {928,695}, {901,673}, {881,651}, {865,629}, {853,607}, {845,587}, {840,568}, {837,553}, {836,540}, {836,532} };
        static const short kAppleLeaf[][2] = { {686,162}, {702,144}, {716,126}, {727,109}, {735,93}, {741,77}, {746,63}, {748,49}, {750,36}, {751,25}, {751,15}, {750,7}, {749,0}, {733,1}, {717,4}, {700,8}, {684,12}, {667,18}, {651,25}, {635,32}, {620,40}, {606,49}, {593,58}, {580,68}, {569,78}, {558,89}, {547,101}, {538,113}, {529,125}, {522,138}, {515,152}, {510,165}, {506,179}, {503,194}, {501,208}, {500,223}, {501,238}, {518,239}, {535,238}, {552,236}, {568,232}, {584,227}, {600,221}, {615,214}, {630,205}, {645,196}, {659,186}, {672,174}, {686,162} };
        HBRUSH wb = CreateSolidBrush(RGB(255, 255, 255));
        HGDIOBJ ob = SelectObject(mem, wb);
        HGDIOBJ op = SelectObject(mem, GetStockObject(NULL_PEN));
        auto fillShape = [&](const short (*pts)[2], int count) {
            std::vector<POINT> poly((size_t)count);
            for (int i = 0; i < count; ++i) {
                poly[(size_t)i].x = x + 3 + (LONG)((pts[i][0] * 15 + 500) / 1000);
                poly[(size_t)i].y = 3 + (LONG)((pts[i][1] * 18 + 500) / 1000);
            }
            Polygon(mem, poly.data(), count);
        };
        fillShape(kAppleBody, (int)(sizeof(kAppleBody) / sizeof(kAppleBody[0])));
        fillShape(kAppleLeaf, (int)(sizeof(kAppleLeaf) / sizeof(kAppleLeaf[0])));
        SelectObject(mem, ob);
        SelectObject(mem, op);
        DeleteObject(wb);
        g_hits[g_hitCount++] = { x - 5, 22, MK_APPLE };
        x += 26;
    }

    // 菜单项：先量位置、登记命中，再画高亮与文字。
    struct Item { const wchar_t* text; HFONT font; int action; int pad; };
    const Item items[] = {
        { L"访达", g_fontBold, MK_APP,    16 },
        { L"文件", g_font,     MK_FILE,   15 },
        { L"编辑", g_font,     MK_EDIT,   15 },
        { L"显示", g_font,     MK_VIEW,   15 },
        { L"前往", g_font,     MK_GO,     13 },
        { L"窗口", g_font,     MK_WINDOW, 15 },
        { L"帮助", g_font,     MK_HELP,   15 },
        { L"壁纸", g_font,     MK_WALLPAPER, 15 },
    };
    struct Measured { int hx, hw, tx; SIZE sz; const Item* it; };
    Measured meas[8] = {};
    int cursor = x;
    for (int i = 0; i < 8; ++i) {
        HGDIOBJ of = SelectObject(mem, items[i].font);
        SIZE sz = {};
        GetTextExtentPoint32W(mem, items[i].text, (int)wcslen(items[i].text), &sz);
        SelectObject(mem, of);
        meas[i] = { cursor - 5, sz.cx + 10, cursor, sz, &items[i] };
        g_hits[g_hitCount++] = { meas[i].hx, meas[i].hw, items[i].action };
        cursor += sz.cx + items[i].pad;
    }

    // 文字
    for (int i = 0; i < 8; ++i) {
        const Measured& m = meas[i];
        HGDIOBJ of = SelectObject(mem, m.it->font);
        TextOutW(mem, m.tx, (h - m.sz.cy) / 2, m.it->text, (int)wcslen(m.it->text));
        SelectObject(mem, of);
    }
    x = cursor;

    // 右侧：时间 + 状态图标（从右向左排布）
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    static const wchar_t* kWeek[] = { L"周日", L"周一", L"周二", L"周三", L"周四", L"周五", L"周六" };
    const int hour12 = (st.wHour % 12 == 0) ? 12 : (st.wHour % 12);
    wchar_t timeBuf[96] = {};
    swprintf(timeBuf, 96, L"%d月%d日 %ls  %d:%02d %ls",
             st.wMonth, st.wDay, kWeek[st.wDayOfWeek % 7],
             hour12, st.wMinute, st.wHour < 12 ? L"上午" : L"下午");

    HGDIOBJ of = SelectObject(mem, g_font);
    SIZE ts = {};
    GetTextExtentPoint32W(mem, timeBuf, (int)wcslen(timeBuf), &ts);
    // 右侧那排图标锚定在「最宽时间文字」的左边：时间从 9:26 变成 10:26 时字数变了，
    // 如果按实际宽度排，整排图标会左右跳，用户按记忆点就会点到隔壁软件。
    SIZE tws = {};
    {
        const wchar_t* widest = L"12月30日 周三  12:59 下午";
        GetTextExtentPoint32W(mem, widest, (int)wcslen(widest), &tws);
    }
    const int timeAnchorX = w - 16 - (ts.cx > tws.cx ? ts.cx : tws.cx);
    const int timeX = w - 16 - ts.cx;
    TextOutW(mem, timeX, (h - ts.cy) / 2, timeBuf, (int)wcslen(timeBuf));
    SelectObject(mem, of);
    g_hits[g_hitCount++] = { timeX - 4, ts.cx + 8, MK_TIME };   // 时间可点开日期设置

    HBRUSH wb = CreateSolidBrush(RGB(255, 255, 255));
    HPEN   wp = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    HGDIOBJ owb = SelectObject(mem, wb);
    HGDIOBJ owpen = SelectObject(mem, wp);
    HGDIOBJ onb = SelectObject(mem, GetStockObject(NULL_BRUSH));

    int rx = timeAnchorX - 18;   // 放大镜（聚焦搜索）
    {
        const int gx = rx - 8, gy = h / 2 - 1;
        Ellipse(mem, gx - 4, gy - 4, gx + 3, gy + 3);
        MoveToEx(mem, gx + 2, gy + 2, nullptr);
        LineTo(mem, gx + 7, gy + 7);
        g_hits[g_hitCount++] = { gx - 7, 18, MK_SPOTLIGHT };
        rx = gx - 12;
    }
    int bx = rx - 4;       // 电池
    {
        const int by = h / 2 - 5;
        Rectangle(mem, bx, by, bx + 20, by + 10);
        RECT core = { bx + 2, by + 2, bx + 17, by + 8 };
        FillRect(mem, &core, wb);
        RECT tip = { bx + 21, by + 3, bx + 23, by + 7 };
        FillRect(mem, &tip, wb);
        g_hits[g_hitCount++] = { bx - 2, 27, MK_BATTERY };
        rx = bx - 16;
    }
    {                      // 无线：三段弧 + 圆点
        const float wx = (float)rx - 4.0f, wy = (float)(h / 2 + 3);
        const float radii[3] = { 3.0f, 6.0f, 9.0f };
        for (int a = 0; a < 3; ++a) {
            POINT pts[9] = {};
            for (int i = 0; i < 9; ++i) {
                const float ang = 3.66519f + (2.0944f * i / 8.0f);
                pts[i].x = (LONG)(wx + cosf(ang) * radii[a]);
                pts[i].y = (LONG)(wy + sinf(ang) * radii[a]);
            }
            Polyline(mem, pts, 9);
        }
        Ellipse(mem, (int)wx - 1, (int)wy - 1, (int)wx + 1, (int)wy + 1);
        g_hits[g_hitCount++] = { (int)wx - 12, 24, MK_WIFI };
        rx = (int)wx - 16;
    }
    {                      // 控制中心：两条滑杆 + 圆点
        const int cx = rx - 16, cy = h / 2;
        Rectangle(mem, cx, cy - 6, cx + 14, cy - 4);
        Rectangle(mem, cx, cy + 3, cx + 14, cy + 5);
        Ellipse(mem, cx + 9, cy - 7, cx + 13, cy - 3);
        Ellipse(mem, cx + 2, cy + 2, cx + 6, cy + 6);
        g_hits[g_hitCount++] = { cx - 2, 18, MK_CTRLCENTER };
    }
    int trayRight = rx;    // 通知区图标排到这里为止（小鱼图标的左边）
    {                      // 本程序状态图标：桌面+整齐格子（“整理桌面”），macOS 状态项在右上角
        const int icw = 20, ich = 15;
        const int ax = rx - 16 - 8 - icw;
        const int ay = (h - ich) / 2;
        // 先在 4 倍尺寸上画，再 HALFTONE 缩下来：小图标直接 1x 绘制边缘会很毛糙。
        const int S = 4;
        HDC tdc = CreateCompatibleDC(mem);
        HBITMAP tbmp = CreateCompatibleBitmap(mem, icw * S, ich * S);
        HGDIOBJ told = SelectObject(tdc, tbmp);
        RECT allb = { 0, 0, icw * S, ich * S };
        HBRUSH bg0 = CreateSolidBrush(RGB(0, 0, 0));        // 黑 = 覆盖率 0，合成时是透明
        FillRect(tdc, &allb, bg0);
        DeleteObject(bg0);
        HBRUSH wi = CreateSolidBrush(RGB(255, 255, 255));
        HPEN wp = CreatePen(PS_SOLID, 6, RGB(255, 255, 255));   // 6/4 ≈ 1.5px 描边
        HGDIOBJ obf = SelectObject(tdc, wi);
        HGDIOBJ opn = SelectObject(tdc, wp);
        HGDIOBJ obr = SelectObject(tdc, GetStockObject(NULL_BRUSH));
        RoundRect(tdc, 4, 4, 76, 44, 10, 10);               // 屏幕外框
        SelectObject(tdc, GetStockObject(NULL_PEN));
        SelectObject(tdc, wi);                              // 实心：立柱/底座/格子里的小方块
        Rectangle(tdc, 36, 44, 44, 50);                     // 立柱
        Rectangle(tdc, 22, 50, 58, 56);                     // 底座
        for (int row = 0; row < 2; ++row) {                 // 屏幕里整齐排列的小格子
            for (int col = 0; col < 3; ++col) {
                const int x = 20 + col * 16, y = 14 + row * 12;
                Rectangle(tdc, x, y, x + 11, y + 8);
            }
        }
        SelectObject(tdc, obr);
        SelectObject(tdc, opn);
        SelectObject(tdc, obf);
        DeleteObject(wp);
        DeleteObject(wi);
        const int omode = SetStretchBltMode(mem, HALFTONE);
        SetBrushOrgEx(mem, 0, 0, nullptr);
        StretchBlt(mem, ax, ay, icw, ich, tdc, 0, 0, icw * S, ich * S, SRCCOPY);
        SetStretchBltMode(mem, omode);
        SelectObject(tdc, told);
        DeleteObject(tbmp);
        DeleteDC(tdc);
        g_hits[g_hitCount++] = { ax - 3, icw + 6, MK_APPSTATUS };
        trayRight = ax - 8;      // 通知区图标继续往左排
    }

    // 通知区（运行中的软件）图标：默认显示，彩色小图标，点一下前置该窗口。
    // 自动排列：只画当前运行中的程序，紧凑地从右（靠小鱼）往左排，不留空槽。
    g_trayCount = 0;
    for (int i = 0; i < kTrayMax; ++i) { g_trayRects[i] = RECT{ 0, 0, 0, 0 }; g_trayHitKey[i].clear(); g_trayHitHwnd[i] = nullptr; }
    if (g_trayOn) {
        EnsureTrayApps();
        int n = 0;
        for (int i = 0; i < kTrayMax; ++i) if (!g_traySlots[i].key.empty()) ++n;
        const int left = trayRight - n * kTrayStride;
        for (int i = 0; i < n; ++i) {
            const TrayItem& s = g_traySlots[i];
            const int ix = left + i * kTrayStride + (kTrayStride - kTrayIconSize) / 2;
            if (ix < cursor + 8) continue;                     // 别压到左边的菜单名
            const int iy = (h - kTrayIconSize) / 2;
            g_trayRects[i] = { ix, iy, ix + kTrayIconSize, iy + kTrayIconSize };
            g_trayHitKey[i] = s.key;
            g_trayHitHwnd[i] = s.hwnd;
            // 命中区只看位置，不看图标像素有没有取到：图标是异步取的，取慢了就不能点，
            // 用户感知就是「图标明明在那儿，点了一点反应都没有」。
            g_hits[g_hitCount++] = { ix - 2, kTrayIconSize + 4, MK_TRAY0 + i };
            ++g_trayCount;
        }
        {
            static int lastSig = 0;
            char sig[400] = {};
            for (int i = 0; i < kTrayMax; ++i) {
                char one[48];
                sprintf(one, "%d:%d:%d|", i, (int)g_traySlots[i].present,
                        (int)(!g_traySlots[i].key.empty()));
                strcat(sig, one);
            }
            int h = 0;
            for (const char* q = sig; *q; ++q) h = h * 131 + *q;
            if (h != lastSig) {
                lastSig = h;
                char b[1200];
                sprintf(b, "tray layout left=%d hits=%d [%s] slots=", left, g_hitCount, sig);
                for (int i = 0; i < kTrayMax; ++i) {
                    if (g_traySlots[i].key.empty()) continue;
                    std::wstring ex = g_traySlots[i].exe;
                    size_t sl = ex.find_last_of(L"\\/");
                    std::wstring bn = sl == std::wstring::npos ? ex : ex.substr(sl + 1);
                    char u[260] = {};
                    WideCharToMultiByte(CP_UTF8, 0, bn.c_str(), -1, u, sizeof(u), nullptr, nullptr);
                    if (strlen(b) + strlen(u) + 2 < sizeof(b)) { strcat(b, u); strcat(b, ","); }
                }
                LogLine(b);
            }
        }
    }

    SelectObject(mem, owb);
    SelectObject(mem, owpen);
    SelectObject(mem, onb);
    DeleteObject(wb);
    DeleteObject(wp);

    // 逐像素合成：白色内容覆盖率 c → 深色毛玻璃底 + 白色内容。
    // A = c + bgA*(1-c)；预乘 RGB = 255*c + bgColor*bgA*(1-c)。
    BYTE* p = (BYTE*)bits;
    const float bgA = 0.76f;
    for (int y = 0; y < h; ++y) {
        const float k = (float)y / (float)(h > 1 ? h - 1 : 1);
        const float bgR = (44.0f - 16.0f * k) / 255.0f;
        const float bgG = (45.0f - 16.0f * k) / 255.0f;
        const float bgB = (48.0f - 17.0f * k) / 255.0f;
        for (int i = 0; i < w; ++i, p += 4) {
            const int lum = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
            const float c = (float)lum / 255.0f;               // 白色内容覆盖率
            const float k1 = 1.0f - c;
            const float a = c + bgA * k1;
            p[0] = (BYTE)(255.0f * c + bgR * bgA * k1 * 255.0f);
            p[1] = (BYTE)(255.0f * c + bgG * bgA * k1 * 255.0f);
            p[2] = (BYTE)(255.0f * c + bgB * bgA * k1 * 255.0f);
            p[3] = (BYTE)(a * 255.0f);
        }
    }
    // 通知区（运行中的软件）图标：直接用原程序自带的彩色图标，不再转成灰阶白。
    // 菜单栏自带的系统图标（小鱼 / 控制中心 / 无线 / 电池）是专门画的单色字形，保持单色；
    // 运行程序的图标没有统一好看的单色版本，硬把原图变灰只会糊成一团，所以保留原色。
    // item.px 是预乘 ARGB（IconToARGB），直接按 source-over 叠在毛玻璃底上。
    for (int t = 0; t < kTrayMax; ++t) {
        const TrayItem& item = g_traySlots[t];
        const RECT& rr = g_trayRects[t];
        if (item.px.empty() || rr.right <= rr.left) continue;
        for (int y = 0; y < kTrayIconSize; ++y) {
            const int dy = rr.top + y;
            if (dy < 0 || dy >= h) continue;
            for (int x = 0; x < kTrayIconSize; ++x) {
                const int dx = rr.left + x;
                if (dx < 0 || dx >= w) continue;
                const unsigned c = item.px[(size_t)y * kTrayIconSize + (size_t)x];
                const int a = (int)((c >> 24) & 0xFFu);
                if (!a) continue;
                const float sa = (float)a / 255.0f;
                const float inv = 1.0f - sa;
                const float sb = (float)(c & 0xFFu), sg = (float)((c >> 8) & 0xFFu),
                            sr = (float)((c >> 16) & 0xFFu);
                BYTE* q = (BYTE*)bits + ((size_t)dy * (size_t)w + (size_t)dx) * 4;
                const float na = (float)a + (float)q[3] * inv;
                const float nb = sb + (float)q[0] * inv;
                const float ng = sg + (float)q[1] * inv;
                const float nr = sr + (float)q[2] * inv;
                q[0] = (BYTE)(nb > 255.0f ? 255.0f : nb);
                q[1] = (BYTE)(ng > 255.0f ? 255.0f : ng);
                q[2] = (BYTE)(nr > 255.0f ? 255.0f : nr);
                q[3] = (BYTE)(na > 255.0f ? 255.0f : na);
            }
        }
    }

    // 底边 1px 高光分隔线（深色菜单栏的玻璃下沿）
    for (int i = 0; i < w; ++i) {
        BYTE* q = (BYTE*)bits + ((size_t)(h - 1) * w + i) * 4;
        q[0] = 150; q[1] = 152; q[2] = 156; q[3] = 90;
    }

    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    POINT dst = { 0, 0 };
    SIZE sz = { w, h };
    POINT src = { 0, 0 };
    if (!g_shotPath.empty()) { SaveBarBMP((const BYTE*)bits, w, h, g_shotPath); g_shotPath.clear(); }
    UpdateLayeredWindow(hwnd, screen, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);

    SelectObject(mem, oldBmp);
    DeleteObject(hiBrush);
    DeleteObject(black);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);

    ValidateRect(hwnd, nullptr);
}

static UINT TaskbarCreatedMsg()
{
    static UINT m = RegisterWindowMessageW(L"TaskbarCreated");
    return m;
}

LRESULT CALLBACK BarProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_APP + 21) {          // 菜单线程选中的动作，投递回主线程执行
        if (g_cb) g_cb((int)wp);
        return 0;
    }
    // explorer 重启后 AppBar 注册会丢失（工作区保留也会跟着没），必须重新注册
    const UINT tc = TaskbarCreatedMsg();
    if (tc && msg == tc) {
        g_appbar = false;
        if (g_on) { AppBarRegister(hwnd); SetTimer(hwnd, 2, 900, nullptr); }
        return 0;
    }

    switch (msg) {
    case WM_PAINT:
        PaintBar(hwnd);
        return 0;

    case WM_LBUTTONDOWN: {
        const int mx = (short)LOWORD(lp);
        {
            char b[160];
            int hit = -1;
            for (int i = 0; i < g_hitCount; ++i)
                if (mx >= g_hits[i].x && mx <= g_hits[i].x + g_hits[i].w) { hit = i; break; }
            sprintf(b, "bar click mx=%d hits=%d hit=%d act=%d", mx, g_hitCount,
                    hit, hit >= 0 ? g_hits[hit].action : -999);
            LogLine(b);
        }
        for (int i = 0; i < g_hitCount; ++i) {
            if (mx >= g_hits[i].x && mx <= g_hits[i].x + g_hits[i].w) {
                const int a = g_hits[i].action;
                if (a == MK_APPSTATUS) {                 // 右上角应用图标 → 应用菜单
                    if (g_cb) g_cb(macbar::ACTION_MENU);
                    return 0;
                }
                if (a >= MK_TRAY0 && a < MK_TRAY0 + kTrayMax) {
                    const int k = a - MK_TRAY0;
                    // 不再要求缓存的句柄还有效：窗口重启过后旧句柄会失效，
                    // 以前这种情况点击被直接吞掉，看着就是「点了没反应」。
                    // 这里只发一条 TRAY_MSG 就返回，处理在专用消息窗口里（菜单栏不会卡）。
                    if (!g_trayHitKey[k].empty() || (g_trayHitHwnd[k] && IsWindow(g_trayHitHwnd[k])))
                        PostTrayClick(k, WM_LBUTTONUP);
                    return 0;
                }
                if (a >= MK_APPLE && a <= MK_SPOTLIGHT) ShowMenu(hwnd, a);
                else if (a == MK_WALLPAPER) { if (g_cb) g_cb(macbar::ACTION_WALLPAPER); }
                else if (a && g_cb) g_cb(a);
                return 0;
            }
        }
        return 0;
    }

    case WM_RBUTTONDOWN: {
        const int mx = (short)LOWORD(lp);
        for (int i = 0; i < g_hitCount; ++i) {
            const int a = g_hits[i].action;
            if (a < MK_TRAY0 || a >= MK_TRAY0 + kTrayMax) continue;
            if (mx < g_hits[i].x || mx > g_hits[i].x + g_hits[i].w) continue;
            const int k = a - MK_TRAY0;
            if (!g_trayHitKey[k].empty() || (g_trayHitHwnd[k] && IsWindow(g_trayHitHwnd[k])))
                PostTrayClick(k, WM_RBUTTONUP);   // 同样走消息：菜单在消息窗口线程里弹
            return 0;
        }
        return 0;
    }

    case WM_MOUSEMOVE: {        const int mx = (short)LOWORD(lp);
        int hit = -1;
        for (int i = 0; i < g_hitCount; ++i) {
            if (mx >= g_hits[i].x && mx <= g_hits[i].x + g_hits[i].w) { hit = i; break; }
        }
        if (hit != g_hoverHit) { g_hoverHit = hit; InvalidateRect(hwnd, nullptr, FALSE); }
        // 首次进入时开始跟踪，离开窗口后清掉高亮
        TRACKMOUSEEVENT tme = {};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;
        tme.hwndTrack = hwnd;
        TrackMouseEvent(&tme);
        return 0;
    }

    case WM_MOUSELEAVE:
        if (g_hoverHit != -1) { g_hoverHit = -1; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;

    case WM_TIMER:
        if (wp == 2) { DelayedWorkAreaFix(hwnd, (UINT_PTR)wp); return 0; }
        if (wp == 5) {                              // 诊断 + 自愈：任务栏不该消失却消失了，立刻还回去
            if (!g_on) { g_taskbarHidden = false; return 0; }   // Windows 桌面：任务栏完全归系统管，我们一律不碰（避免刷新/操作时跳动）
            HWND tb = FindTaskbar();
            if (tb) {
                const bool v = IsWindowVisible(tb) != FALSE;
                if (v != g_tbLastVisible) {
                    g_tbLastVisible = v;
                    const DWORD dt = GetTickCount() - g_tbHidByUs;
                    char b[160];
                    sprintf(b, "tray: taskbar %s (byUs=%dms ago, barOn=%d)", v ? "visible again" : "vanished",
                            (int)dt, (int)g_on);
                    LogLine(b);
                    // 我们没打算藏它，而且此刻前台不是「真全屏程序」（真全屏是游戏那种，任务栏本来就该让开）——
                    // 这种情况直接把任务栏放回来，别让用户看到它闪一下。
                    if (!v && !g_taskbarHidden && dt > 1500) {
                        HWND fg = GetForegroundWindow();
                        DWORD fpid = 0;
                        if (fg) GetWindowThreadProcessId(fg, &fpid);
                        const bool ours = (fpid == GetCurrentProcessId());
                        bool realFullscreen = false;
                        if (fg) {
                            RECT fr = {};
                            if (GetWindowRect(fg, &fr)) {
                                realFullscreen = fr.left <= 0 && fr.top <= 0 &&
                                                 fr.right  >= GetSystemMetrics(SM_CXSCREEN) &&
                                                 fr.bottom >= GetSystemMetrics(SM_CYSCREEN);
                            }
                        }
                        if (ours || !realFullscreen) {
                            RefreshTaskbarCache();
                            for (int i = 0; i < g_tbCount; ++i)
                                if (IsWindow(g_tbList[i])) ShowWindowAsync(g_tbList[i], SW_SHOW);
                            g_tbLastVisible = true;
                            LogLine("tray: taskbar re-shown (was hidden by system, we keep it)");
                        }
                    }
                }
            }
            return 0;
        }
        if (wp == 4) {                              // 看门狗：任务栏被系统重新显示出来就再藏回去
            if (g_taskbarHidden && g_on) HideTaskbars();
            return 0;
        }
        InvalidateRect(hwnd, nullptr, FALSE);   // ID 1：菜单栏时间刷新
        return 0;

    case kAppBarMsg:                            // shell 的 AppBar 通知
        if (wp == ABN_POSCHANGED) {
            // 这条通知在任务栏自己挪动时也会来。以前每来一条就 ABM_SETPOS 一次，
            // 和 shell 互相触发，任务栏会跟着抖。这里 400ms 内只处理一次。
            static DWORD s_lastReserve = 0;
            const DWORD now = GetTickCount();
            if (now - s_lastReserve > 400) { s_lastReserve = now; AppBarReserve(hwnd); }
            return 0;
        }
        if (wp == ABN_FULLSCREENAPP) {
            // shell 认为「有全屏程序」时会自己把任务栏藏起来。我们没打算藏它的时候要顶回去，
            // 不然用户点一下全屏/最大化的窗口，任务栏就闪没了。
            if (!lp && !g_taskbarHidden && g_on) {           // lParam = FALSE 表示全屏结束（仅 macOS 桌面模式才管任务栏）
                RefreshTaskbarCache();
                for (int i = 0; i < g_tbCount; ++i)
                    if (IsWindow(g_tbList[i]) && !IsWindowVisible(g_tbList[i]))
                        ShowWindowAsync(g_tbList[i], SW_SHOW);
            }
            return 0;
        }
        return 0;

    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_DESTROY:
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void CreateBarWindow()
{
    const wchar_t* kClass = L"DynamicWallpaperMacBar";
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = BarProc;
        wc.hInstance     = g_inst;
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
        registered = true;
    }

    // 隐藏宿主窗口：原生菜单挂在它上面才能正常接收命令、点外面自动关闭
    static bool menuRegistered = false;
    const wchar_t* kMenuClass = L"DynamicWallpaperMenuHost";
    if (!menuRegistered) {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = DefWindowProcW;
        wc.hInstance     = g_inst;
        wc.lpszClassName = kMenuClass;
        RegisterClassExW(&wc);
        menuRegistered = true;
    }
    g_menuHost = CreateWindowExW(0, kMenuClass, L"", WS_POPUP,
                                 0, 0, 0, 0, nullptr, nullptr, g_inst, nullptr);

    g_w = GetSystemMetrics(SM_CXSCREEN);
    g_wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
                            kClass, L"", WS_POPUP,
                            0, 0, g_w, kBarH, nullptr, nullptr, g_inst, nullptr);
    if (!g_wnd) return;

    ShowWindow(g_wnd, SW_SHOWNOACTIVATE);
    SetTimer(g_wnd, 1, 1000, nullptr);
}

} // namespace

namespace macbar {

bool Init(HINSTANCE inst, Callback cb)
{
    g_inst = inst;
    g_cb   = cb;
    LoadFlag();
    // 每次启动先把上次留在注册表里的「自动隐藏」擦掉：那是我们藏任务栏时开的，
    // 留着的话用户一开「任务栏设置」/explorer 重启，任务栏就变成自动隐藏——看着像点一下就跳一下。
    // 但先记住用户原始设置，退出时按原样还原（原本开着的自动隐藏在退出后要恢复）。
    g_origAutoHide = ReadAutoHideFlagInRegistry();
    g_origAutoHideCaptured = true;
    ClearAutoHideFlagInRegistry();
    CreateBarWindow();
    if (!g_wnd) return false;
    EnsureTrayMsgWindow();     // 托盘点击的消息窗口，早点建好，第一次点图标就不用等
    SetTimer(g_wnd, 5, 100, nullptr);   // 任务栏可见性监控（100ms 一查，被藏了立刻还回去）
    if (g_on) {
        if (g_hideTaskbar) SetTaskbarAutoHide(true);
        else               ApplyTaskbar(false);      // 保留 Windows 任务栏（默认）
        ReserveWorkArea();
        ShowWindow(g_wnd, SW_SHOWNOACTIVATE);
        SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, g_w, kBarH, SWP_NOACTIVATE);
        PaintBar(g_wnd);
        UpdateWindow(g_wnd);
    } else {
        ShowWindow(g_wnd, SW_HIDE);
        // Windows 桌面模式启动：如果任务栏被上次异常退出/隐藏玩法留在隐藏状态，先恢复显示
        HWND tray = FindTaskbar();
        if (!tray || !IsWindowVisible(tray)) ApplyTaskbar(false);
    }
    return true;
}

void Shutdown()
{
    ApplyTaskbar(false);         // 退出时一定把任务栏还回去（不改用户的选择）
    RestoreWorkArea();
    // 还原本用户启动前的任务栏自动隐藏设置（原本开着的退出后恢复自动隐藏）
    if (g_origAutoHideCaptured && g_origAutoHide) {
        HWND tb = FindTaskbar();
        if (tb) {
            APPBARDATA abd = {};
            abd.cbSize = sizeof(abd);
            abd.hWnd   = tb;
            abd.lParam = ABS_AUTOHIDE | ABS_ALWAYSONTOP;
            SHAppBarMessage(ABM_SETSTATE, &abd);
        }
        SetAutoHideFlagInRegistry(true);
    }
    g_origAutoHideCaptured = false;
    if (g_menuHost) { DestroyWindow(g_menuHost); g_menuHost = nullptr; }
    if (g_trayMsgWnd) { DestroyWindow(g_trayMsgWnd); g_trayMsgWnd = nullptr; }
    if (g_wnd) {
        KillTimer(g_wnd, 1);
        DestroyWindow(g_wnd);
        g_wnd = nullptr;
    }
    if (g_font)     { DeleteObject(g_font); g_font = nullptr; }
    if (g_fontBold) { DeleteObject(g_fontBold); g_fontBold = nullptr; }
}

void SetVisible(bool on)
{
    g_on = on;
    SaveFlag();
    if (!g_wnd) return;
    if (on) {
        if (g_hideTaskbar) SetTaskbarAutoHide(true);
        else               ApplyTaskbar(false);
        ReserveWorkArea();
        ShowWindow(g_wnd, SW_SHOWNOACTIVATE);
        SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, g_w, kBarH, SWP_NOACTIVATE);
        PaintBar(g_wnd);
        UpdateWindow(g_wnd);
    } else {
        ShowWindow(g_wnd, SW_HIDE);
        ApplyTaskbar(false);
        RestoreWorkArea();
    }
    // Windows 桌面模式：无论之前状态如何，都把任务栏显示出来
    if (!on) {
        HWND tray = FindTaskbar();
        if (!tray || !IsWindowVisible(tray)) ApplyTaskbar(false);
    }
}

bool Visible() { return g_on && g_wnd != nullptr; }

// 启动早期（macbar::Init 之前）判断上次是否处于 macOS 桌面模式：读 macbar.ini 首字节，不创建窗口
bool PersistedVisible()
{
    FILE* f = _wfopen(IniPath().c_str(), L"rb");
    if (!f) return false;
    char b = 0;
    const size_t n = fread(&b, 1, 1, f);
    fclose(f);
    return n == 1 && b == '1';
}

void Refresh()
{
    if (!g_wnd) return;
    g_w = GetSystemMetrics(SM_CXSCREEN);
    SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, g_w, kBarH, SWP_NOACTIVATE);
    InvalidateRect(g_wnd, nullptr, FALSE);
}

void SetTaskbarAutoHide(bool on)
{
    g_hideTaskbar = on;          // 记住用户的选择（menu 里的「隐藏 Windows 任务栏」）
    SaveFlag();
    // 只有 macOS 桌面才会收起任务栏；Windows 桌面下始终保留，这里只保证它可见
    ApplyTaskbar(on && g_on);
}

bool TaskbarHidden() { return g_taskbarHidden; }

bool HideTaskbarOn() { return g_hideTaskbar; }

bool TrayIconsOn() { return g_trayOn; }

void SetTrayIconsOn(bool on)
{
    g_trayOn = on;
    g_trayScan = 0;                          // 重新打开时立刻扫一次
    SaveFlag();
    if (g_wnd && g_on) { InvalidateRect(g_wnd, nullptr, FALSE); UpdateWindow(g_wnd); }
}

int WorkAreaTop()
{
    RECT wa = {};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) return -1;
    return (int)wa.top;
}

int NudgedCount() { return g_nudgedCount; }

int TrayCount() { return g_trayCount; }

std::wstring TrayDebugList()
{
    std::wstring out;
    for (int i = 0; i < kTrayMax; ++i) {
        const TrayItem& s = g_traySlots[i];
        if (s.key.empty()) continue;
        if (!out.empty()) out += L" ; ";
        out += std::to_wstring(i) + L":" + s.exe + (s.present ? L"" : L"(gone)");
    }
    out += L"  ||";
    out += g_trayDebug;
    return out;
}

void ShotNextPaint(const wchar_t* path)
{
    if (!path) return;
    g_shotPath = path;
    if (g_wnd) { InvalidateRect(g_wnd, nullptr, FALSE); UpdateWindow(g_wnd); }
}

// 对外的入口：Dock / 桌面图标点「运行中的软件」时用同一套唤醒逻辑
void ForceForeground(HWND h) { ::ForceForeground(h); }

} // namespace macbar
